# Transpiler round 3, package "tail" (branch tp3/tail)

## Defaults
- A default that is not a literal runs in the callee scope: calls omitting such a parameter go through the FunctionObject (VM binder); the default thunk receives the earlier parameters (`prior`, `__y_dflt_env`). Test: tests/transpile/tail_defaults.ymm.
- `__y_add(Value, std::string)` overloads (typed string param + concatenation).
