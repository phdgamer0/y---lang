# Enum types and the switch jump table

Branch `lang/enum-types`. Two changes: an enum name is a type, and `switch` over enum members (and other
compile-time integers) uses `OP_SWITCH_TABLE`.

## 1. Facts verified on the VM (before the change)

| Question | Answer |
|---|---|
| `typeof(Color.RED)` | `integer` (string enums: `string`). Members carry no tag. |
| Members | static fields of the class, forced const. `Warm: inherits Color` has `Warm.RED` with `Color.RED`'s value. |
| `Color.RED == 0` | `true`, but `==` compares truthiness only: `Color.RED == Shape.CIRCLE` is true too, whatever the numbers. Use `===`. |
| `Color.RED === 0` | `true` (strict equality of the ints) |
| `Color.RED === Shape.CIRCLE` | `true` when the numbers are equal: nothing tells the two enums apart at run time |
| Arithmetic | plain int arithmetic |
| As dict key | the key is the plain int |
| `let c: Color = Color.RED` | parsed fine (the parser treats a capitalised unknown name as a class type) but failed at run time: `Type mismatch for 'c': expected Color, got int()`. The strict checker refused it explicitly. |
| `Color.name(v)`, `Color.value("N")` | both raise `KeyError` when there is no such member; neither returns None |
| `switch` operator | `OP_STRICT_EQ`, i.e. `===`, including a call to `__identical__` of an object target |
| Class names | cannot be reassigned (`Cannot reassign class`) or redefined (`Cannot redefine class`); a parameter, local or block-scoped import of the same name hides the class |
| Nested function | does not see the locals of the enclosing function, only globals |

## 2. Enum names as types: the rules

### Run time (VM)

* An enum name is accepted wherever a class name is accepted as a type: variables, parameters, return types, fields,
  `list[Color]`, `set[...]`, `dict[Color, V]`, `dict[K, Color]`, `tuple[...]`, unions (`Color | None`), function-typed
  parameters. No parser change was needed.
* A value fits `Color` when it is **the value of a public member of `Color` or of its parent enums** (ints and strs are
  looked up in a hash set, any other value is compared with `===`). The index is built once per class and rebuilt only
  when some class changes (`g_classEpoch`): the check is O(1). `src/error_runtime.cpp: enumFitsValue`.
* An instance of the enum class itself (`Color()`) still fits `Color` (class rule).
* A value that is not a member: `Type mismatch for 'c': expected Color, got int() (7)` (the offending int or string is
  shown only for an enum slot).
* **Untagged caveat.** Members are plain values, so `0` fits `Color` when `RED` is 0, and a member of another enum fits
  when its number is also a member of `Color`. The VM cannot tell them apart and does not try; no tag was added
  (that would change `typeof`, equality and printing).
* **Derived enums.** `Warm: inherits Color` accepts the members of `Color` and its own; `Color` does not accept
  `Warm.ORANGE`. This is the reverse of how class types treat a child (a child object fits the parent). A child enum has
  *more* values, not fewer, so under the rule "a value fits when it is a member" it is the parent's values that fit the
  child; the other direction would let `ORANGE` into a `Color` slot.
* Enum fields: `let self.c: Color = c` makes later writes check membership (`Type mismatch for field 'c'`).
* The enum is looked up by name in the globals of the running program, then in the top 256 slots of the VM stack (an
  enum defined inside a function). The native runtime keeps locals in C++ variables, so a *function-local* enum used as a
  type fails natively: open repro `tests/transpile_todo/enum_local_type.ymm`.
* Cost: nothing on the existing paths. Typed int loop: 3,648,795,753 instructions before, 3,648,766,515 after.
  `tests/bench` loop_typed, general_fib, call_loop, field_write, list_sum: within 0.001%.

### Strict files

* New static type `TK::Enum` (printed as the enum name). `Color.RED` has type `Color` (the declaring enum:
  `Warm.RED` is a `Color`, `Warm.ORANGE` a `Warm`).
* Enum to its underlying type (int, or str for a string enum) is implicit: arithmetic, ordering, `int` parameters,
  indexing, ranges, `+` with a string. An enum value is that value at run time.
* Into an enum only an enum fits: `let c: Color = 5`, `= "RED"`, `= Shape.CIRCLE`, passing an int or a `Shape`,
  `[0, 1]` for a `list[Color]` are compile errors. A parent enum value fits a child enum slot, not the reverse.
* `==`, `===`, `!=`, `!==`, `<`, `>`, `<=`, `>=` between two enum types that cannot convert to each other are errors
  (they would compare the underlying numbers, almost always a bug). Between the same enum, parent and child, or an enum
  and an int or str: allowed.
* Member from a value: the language has no `Color(5)`. The lookup is `Color.value(Color.name(5))` (typed `Color`,
  raises `KeyError`). `Color.value("NAME")` is typed `Color` (it never returns None); `names()` is `list[str]`,
  `values()` `list[Color]`, `items()` `list[tuple[str, Color]]`, `has(v)` `bool`, `name(v)` `str` (takes the underlying
  type or an enum), `count()` `int`. These come from `enumCall` in `src/strict_calls.cpp` (`Enum` has no row in the
  signature table).
* `--dump-types` prints the enum types (`tests/strict/types_enum.ymm`). The mismatch help text says what to use instead.

## 3. Switch

### Semantics (verified, `tests/switch_table.ymm`)

| Target | `switch` result (both paths) |
|---|---|
| int equal to a case | that case |
| int, no case | default |
| float (`1.0`, `2.0`), bool, str, None, list, tuple, dict, set, class | default (`===` is false against an int) |
| small bigint | normalised to an int: as int |
| reference (`@x`, `let r = @n`) | dereferenced: as the value |
| object with `__identical__` | **chain semantics**: `__identical__(case_value)` is called in case order until one returns true |
| duplicates | first case wins |
| `default` | must be the last arm (parser), so "default in the middle" cannot be written |
| a body without `break` / `return` | the switch evaluates itself again (loops forever); same on both paths |

### Disagreements and bugs found (fixed in favour of the chain)

1. **Object target with `__identical__`**: the table sent any non-int target to default; the chain calls the dunder.
   Fix: after the table, a `JUMP_IF_NOT_OBJECT` guard; an object target falls into a copy of the compare chain (same
   case order), anything else jumps to the default body. Cost: one extra instruction on a *miss*; a hit costs nothing.
   The VM and the `.ymc/.yb` format are unchanged.
2. **Crash**: a table with a key range of exactly 255 or 256 (e.g. `case 0` and `case 256`) overflowed the one-byte
   entry count and the VM segfaulted (rc 139). A table now needs `max - min <= 254`.
3. **Overflow**: `max - min` was a signed subtraction (undefined for `case 9223372036854775807` next to a negative case).
4. The table minimum is a one-byte constant index: a chunk with 255+ constants takes the chain (guard added, not
   exercised: no such function was built).
5. Negative literals (`case -4`) were never table keys (they parse as a unary minus); they are now.
6. **Existing compiler bug found on the way**: `tryExtractConstant` read a global `let const N` for a *parameter or local*
   named `N` (`define function f(N): { return N + 1 }` gave `f(10) == 6`). Fixed: a shadowing local is never a
   constant. Regression cases: `tests/switch_table.ymm` (`shadow_const`).

### What is table-eligible now

Every case value must be an int the compiler is certain of:

* int literals (negative too) and constant expressions the compiler already folds (`BASE + STEP`);
* a `let const` global or local whose value is a known int (`knownGlobals`);
* `Enum.MEMBER` of an enum class defined **earlier at the top level of the same file**, public member, int value. The
  compiler records each top-level enum (`noteEnum`): explicit constant values, auto numbering (last int member + 1, from
  0; private ints count), a single parent enum. Duplicate names, a method named like a member, several parents or a
  non-constant value make the whole enum non-foldable.

The compare chain is kept (never guessed) when: the class name is shadowed by a parameter, local or block import; the
enum is defined later in the file; the enum is imported from another file (`tests/enum_types_import.ymm`); the class is
defined inside a function; the member is private or unknown (the chain raises `AccessError` / `AttributeError` when it
reaches that case, as before); the members are strings (no hash dispatch added; not measured); the key range is wider
than 255; a case is a float, a string or a variable.

### Speed (VM instructions, 2M iterations of `switch i % N`)

| cases | literals before | literals after | enum members before | enum members after |
|---|---:|---:|---:|---:|
| 4 | 1,058,103,747 | 1,058,113,688 | 6,544,376,162 | 1,058,381,616 |
| 16 | 1,123,720,849 | 1,123,754,105 | 23,187,654,968 | 1,124,329,342 |
| 64 | 1,143,002,315 | 1,143,154,903 | 74,905,529,936 | 1,144,834,138 |

Best-of-5 time for 64 enum cases: 7.49 s before, 0.096 s after (machine loaded by other jobs; use the counts). Literal
switches: +0.001%. `tests/bench/list_sum` once showed +1.5%: it was the extra `std::map` member of `ByteCodeCompiler`
(the interpreter builds compilers per call); it is now a `shared_ptr` and the count is equal again.

### Native (transpiler): not changed

The transpiler emits `for (;;) { if (__y_strict_eq(target, <case expr>)) ... }` on dynamic `Value`s and knows nothing
about enums. Native instruction counts (2M iterations): literals 196M (4 cases) and 2.35G (64); enum members 11.5G (4)
and 146.9G (64), because every `Color.RED` case is an attribute fetch evaluated on each comparison. Fixing it needs the
enum table (the `noteEnum` logic) in the transpiler, in files other work is editing, and a two-level dispatch so bodies
are not duplicated: more than a small change, so it was left. Plan: first fold `Enum.MEMBER` case values to int
constants (that alone removes the 58x), then add a C++ `switch` on `target.iVal` guarded by `target.type == INT`, with the
object/other targets going to the existing chain.

## 4. Left out, and why

* Transpiler `switch` (above). The transpiler accepts the new annotations and matches the VM on the new tests.
* Function-local enums as types in native code (above).
* No narrowing of `Color.has(x)` in strict files; member from a number is `Color.value(Color.name(n))`.
* Hash dispatch for string enums: not measured, not done.
* The new strict backend (`strict_emit*`, `strict_rt.hpp`) must handle `TK::Enum` (it lowers like its int or str).

## 5. For the owner to decide

1. Direction of enum compatibility (parent fits child, not the reverse: the opposite of classes).
2. Whether a member of another enum with an equal number may fill a `Color` slot at run time (now yes: untagged).
3. Mixed-value enums (ints and strings): the strict underlying type comes from the first member.
4. A `Color.from(n)` or narrowing on `has`, instead of `Color.value(Color.name(n))`.
5. Whether `default` may come before the cases (the parser refuses it now).
6. Old compiled files (`.ymc/.yb`) keep the old switch (object-target disagreement and the 255/256 crash) until
   recompiled; the format version was not bumped because they still run.

## 6. Checks run

* `bash tests/run.sh build/release/ymm`: 0 failed (baseline 218 passed; new tests: `enum_types`, `enum_types_import`,
  `enum_types_mod`, `switch_table`). `bash tests/strict/run.sh`: 0 failed (`ok_enum_types`, `bad_enum_types`,
  `bad_enum_compare`, `types_enum`; `bad_enum_misuse` and `bad_unsupported` expectations changed: the enum-as-type error
  is gone, the `str = Color.X` message names `Color`).
* Native check (`scripts/transpile_check.py`) of `tests`, `tests/strict`, `example programs` with the new binary: every
  program that passed at `de90567` passes; the non-pass ones are exactly the baseline's (the `-> ClassName` method bug in
  6 strict programs, the two `tests/transpile_todo` repros, helper modules). The new tests are `pass` natively (and were
  checked to really run: native output equals VM output).
* Instruction counts, new vs `de90567`, same program: typed int loop, `tests/bench` loop_typed, general_fib, call_loop,
  field_write, list_sum: equal within 0.001%.
