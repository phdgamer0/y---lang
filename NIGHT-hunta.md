# Night report: hunta

Branch `night/hunta`, base a7e43318. The program that shows each bug is the test named in the row (it fails on the base).
"rounding", "order" and so on in the measurements: `instructions:u / cycles:u` of the same program before and after, best of several runs.

## 1. Bugs fixed

| commit | what was wrong (cause) | shown by |
|---|---|---|
| 2424c74e | VM: a loop variable, a slice store, a xor field store and `dict(pairs)` left a value alive, destructors ran late or never | tests/loop_unpack_releases |
| 036c139b | VM: a catch class or a reference name past constant 255 named another constant (one OP_WIDE for two operands) | tests/names_past_255 |
| 0b2d2217 | `++` / `--` on class fields, fixed-width places, vector and bytes elements, `__at__` / `__put__` failed or changed nothing | tests/incdec_targets |
| 1ed5bde8 | slices with bigint or fixed-width bounds read garbage, a huge step wrapped around; `//` of int vectors went through double | tests/slice_wide_bounds |
| 0822f2e6 | `bigint * float` was a sum of rounded decimal chunks; inf, nan and huge products became bigints | tests/bugfix_values_numbers |
| 2f4f7665 | a function whose switch case breaks out was taken as always returning: a missing return went unseen | tests/switch_break_falls_out |
| ee588a71 | long chains of prefix operators, `**`, ternaries, postfix parts overflowed the native stack of the parser | tests/deep_operator_chains |
| 20309049 | f-string fields did not know the file's generics; `\x7b` in an f-string opened a field | tests/fstring_hex_brace |
| 72a33bdf | `>` inside a parenthesis or call ended a vector literal | tests/vector_compare_elements |
| 3c5bcd8e | `let self.a, self.b = 1, 2` set one field | tests/multi_let_fields |
| d86f4bb5 | a lambda in a default value did not see the names around it | tests/default_value_lambda |
| cc72bee7 | `std::sort` with an inconsistent comparator crashed or lost elements; equal elements changed places | tests/sort_stable_any_order |
| ea157deb | `min`, `max`, `clamp`, `lcm`, `base`, `round`, `pow`, `bisect` rounded whole numbers above 2**53; `to_int` accepted text after a NUL | tests/bigint_exact_methods |
| 239034d3 | set `remove`, `discard`, `===`: a walk over the whole set per call, and wrong for equal values of other kinds | tests/set_order_and_equality |
| 355537da | a destructor that changes the dict its entry is leaving corrupted the table | tests/dict_changed_by_destructor |
| a35f70ba | Process: `write()` hung on a full pipe, children inherited other pipes and a blocked SIGPIPE | tests/process_pipes |
| 9b1e51d9 | `base64_decode` accepted data after the padding; `Csv` lost a row of one empty field | tests/encoding_csv_edges |
| 495d9af4 | Regex failures (JIT stack, limits) read as "no match" | tests/regex_limits_and_split |
| f83133c7 | `Os.Glob` lost the pattern's prefix; `Os.Exec` cut output at a NUL; `Os.Run` broke on a trailing comment | tests/os_glob_run |
| c421a7b0 | FileStream: size asked of the path, EXCLUSIVE had a race | tests/filestream_open_file |
| c8473f4e | Time before 1970 and from tasks, `Time.Sleep(nan)`, Random over a range, Math on bigints | tests/time_random_math_edges |
| cf380b78 | Serial: the port leaked when its setup failed | no test (needs a device) |
| 550223ea | strict native: C++ argument order showed. `Math.Hypot(gx, bump())` gave a wrong value; `f() + g()` of lists, `f() * g()`, `list(range(f(), g()))`, `f()[g()]`, `mk().xs[f()] = g()` ran right to left; `mk(1).xs[i] += v` ran `mk(1)` twice; `self.xs.append(self.make())` where make replaces `self.xs` changed the new list; `a, b = big() + 1, f()` checked the type before `f()` ran and stored in the wrong order | tests/strict/native/order_of_operands, store_target_once, multi_assign_order |
| 6cee0fb1 | old native backend: the type error of `a, b = ...` said line 0 | tests/transpile/typed_store_error_lines |

## 2. Speed

| commit | what | before | after |
|---|---|---|---|
| 4efa3b1b | BigInt division (Knuth D), text to and from nine digits at a time | | measured then, numbers not kept: see "open" |
| df181b65 | strict native: uint8 ... int64 `//`, `%`, `<<`, `>>` | 1,630.8 M / 1.30 G | 726.6 M / 0.22 G |
| 68fba283 | strict native: objects with a destructor | 3,146.9 M / 1.86 G | 1,769.9 M / 0.60 G |
| 30d774ca | strict native: `x ** 2.0` | 3,075.8 M / 1.89 G | 1,506.6 M / 0.65 G |
| d6bd7238 | strict native: `xs[a:b]` copied the whole list first | 1.35 s | 15.4 M instructions (O(n) to O(slice)) |
| f363e42b | `ymm --emit-cpp` of a list literal nested 12 deep | 855 ms | 10 ms |
| 614ae63e | strict native: comparing strings walked them twice | | one `compare` |

