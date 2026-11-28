#pragma once

#include "ylang/objects.hpp"
#include "ylang/vm.hpp"
#include "ylang/diagnostics.hpp"
#include "ylang/ast.hpp"
#include <array>
#include <cmath>
#include <vector>
#include <unordered_map>
#include <string>
#include <type_traits>
#include <utility>
#include <stdexcept>
#include <memory>
#include <iostream>
#if !defined(_WIN32)
#include <sys/resource.h>
#endif

inline VM transpiled_vm;

// --- Value Constructor / Identity Helpers ---
inline Value __y_val(const Value& v) { return v; }
inline Value __y_val(Value&& v) { return std::move(v); }
inline Value __y_val(long long v) { return Value::Int(v); }
inline Value __y_val(unsigned long long v) { return Value::Int((long long)v); }
inline Value __y_val(int v) { return Value::Int((long long)v); }
inline Value __y_val(double v) { return Value::Float(v); }
inline Value __y_val(bool v) { return Value::Bool(v); }
inline Value __y_val(const std::string& v) { return Value::String(v); }
inline Value __y_val(const char* v) { return Value::String(std::string(v)); }

// --- Generic Template Cast Utility ---
template <typename Target, typename Source>
[[nodiscard]] inline constexpr auto __y_as(Source&& val) {
    using CleanTarget = std::decay_t<Target>;
    using CleanSource = std::decay_t<Source>;

    if constexpr (std::is_same_v<CleanTarget, CleanSource>) {
        return std::forward<Source>(val);
    } else if constexpr (std::is_same_v<CleanSource, Value>) {
        if constexpr (std::is_same_v<CleanTarget, long long>) return val.asInt();
        else if constexpr (std::is_same_v<CleanTarget, double>) return val.asFloat();
        else if constexpr (std::is_same_v<CleanTarget, bool>) return val.isTruthy();
        else if constexpr (std::is_same_v<CleanTarget, std::string>) return val.asString();
        else if constexpr (std::is_same_v<CleanTarget, Value>) return val;
    } else if constexpr (std::is_arithmetic_v<CleanSource> && std::is_arithmetic_v<CleanTarget>) {
        return static_cast<CleanTarget>(val);
    } else {
        return CleanTarget(std::forward<Source>(val));
    }
}

// --- Dynamic Conversion Helpers ---
// lvalue view of a temporary, valid until the end of the full expression (the call it is passed to)
template <class T> inline T &__y_tmp_lvalue(T &&v) { return v; }

// --- Native arithmetic for inferred int/float locals (same errors as the VM) ---
// only emitted when storing into a type-locked int: the VM would turn the result into a BigInt, which a locked int rejects
[[noreturn]] inline void __y_int_overflow() { throw TypeError("Cannot change type of locked variable (an int() stays an int(); no growing into a BigInt)", 0, 0); }
inline long long __y_ck_add(long long a, long long b) { long long r; if (__builtin_add_overflow(a, b, &r)) __y_int_overflow(); return r; }
inline long long __y_ck_sub(long long a, long long b) { long long r; if (__builtin_sub_overflow(a, b, &r)) __y_int_overflow(); return r; }
inline long long __y_ck_mul(long long a, long long b) { long long r; if (__builtin_mul_overflow(a, b, &r)) __y_int_overflow(); return r; }
inline long long __y_imod(long long a, long long b) { // floored: the result takes the sign of the divisor
    if (b == 0) throw DivisionByZeroError("Modulo by zero", 0, 0);
    if (b == -1) return 0;
    long long r = a % b;
    return (r != 0 && ((r ^ b) < 0)) ? r + b : r;
}
inline long long __y_ifloordiv(long long a, long long b) {
    if (b == 0) throw DivisionByZeroError("Division by zero", 0, 0);
    if (a == LLONG_MIN && b == -1) __y_int_overflow();
    long long q = a / b, r = a - q * b;
    return (r != 0 && ((r ^ b) < 0)) ? q - 1 : q;
}
inline double __y_fdiv(double a, double b) { if (b == 0.0) throw DivisionByZeroError("Division by zero", 0, 0); return a / b; }
inline long long __y_ffloordiv(double a, double b) {
    if (b == 0.0) throw DivisionByZeroError("Division by zero", 0, 0);
    double q = std::floor(a / b);
    if (std::isnan(q) || std::isinf(q)) throw ValueError("Floor division result is " + std::string(std::isnan(q) ? "nan" : q < 0 ? "-inf" : "inf") + ", which is not an int", 0, 0);
    return (long long)q;
}
inline double __y_fmod(double a, double b) {
    if (b == 0.0) throw DivisionByZeroError("Modulo by zero", 0, 0);
    double r = std::fmod(a, b);
    return (r != 0 && ((r < 0) != (b < 0))) ? r + b : r;
}
inline long long __y_shr(long long a, long long b) { if (b < 0) throw ValueError("Negative shift count", 0, 0); return b >= 63 ? (a < 0 ? -1 : 0) : a >> b; }

// --- Errors: same types and report as the VM ---
// the error being handled, as a LangError (vm_ops throws plain runtime_errors; the VM converts them per opcode)
inline LangError __y_current_error() {
    try {
        throw;
    } catch (const LangError &e) {
        return e;
    } catch (const std::runtime_error &e) { // the VM's mapping (OperandTypeError -> TypeError, "zero" -> DivisionByZeroError, ...)
        try { throwOpError(e, 0, 0); } catch (const LangError &le) { return le; }
        return ValueError(e.what(), 0, 0);
    } catch (const std::exception &e) {
        std::string m = e.what();
        if (m.find("zero") != std::string::npos) return DivisionByZeroError(m, 0, 0);
        return ValueError(m, 0, 0);
    }
}
inline std::string __y_script_name = "program.ymm"; // set by the generated main, quoted in error locations
// the catch clauses of the `try` blocks being executed (innermost last); "*" is a catch-all
inline std::vector<std::vector<std::string>> __y_try_stack;
struct __YTryScope {
    explicit __YTryScope(std::vector<std::string> t) { __y_try_stack.push_back(std::move(t)); }
    ~__YTryScope() { __y_try_stack.pop_back(); }
};
// a Warning no try catches is shown and the program goes on after the `throw` (as in the VM's dispatch loop)
inline void __y_raise(const LangError &e) {
    if (isWarningError(e)) {
        Value err = errorInstance(e);
        bool caught = false;
        for (const auto &v : __y_try_stack)
            for (const auto &n : v) caught = caught || n == "*" || errorValueMatches(err, n);
        if (!caught) {
            std::cout.flush();
            renderDiagnostic(std::cerr, toDiagnostic(e, true), "", __y_script_name);
            return;
        }
    }
    throw e;
}
inline void __y_throw_value(const Value &v, int line, int col) {
    try { throwErrorValue(v, line, col); } catch (const LangError &e) { __y_raise(e); }
}
inline void __y_throw_typed(const char *type, const Value &v, int line, int col) {
    __y_raise(makeError(type, v.type == ValueType::STRING ? v.asString() : valueToString(v), line, col));
}
// one VM kept for running single instructions whose rules are too many to copy (OP_GET_PROPERTY)
inline Value __y_vm_prop(const Value &obj, const char *name) {
    static std::unique_ptr<VM> vm;
    if (!vm) {
        vm = std::make_unique<VM>();
        vm->globals = transpiled_vm.globals;
        vm->methodResolver = transpiled_vm.methodResolver;
        vm->importResolver = transpiled_vm.importResolver;
    }
    Chunk ch;
    int idx = ch.addConstant(Value::String(name));
    ch.write(OpCode::OP_GET_PROPERTY, 0, 0);
    ch.write((uint8_t)idx, 0, 0);
    ch.write(OpCode::OP_RETURN, 0, 0);
    vm->stack.clear();
    vm->stack.push_back(obj);
    vm->run(ch);
    return vm->stack.empty() ? Value::None() : vm->stack.back();
}
// `e.message` on a caught error instance (the only objects a transpiled program has)
inline Value __y_get_field(const Value &obj, const char *name, int line, int col) {
    if (obj.type == ValueType::INSTANCE) {
        auto *inst = static_cast<InstanceObject *>(obj.ref.get());
        auto it = inst->fields.find(name);
        if (it != inst->fields.end()) return it->second;
    }
    (void)line; (void)col;
    return __y_vm_prop(obj, name); // everything else (module constants, dict keys, errors for unknown names) is the VM's own OP_GET_PROPERTY
}
// same layout as the VM (error[Kind], --> file:line:col, = note:), without a source excerpt
inline int __y_report_uncaught() {
    LangError e = __y_current_error();
    std::cout.flush();
    renderDiagnostic(std::cerr, toDiagnostic(e, true), "", __y_script_name);
    std::cerr << "Program crashed: error code " << e.code << ", process exit status 1\n";
    return 1;
}

// deep recursion: throw the VM's RecursionError before the native stack runs out
inline char *__y_stack_base = nullptr;
inline long __y_stack_room = 0;
inline long __y_thread_stack = 0; // size of the stack __y_run_big_stack gave the program (0: the process stack)
inline void __y_stack_init(char *base) {
    __y_stack_base = base;
    long size = 1L << 20; // Windows default
#if !defined(_WIN32)
    struct rlimit rl;
    size = (getrlimit(RLIMIT_STACK, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY) ? (long)rl.rlim_cur : 8L << 20;
#endif
    if (__y_thread_stack) size = __y_thread_stack;
    __y_stack_room = size - (256L << 10);
}
inline void __y_stack_check() {
    if (__y_stack_base - (char *)__builtin_frame_address(0) > __y_stack_room)
        throw RecursionError("Stack Overflow Maximum call stack size exceeded.", 0, 0);
}

// the VM allows 20,000 nested calls and then raises this error; a call guard counts them the same way
inline long __y_depth = 0;
struct __YFrame {
    __YFrame() {
        if (__y_depth >= 20000) throw RecursionError("Maximum recursion depth exceeded (20000 nested calls). Check the base case of the recursive function.", 0, 0);
        __y_depth++;
        __y_stack_check();
    }
    ~__YFrame() { __y_depth--; }
};
#if !defined(_WIN32)
#include <pthread.h>
struct __YMainArgs { int (*f)(int, char **); int argc; char **argv; int rc; };
inline void *__y_main_thread(void *p) {
    auto *a = static_cast<__YMainArgs *>(p);
    a->rc = a->f(a->argc, a->argv);
    return nullptr;
}
// the program runs on a 1 GB (reserved, not committed) stack so that 20,000 nested calls fit like in the VM
inline int __y_run_big_stack(int (*f)(int, char **), int argc, char **argv) {
    __YMainArgs a{f, argc, argv, 1};
    pthread_attr_t attr;
    pthread_t th;
    __y_thread_stack = 1L << 30;
    if (pthread_attr_init(&attr) == 0 && pthread_attr_setstacksize(&attr, (size_t)__y_thread_stack) == 0 && pthread_create(&th, &attr, __y_main_thread, &a) == 0) {
        pthread_join(th, nullptr);
        return a.rc;
    }
    __y_thread_stack = 0;
    return f(argc, argv);
}
#else
inline int __y_run_big_stack(int (*f)(int, char **), int argc, char **argv) { return f(argc, argv); }
#endif

// --- Untyped locals kept as a C++ Value instead of in current_env (mirror Env::get / Env::assign) ---
inline Value &__y_rd(Value &v) {
    if (v.type == ValueType::REFERENCE)
        if (Value *t = v.get_ptr_safe()) return *t;
    return v;
}
// OP_SET_LOCAL's general store: reference, const and locked checks, with the VM's errors
inline void __y_store_val(Value &slot, bool isConst, bool isLocked, const Value &nv, Value *alias = nullptr) {
    Value *tgt = alias ? alias : (slot.type == ValueType::REFERENCE ? slot.get_ptr_safe() : nullptr);
    if (tgt) {
        if (isConst) throw ConstError("Cannot assign to const reference", 0, 0);
        if (tgt->isConst) throw ConstError("Cannot assign to const variable via reference", 0, 0);
        if ((tgt->isLocked || isLocked) && tgt->type != ValueType::NOTYPE && tgt->type != nv.type)
            throw TypeError("Cannot change type of locked variable via reference: it holds " + typeSpecName(tgt->type) + ", got " + typeSpecName(nv.type), 0, 0);
        if (slot.ref && slot.type == ValueType::REFERENCE) static_cast<RefObject *>(slot.ref.get())->checkStore(nv, 0, 0);
        bool c = tgt->isConst, l = tgt->isLocked;
        *tgt = nv;
        tgt->isConst = c;
        tgt->isLocked = l;
        return;
    }
    if (isConst) throw ConstError("Cannot assign to const variable", 0, 0);
    if (isLocked && slot.type != nv.type && !(slot.type == ValueType::BIGINT && nv.type == ValueType::INT)) {
        if (slot.type == ValueType::INT && nv.type == ValueType::BIGINT)
            throw TypeError("Cannot change type of locked variable (an int() stays an int(); no growing into a BigInt)", 0, 0);
        throw TypeError("Cannot change type of locked variable: it holds " + typeSpecName(slot.type) + ", got " + typeSpecName(nv.type), 0, 0);
    }
    bool c = slot.isConst, l = slot.isLocked;
    slot = nv;
    slot.isConst = c;
    slot.isLocked = l;
}
inline void __y_assign_local(Value &var, Value v) {
    if (v.type == ValueType::REFERENCE) { var = std::move(v); return; }
    __y_store_val(var, var.type == ValueType::REFERENCE && var.isConst, false, v); // a local kept as a C++ Value is never const or locked (those stay in the Env)
}

inline long long __y_to_int(long long v) { return v; }
inline long long __y_to_int(double v) { return (long long)v; }
inline long long __y_to_int(bool v) { return v ? 1LL : 0LL; }
inline long long __y_to_int(const Value& v0) {
    const Value &v = v0.type == ValueType::REFERENCE && v0.get_ptr_safe() ? *v0.get_ptr_safe() : v0;
    if (v.type == ValueType::INT) return v.iVal;
    // a native int variable only ever holds an int: anything else is the locked-type error of the VM
    throw TypeError("Cannot change type of locked variable: it holds int(), got " + typeSpecName(v.type), 0, 0);
}

// a write through an `@x: int` parameter
inline long long __y_to_int_ref(const Value& v0) {
    const Value &v = v0.type == ValueType::REFERENCE && v0.get_ptr_safe() ? *v0.get_ptr_safe() : v0;
    if (v.type == ValueType::INT) return v.iVal;
    throw TypeError("Cannot change type of locked variable via reference: it holds int(), got " + typeSpecName(v.type), 0, 0);
}
inline long long __y_to_int_ref(long long v) { return v; }
inline double __y_to_float(double v) { return v; }
inline double __y_to_float(long long v) { return (double)v; }
inline double __y_to_float(const Value& v) { return v.asFloat(); }

inline bool __y_to_bool(bool v) { return v; }
inline bool __y_to_bool(long long v) { return v != 0; }
inline bool __y_to_bool(const Value& v) { return v.isTruthy(); }

inline std::string __y_to_str(const std::string& v) { return v; }
inline std::string __y_to_str(const char* v) { return std::string(v); }
inline std::string __y_to_str(const Value& v) { return v.asString(); }

// arguments for typed parameters: the VM's fit rules (coerceToType) and its error text
[[noreturn]] inline void __y_type_mismatch(const char *n, const char *want, const Value &got) {
    if (n[0] == '^') // "^fname": a return value, not a parameter
        throw TypeError(std::string("Return type mismatch in '") + (n + 1) + "': expected " + want + ", got " + typeSpecName(got.type), 0, 0);
    throw TypeError(std::string("Type mismatch for '") + n + "': expected " + want + ", got " + typeSpecName(got.type), 0, 0);
}
inline long long __y_arg_int(long long v, const char *) { return v; }
inline long long __y_arg_int(bool v, const char *) { return v ? 1 : 0; }
inline long long __y_arg_int(double v, const char *n) {
    if (v == std::floor(v) && std::fabs(v) < 9.2e18) return (long long)v;
    __y_type_mismatch(n, "int()", Value::Float(v));
}
inline long long __y_arg_int(const Value &v0, const char *n) {
    const Value &v = v0.type == ValueType::REFERENCE && v0.get_ptr_safe() ? *v0.get_ptr_safe() : v0;
    if (v.type == ValueType::INT) return v.iVal;
    if (v.type == ValueType::BOOL) return v.bVal ? 1 : 0;
    if (v.type == ValueType::FLOAT) return __y_arg_int(v.fVal, n);
    __y_type_mismatch(n, "int()", v);
}
inline double __y_arg_float(double v, const char *) { return v; }
inline double __y_arg_float(long long v, const char *) { return (double)v; }
inline double __y_arg_float(bool v, const char *) { return v ? 1.0 : 0.0; }
inline double __y_arg_float(const Value &v0, const char *n) {
    const Value &v = v0.type == ValueType::REFERENCE && v0.get_ptr_safe() ? *v0.get_ptr_safe() : v0;
    if (v.type == ValueType::FLOAT) return v.fVal;
    if (v.type == ValueType::INT) return (double)v.iVal;
    if (v.type == ValueType::BOOL) return v.bVal ? 1.0 : 0.0;
    __y_type_mismatch(n, "float()", v);
}
inline bool __y_arg_bool(bool v, const char *) { return v; }
inline bool __y_arg_bool(const Value &v0, const char *n) {
    const Value &v = v0.type == ValueType::REFERENCE && v0.get_ptr_safe() ? *v0.get_ptr_safe() : v0;
    if (v.type == ValueType::BOOL) return v.bVal;
    __y_type_mismatch(n, "bool()", v);
}
inline std::string __y_arg_str(const std::string &v, const char *) { return v; }
inline std::string __y_arg_str(const char *v, const char *) { return v; }
inline std::string __y_arg_str(const Value &v0, const char *n) {
    const Value &v = v0.type == ValueType::REFERENCE && v0.get_ptr_safe() ? *v0.get_ptr_safe() : v0;
    if (v.type == ValueType::STRING) return v.asString();
    __y_type_mismatch(n, "string()", v);
}
template <class T> [[noreturn]] inline T __y_missing_arg(const char *name) {
    throw MissingArgumentError(std::string("Missing required argument '") + name + "'", 0, 0);
}

// --- Environment Reference Lookups ---
// Env::lookup hands back a shared dummy for unknown names; the VM raises NameError instead
inline Var &__y_lookup(const std::shared_ptr<Env>& env, const std::string& name) {
    for (Env *e = env.get(); e; e = e->parent.get()) {
        auto it = e->vars.find(name);
        if (it != e->vars.end()) return it->second;
    }
    throw NameError("Undefined variable '" + name + "'", 0, 0);
}
inline Value __y_get(const std::shared_ptr<Env>& env, const std::string& name) {
    __y_lookup(env, name);
    return env->get(name);
}
inline void __y_assign(const std::shared_ptr<Env>& env, const std::string& name, Value v) {
    Var &var = __y_lookup(env, name);
    if (v.type == ValueType::REFERENCE) { env->set(name, v, var.isLocked, var.isConst); return; }
    __y_store_val(var.value, var.isConst, var.isLocked, v, var.alias);
}
inline Value __y_make_ref(const std::shared_ptr<Env>& env, const std::string& name) {
    auto& var = __y_lookup(env, name);
    Value r;
    if (var.alias) r = Value::Reference(var.alias, nullptr);
    else if (var.value.type == ValueType::REFERENCE && var.value.get_ptr_safe()) r = var.value;
    else r = Value::FromExisting(std::make_shared<VarRefObject>(env, name), ValueType::REFERENCE);
    if (var.isConst) r.isConst = true; // a reference to a const variable is const
    return r;
}
// isConst(x) / isLocked(x) of a variable that lives in the Env
inline Value __y_var_flag(const std::shared_ptr<Env>& env, const std::string& name, bool constFlag) {
    auto& var = __y_lookup(env, name);
    const Value *v = var.alias ? var.alias : &var.value;
    if (constFlag) return Value::Bool(var.isConst || (var.value.type == ValueType::REFERENCE && var.value.isConst) || (!var.alias && v->type != ValueType::REFERENCE && v->isConst));
    return Value::Bool(var.isLocked || (!var.alias && v->isLocked));
}
// `let r = @x`: a reference that is const (it points at a const place) makes a const binding
inline void __y_let(const std::shared_ptr<Env>& env, const char *name, const Value &v, bool locked, bool isConst) {
    env->set(name, v, locked, isConst || (v.type == ValueType::REFERENCE && v.isConst));
}

// `r = @y`: r now refers to y's place (a reference may not point at the place it is stored in)
inline void __y_rebind(Value &slot, const Value &ref) {
    checkRefLoop(ref, &slot, 0, 0);
    bool c = slot.isConst, l = slot.isLocked;
    slot = ref;
    slot.isConst = c;
    slot.isLocked = l;
}
inline void __y_rebind_env(const std::shared_ptr<Env> &env, const std::string &name, const Value &ref) {
    Var &var = __y_lookup(env, name);
    checkRefLoop(ref, &var.value, 0, 0);
    env->set(name, ref, var.isLocked, var.isConst);
}
inline Value __y_const(Value v) { v.isConst = true; return v; } // the value a `let const` holds
// `x = v` for a variable declared with a type: the VM's check (and coercion) against the declared spec
inline Value __y_typed(Value v, const std::shared_ptr<TypeSpec> &sp, const char *name) {
    enforceType(v, sp, std::string("'") + name + "'", 0, 0);
    return v;
}
// a plain parameter binds a shallow copy, a `$` parameter a deep one (a reference argument is read through first for `$`)
inline Value __y_shallow(Value v) {
    if (v.type == ValueType::REFERENCE || v.type == ValueType::INSTANCE || v.type == ValueType::CLASS) return v;
    if (!v.ref) { v.isConst = v.isLocked = false; return v; }
    Value r = shallowCopy(v);
    r.isConst = r.isLocked = false;
    return r;
}
inline Value __y_deep(Value v) {
    if (v.type == ValueType::REFERENCE) {
        Value *t = v.get_ptr_safe();
        v = t ? *t : Value::NoType();
    }
    CloneDunderScope scope; // like OP_DEEP_COPY: elements keep their own const flags
    Value r = deepCopy(v);
    r.isConst = r.isLocked = false;
    return r;
}
inline Value __y_typed_arg(Value v, const std::shared_ptr<TypeSpec> &sp, const char *name) {
    enforceType(v, sp, std::string("'") + name + "'", 0, 0);
    return v;
}
// the value of `name` as a call argument: a variable that is a reference stays one, anything else is read (copied) as usual
inline Value __y_arg_val(const std::shared_ptr<Env>& env, const std::string& name) {
    auto& var = __y_lookup(env, name);
    if (var.alias) return Value::Reference(var.alias, nullptr);
    if (var.value.type == ValueType::REFERENCE && var.value.get_ptr_safe()) return var.value;
    return env->get(name);
}

inline long long& __y_env_int_ref(const std::shared_ptr<Env>& env, const std::string& name) {
    auto& var = __y_lookup(env, name);
    if (var.alias) return var.alias->iVal;
    if (var.value.type == ValueType::REFERENCE && var.value.get_ptr_safe()) return var.value.get_ptr_safe()->iVal;
    return var.value.iVal;
}
inline double& __y_env_float_ref(const std::shared_ptr<Env>& env, const std::string& name) {
    auto& var = __y_lookup(env, name);
    if (var.alias) return var.alias->fVal;
    if (var.value.type == ValueType::REFERENCE && var.value.get_ptr_safe()) return var.value.get_ptr_safe()->fVal;
    return var.value.fVal;
}
inline bool& __y_env_bool_ref(const std::shared_ptr<Env>& env, const std::string& name) {
    auto& var = __y_lookup(env, name);
    if (var.alias) return var.alias->bVal;
    if (var.value.type == ValueType::REFERENCE && var.value.get_ptr_safe()) return var.value.get_ptr_safe()->bVal;
    return var.value.bVal;
}
inline Value& __y_env_val_ref(const std::shared_ptr<Env>& env, const std::string& name) {
    auto& var = __y_lookup(env, name);
    if (var.alias) return *var.alias;
    if (var.value.type == ValueType::REFERENCE && var.value.get_ptr_safe()) return *var.value.get_ptr_safe();
    if (var.isConst) var.value.isConst = true; // the place is const: a parameter bound to it must see that
    return var.value;
}
inline Value* __y_env_ptr(const std::shared_ptr<Env>& env, const std::string& name) {
    auto& var = __y_lookup(env, name);
    if (var.alias) return var.alias;
    if (var.value.type == ValueType::REFERENCE && var.value.get_ptr_safe()) return var.value.get_ptr_safe();
    return &var.value;
}

// --- Truthiness ---
inline bool __y_is_truthy(bool b) { return b; }
inline bool __y_is_truthy(long long n) { return n != 0; }
inline bool __y_is_truthy(double d) { return d != 0.0; }
inline bool __y_is_truthy(const std::string& s) { return !s.empty(); }
inline bool __y_is_truthy(const Value& v) { return v.isTruthy(); }

// --- Runtime-behaviour helpers: the VM's own rules for what the fast paths do not cover ---
// a native function is called as func(args, line, col) by the VM; keyword arguments are the PAIRED tail
inline int __y_pos_count(const std::vector<Value> &a) {
    int n = 0;
    while (n < (int)a.size() && a[n].type != ValueType::PAIRED) n++;
    return n;
}
// EvaluateConstBinary raises plain runtime_errors; the VM turns them into typed errors (throwOpError) and handles `list * int` itself
inline Value __y_binop(TokenType op, const Value &a, const Value &b) {
    try {
        if (op == TokenType::STAR && a.type == ValueType::LIST && b.type == ValueType::INT) {
            auto *l = static_cast<ListObject *>(a.ref.get());
            std::vector<Value> res;
            if (b.iVal > 0) {
                if ((long long)l->elements.size() * b.iVal > 1000000) throw MemoryError("List repetition too large", 0, 0);
                res.reserve(l->elements.size() * b.iVal);
                for (long long i = 0; i < b.iVal; i++)
                    for (const auto &el : l->elements) res.push_back(deepCopy(el));
            }
            return Value::List(res);
        }
        return EvaluateConstBinary(op, a, b);
    } catch (const std::runtime_error &e) {
        throwOpError(e, 0, 0);
    }
}
// dict and set literals are built the way OP_BUILD_DICT / OP_BUILD_SET do (last entry first), so iteration order is the VM's
inline Value __y_dict_lit(const std::vector<std::pair<Value, Value>> &kv) {
    auto dict = std::make_shared<DictObject>();
    for (size_t i = kv.size(); i-- > 0;) {
        Value key = kv[i].first;
        if (key.type == ValueType::LIST || key.type == ValueType::SET) {
            key = deepCopy(key);
            key.isConst = true;
        }
        if (!dict->items.count(key)) dict->items[key] = kv[i].second; // the last of equal keys wins
    }
    return Value::Dict(dict->items);
}
inline Value __y_set_lit(const std::vector<Value> &els) {
    auto set = std::make_shared<SetObject>();
    for (size_t i = els.size(); i-- > 0;) {
        if (els[i].type == ValueType::REFERENCE) throw OwnershipError("Cannot take a reference into a set (its elements cannot be referenced)", 0, 0);
        setAdd(set->elements, els[i]);
    }
    return Value::Set(set->elements);
}
// @base[index]: a reference to a list, vector or dict entry (OP_REF_INDEX)
inline Value __y_ref_index(Value base, const Value &index) {
    while (base.type == ValueType::REFERENCE && base.get_ptr_safe()) base = *base.get_ptr_safe();
    Value r;
    if (base.type == ValueType::LIST) {
        auto list = std::static_pointer_cast<ListObject>(base.ref);
        if (index.type == ValueType::BIGINT) throw IndexError("List index out of range", 0, 0);
        if (index.type != ValueType::INT) throw TypeError("List index must be an integer", 0, 0);
        long long idx = index.iVal, n = (long long)list->elements.size();
        if (idx < 0) idx += n;
        if (idx < 0 || idx >= n) throw IndexError("List index out of range", 0, 0);
        r = Value::FromExisting(std::make_shared<ListRefObject>(list, (int)idx), ValueType::REFERENCE);
    } else if (base.type == ValueType::VECTOR) {
        auto *vec = static_cast<VectorObject *>(base.ref.get());
        long long idx = index.asInt(), n = (long long)vec->elements.size();
        if (idx < 0) idx += n;
        if (idx < 0 || idx >= n) throw IndexError("Vector index out of range", 0, 0);
        r = Value::FromExisting(std::make_shared<VectorRefObject>(base.ref, (int)idx), ValueType::REFERENCE);
    } else if (base.type == ValueType::DICT) {
        auto d = std::static_pointer_cast<DictObject>(base.ref);
        if (d->items.find(index) == d->items.end()) throw KeyError("Cannot take a reference to a missing dictionary key", 0, 0);
        r = Value::FromExisting(std::make_shared<DictRefObject>(d, index), ValueType::REFERENCE);
    } else {
        throw OwnershipError("Cannot take reference of this type (" + typeSpecName(base.type) + " elements cannot be referenced)", 0, 0);
    }
    r.isConst = base.isConst;
    return r;
}

// for-each: the streams and the counter of OP_TO_STREAM / OP_UNPACK_DICT / OP_FOR_ITER. The counter lives in the generated loop
// (`skip n` adds to it); next(i) fills `v` with the loop variables of step i, false once any stream is exhausted.
struct __YLoop {
    std::vector<Value> streams;
    std::vector<Value> v;
    unsigned refMask = 0, constMask = 0;
    __YLoop(const std::vector<Value> &cols, unsigned refs, unsigned consts = 0) : refMask(refs), constMask(consts) {
        for (size_t i = 0; i < cols.size(); i++) {
            if ((refs & (1u << i))) { // `for @v in d` is refused for a dict
                const Value *p = &cols[i];
                while (p->type == ValueType::REFERENCE && p->get_ptr_safe()) p = p->get_ptr_safe();
                if (p->type == ValueType::DICT) throw OwnershipError("Cannot loop over the keys of a dictionary by reference", 0, 0);
            }
            streams.push_back(toStream(cols[i]));
        }
    }
    // `for k, v in x`: a dict (keys, values; values as references with `@v`) or a sequence of pairs
    __YLoop(const Value &x0, unsigned refs, bool dictUnpack, unsigned consts = 0) : refMask(refs & 1u), constMask(consts) {
        (void)dictUnpack;
        if (refs & 1u) throw OwnershipError("Cannot loop over the keys of a dictionary by reference", 0, 0);
        Value x = x0;
        while (x.type == ValueType::REFERENCE && x.get_ptr_safe()) x = *x.get_ptr_safe();
        std::vector<Value> ks, vs;
        if (x.type == ValueType::LIST || x.type == ValueType::TUPLE) {
            const auto &els = x.type == ValueType::LIST ? static_cast<ListObject *>(x.ref.get())->elements : static_cast<TupleObject *>(x.ref.get())->elements;
            for (const Value &e : els) {
                if (e.type != ValueType::TUPLE && e.type != ValueType::LIST)
                    throw TypeError("Cannot unpack " + std::string(typeName(e.type)) + "() into two variables (expected pairs)", 0, 0);
                const auto &pr = e.type == ValueType::LIST ? static_cast<ListObject *>(e.ref.get())->elements : static_cast<TupleObject *>(e.ref.get())->elements;
                if (pr.size() != 2) throw TypeError("Cannot unpack a " + std::to_string(pr.size()) + "-element pair into two variables", 0, 0);
                ks.push_back(pr[0]);
                vs.push_back(pr[1]);
            }
            if (refs & 2u) throw TypeError("Cannot unpack a " + std::string(typeName(x.type)) + "() into two variables with '@' (only a dict gives references; a list of pairs is a copy)", 0, 0);
        } else if (x.type == ValueType::DICT) {
            auto d = std::static_pointer_cast<DictObject>(x.ref);
            for (const auto &pair : d->items) {
                ks.push_back(pair.first);
                if (refs & 2u) {
                    Value r = Value::FromExisting(std::make_shared<DictRefObject>(d, pair.first), ValueType::REFERENCE);
                    r.isConst = x.isConst;
                    vs.push_back(r);
                } else {
                    vs.push_back(pair.second);
                }
            }
            refMask = 0; // the values already are references
        } else {
            throw TypeError("Cannot unpack a " + std::string(typeName(x.type)) + "() into two variables (needs a dict or a list of pairs)", 0, 0);
        }
        streams.push_back(Value::List(ks));
        streams.push_back(Value::List(vs));
    }
    Value toStream(const Value &c) {
        if (c.type == ValueType::INSTANCE) {
            auto d = tryCastDunder(c, "__traverse__", 0, 0, transpiled_vm.globals, transpiled_vm.methodResolver, transpiled_vm.importResolver);
            if (d.first) return d.second;
        }
        return transpiled_vm.prepareIterable(c, 0, 0);
    }
    bool next(long long &i) {
        if (i < 0) i = 0; // `skip -n` past the start begins again at the first element
        v.clear();
        for (size_t k = 0; k < streams.size(); k++) {
            Value &s = streams[k];
            bool ref = refMask & (1u << k);
            if (ref && (s.type == ValueType::STRING || s.type == ValueType::RANGE || s.type == ValueType::SET))
                throw TypeError(std::string("Cannot loop by reference over a ") + typeName(s.type) + "(): its items are not stored places", 0, 0);
            if (s.type == ValueType::LIST) {
                auto *l = static_cast<ListObject *>(s.ref.get());
                if (i >= (long long)l->elements.size()) return false;
                if (ref) v.push_back(Value::FromExisting(std::make_shared<ListRefObject>(std::static_pointer_cast<ListObject>(s.ref), (int)i), ValueType::REFERENCE));
                else v.push_back(l->elements[i]);
            } else if (s.type == ValueType::TUPLE) {
                auto *t = static_cast<TupleObject *>(s.ref.get());
                if (i >= (long long)t->elements.size()) return false;
                v.push_back(t->elements[i]);
            } else if (s.type == ValueType::SET) {
                auto *st = static_cast<SetObject *>(s.ref.get());
                s = Value::List(std::vector<Value>(st->elements.begin(), st->elements.end())); // a snapshot
                auto *l = static_cast<ListObject *>(s.ref.get());
                if (i >= (long long)l->elements.size()) return false;
                v.push_back(l->elements[i]);
            } else if (s.type == ValueType::STRING) {
                std::string str = s.asString();
                if (i >= (long long)str.size()) return false;
                v.push_back(Value::String(std::string(1, str[i])));
            } else if (s.type == ValueType::VECTOR) {
                auto *vec = static_cast<VectorObject *>(s.ref.get());
                if (i >= (long long)vec->elements.size()) return false;
                if (ref) v.push_back(Value::FromExisting(std::make_shared<VectorRefObject>(s.ref, (int)i), ValueType::REFERENCE));
                else v.push_back(vec->elements[i]);
            } else if (s.type == ValueType::RANGE) {
                auto *r = static_cast<RangeObject *>(s.ref.get());
                double cur = r->start + (r->step * i);
                bool in = r->step > 0 ? (r->endInclusive ? cur <= r->end : cur < r->end) : (r->endInclusive ? cur >= r->end : cur > r->end);
                if (!in) return false;
                v.push_back(r->isFloat ? Value::Float(cur) : Value::Int((long long)cur));
            } else {
                throw TypeError("Unsupported stream type in iterator", 0, 0);
            }
        }
        for (size_t k = 0; k < v.size(); k++) { // `for v in l` binds a copy; `@v` aliases
            if (!(refMask & (1u << k)) && v[k].type != ValueType::REFERENCE) {
                v[k] = shallowCopy(v[k]);
                v[k].isLocked = false;
                v[k].isConst = false;
            }
            if (constMask & (1u << k)) v[k].isConst = true;
        }
        return true;
    }
};

// `skip n` inside a for-each: moves the loop counter, saturating like OP_SKIP_ITER
inline void __y_skip(long long &idx, const Value &amount) {
    if (amount.type == ValueType::BIGINT) throw ValueError("skip amount is too large (it must fit a 64-bit int)", 0, 0);
    if (amount.type != ValueType::INT) throw TypeError("skip amount must be an int, got " + std::string(typeName(amount.type)) + "()", 0, 0);
    if (__builtin_add_overflow(idx, amount.iVal, &idx)) idx = amount.iVal > 0 ? LLONG_MAX - 1 : LLONG_MIN;
    else if (idx == LLONG_MAX) idx = LLONG_MAX - 1;
}
// binds a loop variable for one step: a const one (`for @const v`, or a tuple element read by reference) is a fresh const binding
inline void __y_bind_loop(const std::shared_ptr<Env> &env, const char *name, const Value &v) {
    auto it = env->vars.find(name);
    if (it != env->vars.end() && (v.isConst || it->second.isConst)) env->vars.erase(it);
    env->set(name, v, false, v.isConst);
}
// (a, b): a reference cannot be an element of a tuple
inline Value __y_tuple_lit(std::vector<Value> els) {
    for (const auto &e : els)
        if (e.type == ValueType::REFERENCE) throw OwnershipError("Cannot take a reference into a tuple (tuple elements cannot be referenced)", 0, 0);
    return Value::Tuple(std::move(els));
}
// xor (0), nxor (1), nand (2), nor (3) of two already evaluated operands
inline Value __y_logic(int kind, const std::array<Value, 2> &v) {
    bool a = v[0].isTruthy(), b = v[1].isTruthy();
    switch (kind) {
    case 0: return Value::Bool(a != b);
    case 1: return Value::Bool(a == b);
    case 2: return Value::Bool(!(a && b));
    default: return Value::Bool(!(a || b));
    }
}
// `a is b`: identity for objects, an instance test for `e is SomeClass`, equal value for scalars (OP_IS)
inline bool __y_is(const Value &a0, const Value &b0) {
    const Value &a = a0.type == ValueType::REFERENCE && a0.get_ptr_safe() ? *a0.get_ptr_safe() : a0;
    const Value &b = b0.type == ValueType::REFERENCE && b0.get_ptr_safe() ? *b0.get_ptr_safe() : b0;
    if (a.type == ValueType::INSTANCE && b.type == ValueType::CLASS) {
        auto *want = static_cast<ClassObject *>(b.ref.get());
        for (auto *c : static_cast<InstanceObject *>(a.ref.get())->klass->mro)
            if (c == want) return true;
        return false;
    }
    if (a.type != b.type) return false;
    if (a.ref != nullptr || b.ref != nullptr) return a.ref.get() == b.ref.get();
    return a.strictEquals(b);
}
inline Value __y_bitnot(const Value &v0) {
    const Value &v = v0.type == ValueType::REFERENCE && v0.get_ptr_safe() ? *v0.get_ptr_safe() : v0;
    if (v.type == ValueType::INT) return Value::Int(~v.iVal);
    if (v.type == ValueType::BOOL) return Value::Int(~(long long)v.bVal);
    if (v.type == ValueType::BIGINT) return __y_binop(TokenType::MINUS, Value::Int(-1), v);
    throw TypeError("Bitwise NOT requires an integer", 0, 0);
}
// ordering of `<` (0), `<=` (1), `>` (2), `>=` (3) for anything but int/int and float/float, as OP_LT..OP_GTE
inline bool __y_cmp_slow(int mode, const Value &a, const Value &b) {
    requireOrderable(a, b, 0, 0);
    bool r;
    auto less = [](const Value &x, const Value &y) { return lessValue(x, y, transpiled_vm.globals, transpiled_vm.methodResolver, transpiled_vm.importResolver); };
    bool nan = (a.type == ValueType::FLOAT && std::isnan(a.fVal)) || (b.type == ValueType::FLOAT && std::isnan(b.fVal));
    if (setOrder(a, b, mode, r)) return r;
    if (mode == 0) return less(a, b);
    if (mode == 2) return less(b, a);
    if (nan) return false;
    return mode == 1 ? !less(b, a) : !less(a, b);
}

// --- Comparisons ---
inline bool __y_lt(long long a, long long b) { return a < b; }
inline bool __y_lt(double a, double b) { return a < b; }
inline bool __y_lt(const Value& a, const Value& b) {
    if (a.type == ValueType::INT && b.type == ValueType::INT) return a.iVal < b.iVal;
    if (a.type == ValueType::FLOAT && b.type == ValueType::FLOAT) return a.fVal < b.fVal;
    return __y_cmp_slow(0, a, b);
}
inline bool __y_lt(const Value& a, long long b) {
    if (a.type == ValueType::INT) return a.iVal < b;
    return __y_cmp_slow(0, a, Value::Int(b));
}
inline bool __y_lt(long long a, const Value& b) {
    if (b.type == ValueType::INT) return a < b.iVal;
    return __y_cmp_slow(0, Value::Int(a), b);
}

inline bool __y_lte(long long a, long long b) { return a <= b; }
inline bool __y_lte(double a, double b) { return a <= b; }
inline bool __y_lte(const Value& a, const Value& b) {
    if (a.type == ValueType::INT && b.type == ValueType::INT) return a.iVal <= b.iVal;
    if (a.type == ValueType::FLOAT && b.type == ValueType::FLOAT) return a.fVal <= b.fVal;
    return __y_cmp_slow(1, a, b);
}
inline bool __y_lte(const Value& a, long long b) {
    if (a.type == ValueType::INT) return a.iVal <= b;
    return __y_cmp_slow(1, a, Value::Int(b));
}
inline bool __y_lte(long long a, const Value& b) {
    if (b.type == ValueType::INT) return a <= b.iVal;
    return __y_cmp_slow(1, Value::Int(a), b);
}

inline bool __y_gt(long long a, long long b) { return a > b; }
inline bool __y_gt(double a, double b) { return a > b; }
inline bool __y_gt(const Value& a, const Value& b) {
    if (a.type == ValueType::INT && b.type == ValueType::INT) return a.iVal > b.iVal;
    if (a.type == ValueType::FLOAT && b.type == ValueType::FLOAT) return a.fVal > b.fVal;
    return __y_cmp_slow(2, a, b);
}
inline bool __y_gt(const Value& a, long long b) {
    if (a.type == ValueType::INT) return a.iVal > b;
    return __y_cmp_slow(2, a, Value::Int(b));
}
inline bool __y_gt(long long a, const Value& b) {
    if (b.type == ValueType::INT) return a > b.iVal;
    return __y_cmp_slow(2, Value::Int(a), b);
}

inline bool __y_gte(long long a, long long b) { return a >= b; }
inline bool __y_gte(double a, double b) { return a >= b; }
inline bool __y_gte(const Value& a, const Value& b) {
    if (a.type == ValueType::INT && b.type == ValueType::INT) return a.iVal >= b.iVal;
    if (a.type == ValueType::FLOAT && b.type == ValueType::FLOAT) return a.fVal >= b.fVal;
    return __y_cmp_slow(3, a, b);
}
inline bool __y_gte(const Value& a, long long b) {
    if (a.type == ValueType::INT) return a.iVal >= b;
    return __y_cmp_slow(3, a, Value::Int(b));
}
inline bool __y_gte(long long a, const Value& b) {
    if (b.type == ValueType::INT) return a >= b.iVal;
    return __y_cmp_slow(3, Value::Int(a), b);
}

// `==` is truthiness equality (Value::looseEquals, as OP_EQ); `===` compares values
template <typename A, typename B> inline bool __y_eq(const A& a, const B& b) { return __y_is_truthy(a) == __y_is_truthy(b); }
template <typename A, typename B> inline bool __y_neq(const A& a, const B& b) { return !__y_eq(a, b); }

// --- Strict Equality Helpers ---
inline bool __y_strict_eq(const Value& a, const Value& b) { return a.strictEquals(b); }
inline bool __y_strict_eq(long long a, long long b) { return a == b; }
inline bool __y_strict_eq(double a, double b) { return a == b; }
inline bool __y_strict_eq(bool a, bool b) { return a == b; }
inline bool __y_strict_eq(const std::string& a, const std::string& b) { return a == b; }
inline bool __y_strict_eq(const char* a, const std::string& b) { return std::string(a) == b; }
inline bool __y_strict_eq(const std::string& a, const char* b) { return a == std::string(b); }

inline bool __y_strict_eq(long long a, const Value& b) { return b.type == ValueType::INT && a == b.iVal; }
inline bool __y_strict_eq(const Value& a, long long b) { return a.type == ValueType::INT && a.iVal == b; }
inline bool __y_strict_eq(int a, const Value& b) { return b.type == ValueType::INT && (long long)a == b.iVal; }
inline bool __y_strict_eq(const Value& a, int b) { return a.type == ValueType::INT && a.iVal == (long long)b; }
inline bool __y_strict_eq(double a, const Value& b) { return b.type == ValueType::FLOAT && a == b.fVal; }
inline bool __y_strict_eq(const Value& a, double b) { return a.type == ValueType::FLOAT && a.fVal == b; }
inline bool __y_strict_eq(bool a, const Value& b) { return b.type == ValueType::BOOL && a == b.bVal; }
inline bool __y_strict_eq(const Value& a, bool b) { return a.type == ValueType::BOOL && a.bVal == b; }
inline bool __y_strict_eq(const std::string& a, const Value& b) { return b.type == ValueType::STRING && a == b.asString(); }
inline bool __y_strict_eq(const Value& a, const std::string& b) { return a.type == ValueType::STRING && a.asString() == b; }
inline bool __y_strict_eq(const char* a, const Value& b) { return b.type == ValueType::STRING && std::string(a) == b.asString(); }
inline bool __y_strict_eq(const Value& a, const char* b) { return a.type == ValueType::STRING && a.asString() == std::string(b); }

template <typename T1, typename T2>
inline bool __y_strict_eq(const T1& a, const T2& b) {
    if constexpr (std::is_same_v<T1, T2>) return a == b;
    else return false;
}

template <typename T1, typename T2>
inline bool __y_strict_neq(const T1& a, const T2& b) {
    return !__y_strict_eq(a, b);
}

// --- Membership Helpers ---
inline bool __y_is_in(const Value& lhs, const Value& rhs) {
    if (rhs.type == ValueType::STRING) {
        if (lhs.type != ValueType::STRING) return false;
        return rhs.asString().find(lhs.asString()) != std::string::npos;
    }
    if (rhs.type == ValueType::LIST) {
        auto* list = static_cast<ListObject*>(rhs.ref.get());
        for (const auto& item : list->elements) {
            if (item.strictEquals(lhs)) return true;
        }
        return false;
    }
    if (rhs.type == ValueType::TUPLE) {
        auto* tup = static_cast<TupleObject*>(rhs.ref.get());
        for (const auto& item : tup->elements) {
            if (item.strictEquals(lhs)) return true;
        }
        return false;
    }
    if (rhs.type == ValueType::DICT) {
        auto* d = static_cast<DictObject*>(rhs.ref.get());
        return d->items.count(lhs) > 0;
    }
    if (rhs.type == ValueType::SET) {
        auto* s = static_cast<SetObject*>(rhs.ref.get());
        return s->elements.count(lhs) > 0;
    }
    if (rhs.type == ValueType::RANGE) {
        auto* rng = static_cast<RangeObject*>(rhs.ref.get());
        if (!lhs.isNumber()) return false;
        double val = lhs.asFloat();
        if (!rng->isValid) return false;
        bool inBounds = (rng->step > 0)
            ? (val >= rng->start && (rng->endInclusive ? val <= rng->end : val < rng->end))
            : (val <= rng->start && (rng->endInclusive ? val >= rng->end : val > rng->end));
        if (!inBounds) return false;
        if (!rng->isFloat && lhs.type == ValueType::INT) {
            return ((long long)(val - rng->start) % (long long)rng->step == 0);
        }
        return inBounds;
    }
    return false;
}
inline bool __y_is_not_in(const Value& lhs, const Value& rhs) {
    return !__y_is_in(lhs, rhs);
}

// --- Arithmetic Helpers ---
inline Value __y_add(const Value& a, const Value& b);
inline Value __y_sub(const Value& a, const Value& b);
inline Value __y_mul(const Value& a, const Value& b);
inline Value __y_div(const Value& a, const Value& b);

inline Value __y_add(long long a, long long b) {
    long long res;
    if (!__builtin_add_overflow(a, b, &res)) return Value::Int(res);
    return BigIntObject::add(Value::BigInt(a), Value::BigInt(b));
}
inline Value __y_add(long long a, const Value& b) {
    if (b.type == ValueType::INT) {
        long long res;
        if (!__builtin_add_overflow(a, b.iVal, &res)) return Value::Int(res);
        return BigIntObject::add(Value::BigInt(a), Value::BigInt(b.iVal));
    }
    return __y_add(Value::Int(a), b);
}
inline Value __y_add(const Value& a, long long b) {
    if (a.type == ValueType::INT) {
        long long res;
        if (!__builtin_add_overflow(a.iVal, b, &res)) return Value::Int(res);
        return BigIntObject::add(Value::BigInt(a.iVal), Value::BigInt(b));
    }
    return __y_add(a, Value::Int(b));
}
inline Value __y_add(double a, double b) { return Value::Float(a + b); }
inline Value __y_add(const Value& a, double b) { return __y_add(a, Value::Float(b)); }
inline Value __y_add(double a, const Value& b) { return __y_add(Value::Float(a), b); }

inline Value __y_add(const Value& a, const Value& b) {
    if (a.type == ValueType::INT && b.type == ValueType::INT) {
        long long res;
        if (!__builtin_add_overflow(a.iVal, b.iVal, &res)) return Value::Int(res);
        return BigIntObject::add(Value::BigInt(a.iVal), Value::BigInt(b.iVal));
    }
    if (a.type == ValueType::FLOAT && b.type == ValueType::FLOAT) {
        return Value::Float(a.fVal + b.fVal);
    }
    return __y_binop(TokenType::PLUS, a, b);
}

inline Value __y_sub(long long a, long long b) {
    long long res;
    if (!__builtin_sub_overflow(a, b, &res)) return Value::Int(res);
    return BigIntObject::sub(Value::BigInt(a), Value::BigInt(b));
}
inline Value __y_sub(long long a, const Value& b) {
    if (b.type == ValueType::INT) {
        long long res;
        if (!__builtin_sub_overflow(a, b.iVal, &res)) return Value::Int(res);
        return BigIntObject::sub(Value::BigInt(a), Value::BigInt(b.iVal));
    }
    return __y_sub(Value::Int(a), b);
}
inline Value __y_sub(const Value& a, long long b) {
    if (a.type == ValueType::INT) {
        long long res;
        if (!__builtin_sub_overflow(a.iVal, b, &res)) return Value::Int(res);
        return BigIntObject::sub(Value::BigInt(a.iVal), Value::BigInt(b));
    }
    return __y_sub(a, Value::Int(b));
}
inline Value __y_sub(double a, double b) { return Value::Float(a - b); }
inline Value __y_sub(const Value& a, double b) { return __y_sub(a, Value::Float(b)); }
inline Value __y_sub(double a, const Value& b) { return __y_sub(Value::Float(a), b); }

inline Value __y_sub(const Value& a, const Value& b) {
    if (a.type == ValueType::INT && b.type == ValueType::INT) {
        long long res;
        if (!__builtin_sub_overflow(a.iVal, b.iVal, &res)) return Value::Int(res);
        return BigIntObject::sub(Value::BigInt(a.iVal), Value::BigInt(b.iVal));
    }
    if (a.type == ValueType::FLOAT && b.type == ValueType::FLOAT) {
        return Value::Float(a.fVal - b.fVal);
    }
    return __y_binop(TokenType::MINUS, a, b);
}

inline Value __y_mul(long long a, long long b) {
    long long res;
    if (!__builtin_mul_overflow(a, b, &res)) return Value::Int(res);
    return BigIntObject::mul(Value::BigInt(a), Value::BigInt(b));
}
inline Value __y_mul(long long a, const Value& b) {
    if (b.type == ValueType::INT) {
        long long res;
        if (!__builtin_mul_overflow(a, b.iVal, &res)) return Value::Int(res);
        return BigIntObject::mul(Value::BigInt(a), Value::BigInt(b.iVal));
    }
    return __y_mul(Value::Int(a), b);
}
inline Value __y_mul(const Value& a, long long b) {
    if (a.type == ValueType::INT) {
        long long res;
        if (!__builtin_mul_overflow(a.iVal, b, &res)) return Value::Int(res);
        return BigIntObject::mul(Value::BigInt(a.iVal), Value::BigInt(b));
    }
    return __y_mul(a, Value::Int(b));
}
inline Value __y_mul(double a, double b) { return Value::Float(a * b); }
inline Value __y_mul(const Value& a, double b) { return __y_mul(a, Value::Float(b)); }
inline Value __y_mul(double a, const Value& b) { return __y_mul(Value::Float(a), b); }

inline Value __y_mul(const Value& a, const Value& b) {
    if (a.type == ValueType::INT && b.type == ValueType::INT) {
        long long res;
        if (!__builtin_mul_overflow(a.iVal, b.iVal, &res)) return Value::Int(res);
        return BigIntObject::mul(Value::BigInt(a.iVal), Value::BigInt(b.iVal));
    }
    if (a.type == ValueType::FLOAT && b.type == ValueType::FLOAT) {
        return Value::Float(a.fVal * b.fVal);
    }
    return __y_binop(TokenType::STAR, a, b);
}

inline Value __y_div(long long a, long long b) {
    if (b == 0) throw DivisionByZeroError("Division by zero", 0, 0);
    return Value::Float((double)a / (double)b);
}
inline Value __y_div(long long a, const Value& b) { return __y_div(Value::Int(a), b); }
inline Value __y_div(const Value& a, long long b) {
    if (b == 0) throw DivisionByZeroError("Division by zero", 0, 0);
    return __y_div(a, Value::Float((double)b));
}
inline Value __y_div(double a, double b) {
    if (b == 0.0) throw DivisionByZeroError("Division by zero", 0, 0);
    return Value::Float(a / b);
}
inline Value __y_div(const Value& a, double b) {
    if (b == 0.0) throw DivisionByZeroError("Division by zero", 0, 0);
    return __y_div(a, Value::Float(b));
}
inline Value __y_div(double a, const Value& b) { return __y_div(Value::Float(a), b); }

inline Value __y_div(const Value& a, const Value& b) {
    if (a.isNumber() && b.isNumber()) {
        double db = b.asFloat();
        if (db == 0.0) throw DivisionByZeroError("Division by zero", 0, 0);
        return Value::Float(a.asFloat() / db);
    }
    return __y_binop(TokenType::SLASH, a, b);
}

// --- Zero-Overhead Container Accessors ---
inline std::vector<Value>* __y_get_vector_ptr(Value& val) {
    if (val.type == ValueType::REFERENCE && val.get_ptr_safe()) {
        return __y_get_vector_ptr(*val.get_ptr_safe());
    }
    if (val.type == ValueType::LIST) {
        return &static_cast<ListObject*>(val.ref.get())->elements;
    } else if (val.type == ValueType::VECTOR) {
        return &static_cast<VectorObject*>(val.ref.get())->elements;
    } else if (val.type == ValueType::TUPLE) {
        return &static_cast<TupleObject*>(val.ref.get())->elements;
    }
    return nullptr;
}

inline const std::vector<Value>* __y_get_vector_ptr(const Value& val) {
    if (val.type == ValueType::REFERENCE && val.get_ptr_safe()) {
        return __y_get_vector_ptr(*val.get_ptr_safe());
    }
    if (val.type == ValueType::LIST) {
        return &static_cast<const ListObject*>(val.ref.get())->elements;
    } else if (val.type == ValueType::VECTOR) {
        return &static_cast<const VectorObject*>(val.ref.get())->elements;
    } else if (val.type == ValueType::TUPLE) {
        return &static_cast<const TupleObject*>(val.ref.get())->elements;
    }
    return nullptr;
}

inline std::unordered_map<Value, Value, ValueHash, ValueEqual>* __y_get_dict_ptr(Value& val) {
    if (val.type == ValueType::REFERENCE && val.get_ptr_safe()) {
        return __y_get_dict_ptr(*val.get_ptr_safe());
    }
    if (val.type == ValueType::DICT) {
        return &static_cast<DictObject*>(val.ref.get())->items;
    }
    return nullptr;
}

inline const std::unordered_map<Value, Value, ValueHash, ValueEqual>* __y_get_dict_ptr(const Value& val) {
    if (val.type == ValueType::REFERENCE && val.get_ptr_safe()) {
        return __y_get_dict_ptr(*val.get_ptr_safe());
    }
    if (val.type == ValueType::DICT) {
        return &static_cast<const DictObject*>(val.ref.get())->items;
    }
    return nullptr;
}

// --- Sequence Materialization Helper ---
inline std::vector<Value> __y_to_vector(const Value& val) {
    if (const auto* vec = __y_get_vector_ptr(val)) {
        return *vec;
    } else if (val.type == ValueType::STRING) {
        std::string s = val.asString();
        std::vector<Value> res;
        res.reserve(s.size());
        for (char c : s) res.push_back(Value::String(std::string(1, c)));
        return res;
    } else if (val.type == ValueType::SET) {
        auto* s = static_cast<SetObject*>(val.ref.get());
        std::vector<Value> res;
        res.reserve(s->elements.size());
        for (const auto& elem : s->elements) res.push_back(elem);
        return res;
    } else if (val.type == ValueType::RANGE) {
        auto* rng = static_cast<RangeObject*>(val.ref.get());
        std::vector<Value> res;
        if (rng && rng->isValid && rng->step != 0) {
            if (rng->step > 0) {
                for (double d = rng->start; rng->endInclusive ? (d <= rng->end) : (d < rng->end); d += rng->step) {
                    res.push_back(rng->isFloat ? Value::Float(d) : Value::Int((long long)d));
                }
            } else {
                for (double d = rng->start; rng->endInclusive ? (d >= rng->end) : (d > rng->end); d += rng->step) {
                    res.push_back(rng->isFloat ? Value::Float(d) : Value::Int((long long)d));
                }
            }
        }
        return res;
    }
    return {};
}

// --- Optimized Indexing ---
// same lookup and errors as the VM's OP_GET_INDEX (slices included)
// base[index] as OP_GET_INDEX: an element of a const value is const
inline Value __y_get_index(const Value& base0, const Value& index) {
    if (base0.type == ValueType::LIST && index.type == ValueType::INT) {
        const auto &el = static_cast<ListObject *>(base0.ref.get())->elements;
        long long k = index.iVal < 0 ? index.iVal + (long long)el.size() : index.iVal;
        if (k >= 0 && k < (long long)el.size()) {
            Value e = el[k];
            if (base0.isConst) e.isConst = true;
            return e;
        }
    }
    bool baseConst = base0.isConst;
    Value base = base0;
    while (base.type == ValueType::REFERENCE) {
        if (!base.get_ptr_safe()) throw RuntimeError("Dead-end reference", 0, 0);
        baseConst = baseConst || base.get_ptr_safe()->isConst;
        base = *base.get_ptr_safe();
    }
    Value r = indexValue(base, index, 0, 0);
    if (baseConst) r.isConst = true;
    return r;
}
inline Value __y_get_index(const Value& base, long long idx) { return __y_get_index(base, Value::Int(idx)); }
inline Value __y_slice(const Value& start, const Value& end, const Value& step) {
    Value v;
    v.type = ValueType::SLICE;
    v.ref = std::make_shared<SliceObject>(start, end, step);
    return v;
}
inline Value __y_range(const Value& start, const Value& end, const Value& step, bool si, bool ei) {
    checkRangeBounds(start, end, step, 0, 0);
    bool isFloat = start.type == ValueType::FLOAT || end.type == ValueType::FLOAT || step.type == ValueType::FLOAT;
    if (step.asFloat() == 0) throw ValueError("range step must not be zero", 0, 0);
    return Value::Range(start.asFloat(), end.asFloat(), step.asFloat(), si, ei, isFloat);
}
// @l[i]: a reference to a list element (negative i counts from the end, as in the VM)
inline Value __y_list_ref(Value base, long long i) {
    while (base.type == ValueType::REFERENCE && base.get_ptr_safe()) base = *base.get_ptr_safe();
    if (base.type != ValueType::LIST) throw TypeError("Only list elements can be referenced", 0, 0);
    auto list = std::static_pointer_cast<ListObject>(base.ref);
    long long n = (long long)list->elements.size();
    if (i < 0) i += n;
    if (i < 0 || i >= n) throw IndexError("List index out of range", 0, 0);
    return Value::FromExisting(std::make_shared<ListRefObject>(list, (int)i), ValueType::REFERENCE);
}

// `base[index] = val`, the checks and errors of OP_SET_INDEX (the base may be a reference or a const variable's value)
inline void __y_set_index(const Value& base0, const Value& index0, const Value& val) {
    Value base = base0;
    while (base.type == ValueType::REFERENCE && base.get_ptr_safe()) base = *base.get_ptr_safe();
    if (base.isConst) throw ConstError("Cannot modify a const value", 0, 0);
    Value index = index0;
    while (index.type == ValueType::REFERENCE && index.get_ptr_safe()) index = *index.get_ptr_safe();
    auto plainIndex = [&]() { return index.isNumber() && index.type != ValueType::FLOAT && index.type != ValueType::BOOL; };
    if (base.type == ValueType::LIST) {
        auto *list = static_cast<ListObject *>(base.ref.get());
        if (index.type == ValueType::RANGE) {
            auto *r = static_cast<RangeObject *>(index.ref.get());
            if (r->isFloat || (r->isValid && r->step <= 0))
                throw IndexError("A range used as an index must be a non-empty integer range with a positive step", 0, 0);
            long long lo = (long long)r->start + (r->startInclusive ? 0 : (long long)r->step);
            long long hi = r->isValid ? (long long)r->end + (r->endInclusive ? 1 : 0) : lo;
            index = Value::Slice(Value::Int(lo), Value::Int(hi), Value::Int((long long)(r->isValid ? r->step : 1)));
        }
        if (index.type == ValueType::SLICE) {
            auto *sl = static_cast<SliceObject *>(index.ref.get());
            if (sl->step.type == ValueType::INT && sl->step.asInt() != 1) throw ValueError("Slice assignment does not support a step", 0, 0);
            std::vector<Value> repl;
            if (val.type == ValueType::LIST) repl = static_cast<ListObject *>(val.ref.get())->elements;
            else if (val.type == ValueType::TUPLE) repl = static_cast<TupleObject *>(val.ref.get())->elements;
            else throw TypeError("Slice assignment needs a list or tuple", 0, 0);
            long long len = (long long)list->elements.size();
            long long a = sl->start.type == ValueType::INT ? sl->start.asInt() : 0;
            long long b = sl->end.type == ValueType::INT ? sl->end.asInt() : len;
            if (a < 0) a += len;
            if (b < 0) b += len;
            a = std::max(0LL, std::min(a, len));
            b = std::max(a, std::min(b, len));
            for (const auto &r : repl) checkElementWrite(base, r, 0, 0);
            list->elements.erase(list->elements.begin() + a, list->elements.begin() + b);
            list->elements.insert(list->elements.begin() + a, repl.begin(), repl.end());
            return;
        }
        if (!plainIndex()) throw TypeError("List index must be a number", 0, 0);
        long long idx = index.asInt();
        if (idx < 0) idx += list->elements.size();
        if (idx < 0 || idx >= (long long)list->elements.size()) throw IndexError("List assignment index out of range", 0, 0);
        checkElementWrite(base, val, 0, 0);
        checkRefLoop(val, &list->elements[idx], 0, 0);
        list->elements[idx] = val;
    } else if (base.type == ValueType::DICT) {
        auto *dict = static_cast<DictObject *>(base.ref.get());
        if (index.type == ValueType::LIST || index.type == ValueType::SET) {
            index = deepCopy(index);
            index.isConst = true;
        }
        checkDictWrite(base, index, val, 0, 0);
        if (auto it = dict->items.find(index); it != dict->items.end()) checkRefLoop(val, &it->second, 0, 0);
        dict->items[index] = val;
    } else if (base.type == ValueType::STRING) {
        auto *str = static_cast<StringObject *>(base.ref.get());
        if (!plainIndex()) throw TypeError("String index must be a number", 0, 0);
        long long idx = index.asInt();
        if (idx < 0) idx += str->value.size();
        if (idx < 0 || idx >= (long long)str->value.size()) throw IndexError("String assignment index out of range", 0, 0);
        if (val.type != ValueType::STRING) throw TypeError("String item assignment needs a string, got " + std::string(typeName(val.type)) + "()", 0, 0);
        if (val.asString().size() != 1) throw ValueError("String element assignment needs a one-character string (strings keep their length)", 0, 0);
        str->value[idx] = val.asString()[0];
    } else if (base.type == ValueType::VECTOR) {
        auto *vec = static_cast<VectorObject *>(base.ref.get());
        if (!plainIndex()) throw TypeError("Vector index must be a number", 0, 0);
        long long idx = index.asInt();
        if (idx < 0) idx += vec->elements.size();
        if (idx < 0 || idx >= (long long)vec->elements.size()) throw IndexError("Vector assignment index out of range", 0, 0);
        if (!val.isNumber()) throw TypeError("Vector items must be numbers, got " + std::string(typeName(val.type)) + "()", 0, 0);
        checkElementWrite(base, val, 0, 0);
        vec->elements[idx] = val;
    } else if (base.type == ValueType::SET) {
        throw TypeError("Sets are unordered collections and do not support indexing or slicing.", 0, 0);
    } else if (base.type == ValueType::TUPLE) {
        throw MutationError("Tuple object does not support item assignment", 0, 0);
    } else {
        throw MutationError("Object does not support item assignment", 0, 0);
    }
}
inline void __y_set_index(const Value& base, long long idx, const Value& val) { __y_set_index(base, Value::Int(idx), val); }

// --- Dynamic Function Invocation ---
inline Value __y_call(Value callee, const std::vector<Value>& args) {
    if (callee.type == ValueType::REFERENCE && callee.get_ptr_safe()) callee = *callee.get_ptr_safe();
    if (callee.type == ValueType::NATIVE_FUNCTION) {
        auto* nf = static_cast<NativeFunctionObject*>(callee.ref.get());
        int pos_count = 0;
        while (pos_count < (int)args.size() && args[pos_count].type != ValueType::PAIRED) pos_count++;
        int kw_count = (int)args.size() - pos_count;
        return nf->func(args, pos_count, kw_count);
    } else if (callee.type == ValueType::CLASS) {
        auto* cls = static_cast<ClassObject*>(callee.ref.get());
        Value instance = Value::Instance(callee);
        ClassObject* owner = nullptr;
        for (auto* anc : cls->mro) if (anc->methods.count("__construct__")) { owner = anc; break; }
        if (owner) {
            Value initMethod = owner->methods["__construct__"].func;
            if (initMethod.type == ValueType::NATIVE_FUNCTION) {
                // native constructors (the built-in errors) take (instance, class, args...) like in the VM
                std::vector<Value> full{instance, callee};
                full.insert(full.end(), args.begin(), args.end());
                int pos_count = 0;
                while (pos_count < (int)full.size() && full[pos_count].type != ValueType::PAIRED) pos_count++;
                int kw_count = (int)full.size() - pos_count;
                static_cast<NativeFunctionObject*>(initMethod.ref.get())->func(full, pos_count, kw_count);
            }
        }
        return instance;
    }
    throw NotCallableError("Object is not callable: " + (callee.type == ValueType::NONE ? std::string("None") : std::string(typeName(callee.type)) + "()"), 0, 0);
}

// --- Scope Restoration ---
struct EnvRestorer {
    std::shared_ptr<Env>& current_env;
    std::shared_ptr<Env> previous_env;
    EnvRestorer(std::shared_ptr<Env>& ce) : current_env(ce), previous_env(ce) {
        current_env = std::make_shared<Env>();
        current_env->parent = previous_env;
    }
    ~EnvRestorer() { current_env = previous_env; }
};

// --- Globals & Method Dispatch ---
inline std::shared_ptr<Env> y_transpile_globals = std::make_shared<Env>();
inline Interpreter *y_transpile_interp = nullptr; // for imports written inside functions

inline Value __y_method_call(const std::string& method, Value obj, std::vector<Value> args) {
    if (obj.type == ValueType::REFERENCE && obj.get_ptr_safe()) obj = *obj.get_ptr_safe();
    if (obj.type == ValueType::CLASS) { // a built-in module (Math.Sqrt(...)): its functions are static fields
        auto *cls = static_cast<ClassObject *>(obj.ref.get());
        auto it = cls->staticFields.find(method);
        if (it != cls->staticFields.end() && it->second.type == ValueType::NATIVE_FUNCTION)
            return static_cast<NativeFunctionObject *>(it->second.ref.get())->func(args, 0, 0);
    }
    std::vector<ValueExpr*> dummyArgs;
    for (auto& arg : args) dummyArgs.push_back(new ValueExpr(arg));
    ValueExpr* dummyObject = new ValueExpr(obj);
    std::vector<Expr*> exprArgs(dummyArgs.begin(), dummyArgs.end());
    MethodCallExpr mockAST(dummyObject, method, exprArgs);
    Value result = transpiled_vm.methodResolver(&mockAST);
    delete dummyObject;
    for (auto* a : dummyArgs) delete a;
    return result;
}
