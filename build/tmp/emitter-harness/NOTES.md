# Emitter steps 3 and 4: state at 07:20 (stopped for the 08:00 reboot)

Branch native/emitter. Baseline for machine-code compare: build the step-2 head (git archive 1989c383 -> /tmp/hsrc, cmake -> /tmp/b_head, binary /tmp/hsrc/build/release/ymm), run `BIN=... INC=/tmp/hsrc/include mk2.sh H2`; it equalled the old N2 (220/220 identical, 1,146,777 instructions). Scripts here use the scratch path /tmp/claude-1000/s/410965160970/scratchpad/emitter as S: change it.

## Finished in step 3 (builds; NOT fully checked)
- floatLit (strict_emit_analysis.cpp): shortest round-trip decimal, always `.`/exponent (hex is gone). nan/inf unchanged (`__builtin_nan("")`).
- strict_emit_lex.{hpp,cpp}: C++ lexer moved out of polish (CTok, CTK, lexCpp).
- strict_emit_shape.cpp `shapeCpp` (called after polishCpp in strictEmitCpp, before prettyCpp): dropParens (by place of the group), dropVoid (`(void)((x, 0));`, `(void)(x);` -> statement for calls/assignments only), dropReturnLambdas (`[&]() always_inline { return E; }()` -> `(E)`, not for bare name paths), dropAliases (`int64_t _t3 = _t1;` renames), dropDeadRaise (unreachable `ys::raise("TypeError","Return type mismatch...")` after `return`).
- strict_emit_stmt.cpp range loop: "direct" form `for (int64_t i = A; i < B; ++i)` when A, step are literals, B literal or an unchanged int local, body has no skip/lambda/comprehension/nested func/let of the name, and `reassigns`/`mutatedNames` are clean. range_check kept for a variable bound; reserve_for and `#pragma GCC unroll 4` kept. Old path otherwise, its temporaries named start/stop/step/pos/count/fits.
- Temporaries with roles: `tmp("role")` writes mark `$t<N>_<role>$`; resolveNames (strict_emit_names.cpp) spells them (role, then role_2... by overlapping block scope; user names, plain words, keywords win). Only the range loops use it so far.
- resolveNames: words written inside generated helper bodies (ys_str, ys_ideq, ys_clone, ys_deepen_*, ys_xfer, ys_xdeepen_*, ys_xkids, ys_vhash, new_*) no longer block variable names (rawUser). WARNING: `new_*` is in that helper list but its constructor factory (strict_emit_program.cpp ~line 1180) has user params next to the local `auto o`: a user param named `o` would clash. REMOVE `new_` from the helper list (or rename that local) before relying on it.

## Checks that ran (on code slightly older than the last fix)
- Sample 219/220 compiled (filestream_buffered failed: `(void)[&]...` cast was read as a subscript target; fixed in postfixOnly afterwards, re-emitted and ran OK). Machine code vs baseline: 51 programs differ, total 1,145,293 -> 1,145,513 instructions (+0.02%). matrix_nested +26 instructions (probably a text analysis that sees the new shape: look for `compare(0,` / plain-operand tests on temp text), s22_destructors +199, fuzzdict_3_36 -88. NOT explained yet. Step-3 rule (equal or fewer per program) NOT met.
- 12 sample programs emitted, compiled -O1 and run: output equals .expected apart from the VM-run footer/warnings lines (those expected files hold compiler warnings and a footer).
- NOT run: transpile_check, benchmarks, suites, clang, new tests, report D225.

## Remaining
Step 3: explain/fix instruction diffs (s22_destructors, matrix_nested); remove `new_` from helper list; ctor names `new_X_0` -> `new_X`; `mul_` in matrix_nested; block unwrapping; more role temporaries (println line buffer, items); tests in tests/strict/native; report D225; all PROOF items.
Step 4: formatter (none written; prettyCpp only indents): 4 spaces, lambdas/calls wrapped at ~120, blank line between functions, idempotent + token-sequence self check, `-t` == `--emit-cpp`.
Text-based analyses known: `compare(0, 8, "ys::op<$c")` tests, plain-operand `find_first_not_of` tests (grep them), polishCpp knownI64 / callees.
