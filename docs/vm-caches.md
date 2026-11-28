# VM attribute and method-call caches

Benchmarks: `tests/bench/run.sh [ymm]` (best of 3, user CPU seconds, `/usr/bin/time`).
Machine was heavily loaded (load ~15), so absolute numbers are noisy; compare columns only.
`general_loop` is 30,000,000 steps here, `general_fib` is untyped fib(32).

| benchmark | before | after |
|---|---|---|
| field_read | 0.76 | 0.51 |
| field_write | 0.71 | 0.51 |
| method_call | 1.76 | 1.16 |
| method_inherit (3 levels) | 1.88 | 1.19 |
| dunder_add (1M) | 1.60 | 1.33 |
| private_fields | 2.24 | 1.43 |
| module_call (Math.Sqrt) | 1.27 | 0.96 |
| builtin_methods (xs.append, s.upper) | 4.58 | 4.43 |
| general_loop | 4.12 | 4.43 (noise: handlers untouched) |
| general_fib | 1.38 | 1.37 |

## Profile findings
- Every attribute op copied the name `std::string` and hashed it in several `unordered_map`s (fieldAccess per MRO class, methods per MRO class, fields).
- OP_INVOKE popped all arguments into a `std::vector`, pushed them back, and allocated a shared_ptr control block (no-op deleter) per call for the `obj` class value.
- Module/class calls built a `Value::String` key per call and walked the MRO with `count` + `operator[]`.
- Built-in methods (`xs.append`, `s.upper`) are not VM code: they go through `Interpreter::Resolve_methods`, a string if-chain, with a mock AST node per call. Not changed (separate redesign).

## What is cached
`Chunk::attrCache[nameConstIdx]` holds, per name constant of a chunk, one entry each for get, set and invoke, keyed by (receiver class, calling class = `frame->function->owner`, `g_classEpoch`):
- get: "access check passed".
- set: access check passed, field flags, "has declared type spec". A plain store over an existing same-type field with flags 0 and no spec skips const/lock/type checks.
- invoke: owner class and `MethodInfo*` (access already checked), or for a static callable (module functions) the owner of the static field.
Instance fields are still found by `fields.find` (per-instance map, layout unchanged); the instance-field shadow check of method calls stays.

Other changes: `borrowRef()` makes the non-owning class `Value::ref` without a control block; method call args are shifted in place (`insert`) instead of copied through a vector; names are `const string&` into the constant pool.

## Invalidation
One global counter `g_classEpoch` (objects.hpp). Bumped on: `ClassObject::computeMRO` (every class creation), `OP_METHOD`, `OP_CLASS_FIELD`, new class-static key or declaration via `OP_SET_PROPERTY`, first declaration of an instance field (access/flags/spec change only, so constructors do not thrash), `breakCycles`, built-in error class setup. A bump kills all caches; they refill on next use. Errors are never cached (checks throw before the fill).
