#pragma once

#include "ylang/objects.hpp"
#include "ylang/vm.hpp"
#include "ylang/diagnostics.hpp"
#include "ylang/ast.hpp"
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

// --- Objects in operators ---
// An object takes part in an operator through its dunder (__plus__, __less__, ...): the VM runs those, so every
// operator helper of this file reaches the VM instruction through __y_binop (see "Classes and objects" at the end).
// Plain values still go to EvaluateConstBinary (the macro below routes every later use through __y_binop).
inline Value __y_obj_binop(TokenType op, const Value &a, const Value &b);
inline Value __y_unop(OpCode op, const Value &a);
inline Value __y_binop(TokenType op, const Value &a, const Value &b) {
    auto isObj = [](const Value &v) {
        return v.type == ValueType::INSTANCE ||
               (v.type == ValueType::REFERENCE && v.get_ptr_safe() && v.get_ptr_safe()->type == ValueType::INSTANCE);
    };
    if (op == TokenType::IS || op == TokenType::IS_NOT) { // identity: same object, or `x is Class` (instance of it or a subclass); as OP_IS
        const Value &va = (a.type == ValueType::REFERENCE && a.get_ptr_safe()) ? *a.get_ptr_safe() : a;
        const Value &vb = (b.type == ValueType::REFERENCE && b.get_ptr_safe()) ? *b.get_ptr_safe() : b;
        bool same = false;
        if (va.type == ValueType::INSTANCE && vb.type == ValueType::CLASS) {
            auto *want = static_cast<ClassObject *>(vb.ref.get());
            for (auto *c : static_cast<InstanceObject *>(va.ref.get())->klass->mro) same = same || c == want;
        } else if (va.type == vb.type) {
            same = (va.ref != nullptr || vb.ref != nullptr) ? va.ref.get() == vb.ref.get() : va.strictEquals(vb);
        }
        return Value::Bool(op == TokenType::IS ? same : !same);
    }
    if (isObj(a) || isObj(b)) return __y_obj_binop(op, a, b);
    return EvaluateConstBinary(op, a, b);
}
#define EvaluateConstBinary(op, a, b) __y_binop(op, a, b)
// `let b = a` / `$a`: an object may define __copy__ / __clone__, which the VM's copy instructions run
inline Value __y_shallow_copy(const Value &v);
inline Value __y_deep_copy(const Value &v);
#define shallowCopy(v) __y_shallow_copy(v)
#define deepCopy(v) __y_deep_copy(v)
struct __YOp;
inline Value __y_call_vm(const Value &callee, const std::vector<Value> &args, __YOp *site = nullptr);
inline bool __y_obj_truthy(const Value &v);

inline Value __y_as_const(Value v) { v.isConst = true; return v; }
inline Value __y_make_set(std::initializer_list<Value> items) { // setAdd: every element is a const deep copy
    std::unordered_set<Value, ValueHash, ValueEqual> elems;
    for (const Value &v : items) setAdd(elems, v);
    return Value::Set(elems);
}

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
[[noreturn]] inline void __y_int_overflow() { throw ConstError("Cannot change type of locked variable", 0, 0); }
inline long long __y_ck_add(long long a, long long b) { long long r; if (__builtin_add_overflow(a, b, &r)) __y_int_overflow(); return r; }
inline long long __y_ck_sub(long long a, long long b) { long long r; if (__builtin_sub_overflow(a, b, &r)) __y_int_overflow(); return r; }
inline long long __y_ck_mul(long long a, long long b) { long long r; if (__builtin_mul_overflow(a, b, &r)) __y_int_overflow(); return r; }
inline long long __y_imod(long long a, long long b) { if (b == 0) throw DivisionByZeroError("Modulo by zero", 0, 0); return a % b; }
inline long long __y_ifloordiv(long long a, long long b) { if (b == 0) throw DivisionByZeroError("Division by zero", 0, 0); return a / b; }
inline double __y_fdiv(double a, double b) { if (b == 0.0) throw DivisionByZeroError("Division by zero", 0, 0); return a / b; }
inline long long __y_ffloordiv(double a, double b) { if (b == 0.0) throw DivisionByZeroError("Division by zero", 0, 0); return (long long)std::floor(a / b); }
inline double __y_fmod(double a, double b) { if (b == 0.0) throw DivisionByZeroError("Modulo by zero", 0, 0); return std::fmod(a, b); }
inline long long __y_shr(long long a, long long b) { if (b < 0) throw ValueError("Negative shift count", 0, 0); return b >= 63 ? (a < 0 ? -1 : 0) : a >> b; }

// --- Errors: same types and report as the VM ---
// the error being handled, as a LangError (vm_ops throws plain runtime_errors; the VM converts them per opcode)
inline LangError __y_current_error() {
    try {
        throw;
    } catch (const LangError &e) {
        return e;
    } catch (const std::exception &e) {
        std::string m = e.what();
        if (m.find("zero") != std::string::npos) return DivisionByZeroError(m, 0, 0);
        return ValueError(m, 0, 0);
    }
}
// A Warning that no try catches is shown on stderr and the program goes on after the throw (as in the VM's run loop).
// While a transpiled try runs a stand-in frame holds its catch types (__YTryReg), which is what warningCaught reads.
inline std::string __y_script_name = "program.ymm"; // set by the generated main, quoted in error locations
inline void __y_throw_or_warn(LangError &e) {
    if (isWarningError(e) && !warningCaught(e)) {
        std::cout.flush();
        renderDiagnostic(std::cerr, toDiagnostic(e, true), "", __y_script_name);
        return;
    }
    throw e;
}
inline void __y_throw_value(const Value &v, int line, int col) {
    try { throwErrorValue(v, line, col); } catch (LangError &e) { __y_throw_or_warn(e); }
}
inline void __y_throw_typed(const char *type, const Value &v, int line, int col) {
    try { throw makeError(type, v.type == ValueType::STRING ? v.asString() : valueToString(v), line, col); } catch (LangError &e) { __y_throw_or_warn(e); }
}
// `e.message` on a caught error instance (the only objects a transpiled program has)
inline Value __y_get_field(const Value &obj, const char *name, int line, int col) {
    if (obj.type == ValueType::INSTANCE) {
        auto *inst = static_cast<InstanceObject *>(obj.ref.get());
        auto it = inst->fields.find(name);
        if (it != inst->fields.end()) return it->second;
    }
    throw AttributeError(std::string("no field '") + name + "' on " + valueToString(obj), line, col);
}
// same layout as the VM (error[Kind], --> file:line:col, = note:), without a source excerpt
inline int __y_report_uncaught() {
    LangError e = __y_current_error();
    try { runExitDestructors(); } catch (...) {} // an error escaping the program still destroys the survivors (as the VM does)
    std::cout.flush();
    renderDiagnostic(std::cerr, toDiagnostic(e, true), "", __y_script_name);
    std::cerr << "Program crashed: error code " << e.code << ", process exit status 1\n";
    return 1;
}

// deep recursion: throw the VM's RecursionError before the native stack runs out
inline char *__y_stack_base = nullptr;
inline long __y_stack_room = 0;
inline long __y_big_stack = 0; // size of the stack the program runs on, when __y_run_big_stack made one
inline void __y_stack_init(char *base) {
    __y_stack_base = base;
    long size = 1L << 20; // Windows default
#if !defined(_WIN32)
    struct rlimit rl;
    size = (getrlimit(RLIMIT_STACK, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY) ? (long)rl.rlim_cur : 8L << 20;
#endif
    if (__y_big_stack) size = __y_big_stack;
    __y_stack_room = size - (256L << 10);
}
inline void __y_stack_check() {
    if (__y_stack_base - (char *)__builtin_frame_address(0) > __y_stack_room)
        throw RecursionError("Stack Overflow Maximum call stack size exceeded.", 0, 0);
}

// The VM allows 20,000 nested calls; a native frame is bigger than a VM frame, so the program runs on a thread with a
// large stack (address space only: pages are touched when used) instead of the default 8 MB.
#if !defined(_WIN32)
#include <pthread.h>
struct __YMainArgs { int (*fn)(int, char **); int argc; char **argv; int rc; };
inline int __y_run_big_stack(int (*fn)(int, char **), int argc, char **argv) {
    __YMainArgs a{fn, argc, argv, 0};
    pthread_attr_t at;
    pthread_attr_init(&at);
    __y_big_stack = 256L << 20;
    pthread_t t;
    if (pthread_attr_setstacksize(&at, (size_t)__y_big_stack) != 0 ||
        pthread_create(&t, &at, [](void *p) -> void * { auto *m = (__YMainArgs *)p; m->rc = m->fn(m->argc, m->argv); return nullptr; }, &a) != 0) {
        __y_big_stack = 0;
        return fn(argc, argv);
    }
    pthread_join(t, nullptr);
    return a.rc;
}
#else
inline int __y_run_big_stack(int (*fn)(int, char **), int argc, char **argv) { return fn(argc, argv); }
#endif

// --- Untyped locals kept as a C++ Value instead of in current_env (mirror Env::get / Env::assign) ---
inline Value &__y_rd(Value &v) {
    if (v.type == ValueType::REFERENCE)
        if (Value *t = v.get_ptr_safe()) return *t;
    return v;
}
inline void __y_assign_local(Value &var, Value v) {
    if (var.type == ValueType::REFERENCE)
        if (Value *t = var.get_ptr_safe()) {
            if (t->isConst) throw RuntimeError("Cannot assign to const variable via reference", 0, 0);
            bool c = t->isConst, l = t->isLocked;
            *t = std::move(v);
            t->isConst = c;
            t->isLocked = l;
            return;
        }
    var = std::move(v);
}

inline long long __y_to_int(long long v) { return v; }
inline long long __y_to_int(double v) { return (long long)v; }
inline long long __y_to_int(bool v) { return v ? 1LL : 0LL; }
inline long long __y_to_int(const Value& v) { return v.asInt(); }

inline double __y_to_float(double v) { return v; }
inline double __y_to_float(long long v) { return (double)v; }
inline double __y_to_float(const Value& v) { return v.asFloat(); }

inline bool __y_to_bool(bool v) { return v; }
inline bool __y_to_bool(long long v) { return v != 0; }
inline bool __y_to_bool(const Value& v) { return v.isTruthy(); }

inline std::string __y_to_str(const std::string& v) { return v; }
inline std::string __y_to_str(const char* v) { return std::string(v); }
inline std::string __y_to_str(const Value& v) { return v.asString(); }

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
    if (var.isLocked) { // the VM's error for a type change of a `:=` variable
        const Value *cur = var.alias ? var.alias : (var.value.type == ValueType::REFERENCE && var.value.get_ptr_safe()) ? var.value.get_ptr_safe() : &var.value;
        if (cur->type != v.type) throw ConstError("Cannot change type of locked variable", 0, 0);
    }
    env->assign(name, std::move(v));
}
inline bool __y_ref_hook(const Value &v, Value &out); // an object's __ref__ (see "Classes and objects")
inline Value __y_make_ref(const std::shared_ptr<Env>& env, const std::string& name) {
    auto& var = __y_lookup(env, name);
    {
        Value hooked;
        if (__y_ref_hook(var.alias ? *var.alias : var.value, hooked)) return hooked;
    }
    if (var.alias) return Value::Reference(var.alias, nullptr);
    if (var.value.type == ValueType::REFERENCE && var.value.get_ptr_safe()) return var.value;
    return Value::FromExisting(std::make_shared<VarRefObject>(env, name), ValueType::REFERENCE);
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
inline bool __y_is_truthy(const Value& v) { return v.type == ValueType::INSTANCE ? __y_obj_truthy(v) : v.isTruthy(); }

// --- Comparisons ---
inline bool __y_lt(long long a, long long b) { return a < b; }
inline bool __y_lt(double a, double b) { return a < b; }
inline bool __y_lt(const Value& a, const Value& b) {
    if (a.type == ValueType::INT && b.type == ValueType::INT) return a.iVal < b.iVal;
    if (a.type == ValueType::FLOAT && b.type == ValueType::FLOAT) return a.fVal < b.fVal;
    if (a.isNumber() && b.isNumber()) return a.asFloat() < b.asFloat();
    return EvaluateConstBinary(TokenType::LT, a, b).isTruthy();
}
inline bool __y_lt(const Value& a, long long b) {
    if (a.type == ValueType::INT) return a.iVal < b;
    if (a.isNumber()) return a.asFloat() < (double)b;
    return EvaluateConstBinary(TokenType::LT, a, Value::Int(b)).isTruthy();
}
inline bool __y_lt(long long a, const Value& b) {
    if (b.type == ValueType::INT) return a < b.iVal;
    if (b.isNumber()) return (double)a < b.asFloat();
    return EvaluateConstBinary(TokenType::LT, Value::Int(a), b).isTruthy();
}

inline bool __y_lte(long long a, long long b) { return a <= b; }
inline bool __y_lte(double a, double b) { return a <= b; }
inline bool __y_lte(const Value& a, const Value& b) {
    if (a.type == ValueType::INT && b.type == ValueType::INT) return a.iVal <= b.iVal;
    if (a.type == ValueType::FLOAT && b.type == ValueType::FLOAT) return a.fVal <= b.fVal;
    if (a.isNumber() && b.isNumber()) return a.asFloat() <= b.asFloat();
    return EvaluateConstBinary(TokenType::LTE, a, b).isTruthy();
}
inline bool __y_lte(const Value& a, long long b) {
    if (a.type == ValueType::INT) return a.iVal <= b;
    if (a.isNumber()) return a.asFloat() <= (double)b;
    return EvaluateConstBinary(TokenType::LTE, a, Value::Int(b)).isTruthy();
}
inline bool __y_lte(long long a, const Value& b) {
    if (b.type == ValueType::INT) return a <= b.iVal;
    if (b.isNumber()) return (double)a <= b.asFloat();
    return EvaluateConstBinary(TokenType::LTE, Value::Int(a), b).isTruthy();
}

inline bool __y_gt(long long a, long long b) { return a > b; }
inline bool __y_gt(double a, double b) { return a > b; }
inline bool __y_gt(const Value& a, const Value& b) {
    if (a.type == ValueType::INT && b.type == ValueType::INT) return a.iVal > b.iVal;
    if (a.type == ValueType::FLOAT && b.type == ValueType::FLOAT) return a.fVal > b.fVal;
    if (a.isNumber() && b.isNumber()) return a.asFloat() > b.asFloat();
    return EvaluateConstBinary(TokenType::GT, a, b).isTruthy();
}
inline bool __y_gt(const Value& a, long long b) {
    if (a.type == ValueType::INT) return a.iVal > b;
    if (a.isNumber()) return a.asFloat() > (double)b;
    return EvaluateConstBinary(TokenType::GT, a, Value::Int(b)).isTruthy();
}
inline bool __y_gt(long long a, const Value& b) {
    if (b.type == ValueType::INT) return a > b.iVal;
    if (b.isNumber()) return (double)a > b.asFloat();
    return EvaluateConstBinary(TokenType::GT, Value::Int(a), b).isTruthy();
}

inline bool __y_gte(long long a, long long b) { return a >= b; }
inline bool __y_gte(double a, double b) { return a >= b; }
inline bool __y_gte(const Value& a, const Value& b) {
    if (a.type == ValueType::INT && b.type == ValueType::INT) return a.iVal >= b.iVal;
    if (a.type == ValueType::FLOAT && b.type == ValueType::FLOAT) return a.fVal >= b.fVal;
    if (a.isNumber() && b.isNumber()) return a.asFloat() >= b.asFloat();
    return EvaluateConstBinary(TokenType::GTE, a, b).isTruthy();
}
inline bool __y_gte(const Value& a, long long b) {
    if (a.type == ValueType::INT) return a.iVal >= b;
    if (a.isNumber()) return a.asFloat() >= (double)b;
    return EvaluateConstBinary(TokenType::GTE, a, Value::Int(b)).isTruthy();
}
inline bool __y_gte(long long a, const Value& b) {
    if (b.type == ValueType::INT) return a >= b.iVal;
    if (b.isNumber()) return (double)a >= b.asFloat();
    return EvaluateConstBinary(TokenType::GTE, Value::Int(a), b).isTruthy();
}

// `==` is truthiness equality (Value::looseEquals, as OP_EQ); `===` compares values
template <typename A, typename B> inline bool __y_eq(const A& a, const B& b) { return __y_is_truthy(a) == __y_is_truthy(b); }
template <typename A, typename B> inline bool __y_neq(const A& a, const B& b) { return !__y_eq(a, b); }

// --- Strict Equality Helpers ---
inline bool __y_strict_eq(const Value& a, const Value& b) {
    if (a.type == ValueType::INSTANCE || b.type == ValueType::INSTANCE) return __y_binop(TokenType::STRICT_EQ, a, b).isTruthy(); // __identical__
    return a.strictEquals(b);
}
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
    if (rhs.type == ValueType::INSTANCE) return __y_binop(TokenType::IS_IN, lhs, rhs).isTruthy(); // __has__, else __traverse__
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
    if (rhs.type == ValueType::INSTANCE) return __y_binop(TokenType::IS_NOT_IN, lhs, rhs).isTruthy(); // __lacks__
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
    return EvaluateConstBinary(TokenType::PLUS, a, b);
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
    return EvaluateConstBinary(TokenType::MINUS, a, b);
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
    return EvaluateConstBinary(TokenType::STAR, a, b);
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
    return EvaluateConstBinary(TokenType::SLASH, a, b);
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
inline Value __y_obj_index(const Value& base, const Value& index); // objects: __at__ (see "Classes and objects")
inline void __y_obj_set_index(const Value& base, const Value& index, const Value& val); // objects: __put__
inline Value __y_get_index(const Value& base, const Value& index) {
    if (base.type == ValueType::INSTANCE) return __y_obj_index(base, index);
    return indexValue(base, index, 0, 0);
}
inline Value __y_get_index(const Value& base, long long idx) {
    if (base.type == ValueType::INSTANCE) return __y_obj_index(base, Value::Int(idx));
    if (base.type == ValueType::LIST) {
        const auto &el = static_cast<ListObject *>(base.ref.get())->elements;
        if (idx >= 0 && idx < (long long)el.size()) return el[idx];
    }
    return indexValue(base, Value::Int(idx), 0, 0);
}
inline Value __y_slice(const Value& start, const Value& end, const Value& step) {
    Value v;
    v.type = ValueType::SLICE;
    v.ref = std::make_shared<SliceObject>(start, end, step);
    return v;
}
inline Value __y_range(const Value& start, const Value& end, const Value& step, bool si, bool ei) {
    bool isFloat = start.type == ValueType::FLOAT || end.type == ValueType::FLOAT || step.type == ValueType::FLOAT;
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

inline void __y_set_index(Value& base, long long idx, const Value& val) {
    if (base.type == ValueType::INSTANCE) return __y_obj_set_index(base, Value::Int(idx), val);
    if (auto* vec = __y_get_vector_ptr(base)) {
        if (idx < 0) idx += (long long)vec->size();
        if (idx >= 0 && idx < (long long)vec->size()) (*vec)[idx] = val;
        return;
    }
    if (auto* dict = __y_get_dict_ptr(base)) {
        (*dict)[Value::Int(idx)] = val;
        return;
    }
}

inline void __y_set_index(Value& base, const Value& index, const Value& val) {
    if (base.type == ValueType::INSTANCE) return __y_obj_set_index(base, index, val);
    if (index.type == ValueType::INT) {
        __y_set_index(base, index.iVal, val);
        return;
    }
    if (auto* dict = __y_get_dict_ptr(base)) {
        (*dict)[index] = val;
        return;
    }
    if (auto* vec = __y_get_vector_ptr(base)) {
        long long idx = index.asInt();
        if (idx < 0) idx += (long long)vec->size();
        if (idx >= 0 && idx < (long long)vec->size()) (*vec)[idx] = val;
        return;
    }
}

// --- Dynamic Function Invocation ---
inline Value __y_call(Value callee, const std::vector<Value>& args) {
    if (callee.type == ValueType::REFERENCE && callee.get_ptr_safe()) callee = *callee.get_ptr_safe();
    if (callee.type == ValueType::NATIVE_FUNCTION) {
        auto* nf = static_cast<NativeFunctionObject*>(callee.ref.get());
        int pos_count = 0;
        while (pos_count < (int)args.size() && args[pos_count].type != ValueType::PAIRED) pos_count++;
        int kw_count = (int)args.size() - pos_count;
        return nf->func(args, pos_count, kw_count);
    }
    if (callee.type == ValueType::CLASS || callee.type == ValueType::FUNCTION || callee.type == ValueType::OVERLOAD || callee.type == ValueType::INSTANCE)
        return __y_call_vm(callee, args);
    return Value::None();
}

// --- Scope Restoration ---
// the Envs of the calls and blocks that are running: `delete` scrubs the other references to a deleted object from them
inline std::vector<Env*> __y_live_envs;
// A call or block ends: its locals die in the order they were made (the VM pops its stack slots that way; an Env
// would free them in hash order), so the destructors run in that order. Heap objects are listed newest first.
inline bool __y_has_destructors = false; // some class has a __destruct__
inline void __y_release_env(Env *e) {
    if (!__y_has_destructors || e->vars.size() < 2) return;
    std::unordered_map<HeapObject *, Var *> want;
    bool anyDtor = false;
    for (auto &kv : e->vars) {
        Var &v = kv.second;
        if (v.alias || !v.value.ref || v.value.type == ValueType::REFERENCE) continue;
        want[v.value.ref.get()] = &v;
        if (v.value.type == ValueType::INSTANCE && static_cast<InstanceObject *>(v.value.ref.get())->needsDestruct) anyDtor = true;
    }
    if (!anyDtor || want.size() < 2) return;
    std::vector<Var *> newestFirst;
    for (HeapObject *h = gc_head; h && newestFirst.size() < want.size(); h = h->gc_next) {
        auto it = want.find(h);
        if (it != want.end()) newestFirst.push_back(it->second);
    }
    for (auto it = newestFirst.rbegin(); it != newestFirst.rend(); ++it) (*it)->value = Value::None();
}
struct __YEnvReg {
    Env *env;
    explicit __YEnvReg(const std::shared_ptr<Env>& e) : env(e.get()) { __y_live_envs.push_back(env); }
    ~__YEnvReg() { __y_release_env(env); __y_live_envs.pop_back(); }
};
struct EnvRestorer {
    std::shared_ptr<Env>& current_env;
    std::shared_ptr<Env> previous_env;
    EnvRestorer(std::shared_ptr<Env>& ce) : current_env(ce), previous_env(ce) {
        current_env = std::make_shared<Env>();
        current_env->parent = previous_env;
        __y_live_envs.push_back(current_env.get());
    }
    ~EnvRestorer() { __y_release_env(current_env.get()); __y_live_envs.pop_back(); current_env = previous_env; }
};

// --- Globals & Method Dispatch ---
inline std::shared_ptr<Env> y_transpile_globals = std::make_shared<Env>();
inline Interpreter *y_transpile_interp = nullptr; // for imports written inside functions
inline VM transpiled_vm;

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

// ===================== Classes and objects =====================
// A transpiled class is the VM's own ClassObject (instances, MRO, access tables, static fields, magic methods all live
// in libylang_core). Its methods are C++ functions wrapped as FunctionObjects whose chunk only calls the C++ body, so
// the VM's call machinery binds arguments (defaults, keywords, *args, types, copy modes), checks the return type and
// runs constructors exactly as for bytecode methods. Every operation on an object (property read/write, method call,
// super(), constructing, operators) runs the VM's own instruction through a __YOp on a VM taken from a small pool
// (a VM cannot be re-entered while it has frames; each nested call takes the next one). An op is bound to the class
// whose method contains it: private/protected checks look at that class, as they do for bytecode.

// one VM from the pool; given back (and wiped) when the lease ends, also by an exception
struct __YLease {
    static inline std::vector<std::unique_ptr<VM>> pool;
    static inline size_t depth = 0;
    VM *vm;
    __YLease() {
        if (depth == pool.size()) {
            auto v = std::make_unique<VM>();
            v->globals = transpiled_vm.globals;
            v->methodResolver = transpiled_vm.methodResolver;
            v->importResolver = transpiled_vm.importResolver;
            pool.push_back(std::move(v));
        }
        vm = pool[depth++].get();
    }
    ~__YLease() {
        vm->frames.clear();
        vm->stack.clear();
        vm->stackLife->kill(0);
        vm->globalsStack.clear();
        vm->globals = transpiled_vm.globals;
        depth--;
    }
};

inline Value __y_class_value(ClassObject *c) {
    Value v;
    v.type = ValueType::CLASS;
    v.ref = std::shared_ptr<HeapObject>(std::shared_ptr<HeapObject>(), c); // does not own the class and allocates nothing
    return v;
}
inline const Value &__y_any_class() { // what `obj` is for an op that does not use it (never an instance: see callValue)
    static Value v = Value::Class("");
    return v;
}

struct __YOp {
    OpCode op;
    int nargs;                  // operands taken from the stack (the callee last for OP_CALL)
    std::string name;           // name constant that follows the opcode (property / method), if named
    bool named;
    std::vector<uint8_t> imm;   // operand bytes after the name
    std::vector<uint8_t> pre, tail; // opcodes between the operands and the instruction / after it
    std::string spec;           // OP_CHECK_TYPE before the instruction (a declared collection / union type)
    int line, col;
    ClassObject **owner;        // class of the method the site is in; null outside a class
    bool built = false;
    Value fn;
    Chunk caller;
    __YOp(OpCode o, int n, const char *nm = nullptr, std::vector<uint8_t> im = {}, int l = 0, int c = 0, ClassObject **ow = nullptr, const char *sp = "")
        : op(o), nargs(n), name(nm ? nm : ""), named(nm != nullptr), imm(std::move(im)), spec(sp), line(l), col(c), owner(ow) {}
    // calls take their arguments as ONE list (keyword packs inside it are not seen by the binder of this op's own function);
    // OP_SPREAD_EXPAND pushes them and patches the count of the call that follows, as for `f(*xs)`
    bool spread() const { return op == OpCode::OP_INVOKE || op == OpCode::OP_CALL; }
    void build() {
        auto *ch = new Chunk();
        if (spread()) nargs = 2; // [receiver, list] for OP_INVOKE, [list, callee] for OP_CALL
        for (int i = 0; i < nargs; i++) { // (OP_DELETE takes a reference: OP_GET_LOCAL would hand it the value it points at)
            ch->write(op == OpCode::OP_DELETE ? OpCode::OP_REF_LOCAL : OpCode::OP_GET_LOCAL, line, col);
            ch->write((uint8_t)(2 + i), line, col);
        }
        if (spread()) {
            ch->write(OpCode::OP_SPREAD_EXPAND, line, col);
            ch->write((uint8_t)(op == OpCode::OP_CALL ? 0 : 1), line, col);
        }
        for (uint8_t b : pre) ch->write(b, line, col);
        if (!spec.empty()) {
            ch->typeSpecs.push_back(parseTypeSpecText(spec));
            int nameIdx = ch->addConstant(Value::String(name));
            ch->write(OpCode::OP_CHECK_TYPE, line, col);
            ch->write((uint8_t)0, line, col);
            ch->write((uint8_t)nameIdx, line, col);
        }
        ch->write(op, line, col);
        if (named) ch->write((uint8_t)ch->addConstant(Value::String(name)), line, col);
        if (spread()) ch->write((uint8_t)0, line, col); // the argument count, patched
        else for (uint8_t b : imm) ch->write(b, line, col);
        for (uint8_t b : tail) ch->write(b, line, col);
        ch->write(OpCode::OP_RETURN, line, col);
        std::vector<ParamSpec> ps;
        for (int i = 0; i < nargs + 2; i++) ps.push_back({i == 0 ? "self" : i == 1 ? "obj" : "x", CopyMode::SHALLOW, ValueType::NOTYPE, nullptr, nullptr, false, false, false});
        auto *f = new FunctionObject(ps, ValueType::NOTYPE, {}, false, {}, nullptr, false, ch, false);
        f->name = "<" + (named ? name : OpCodeToString(op)) + ">";
        f->owner = owner ? *owner : nullptr;
        // a NoType result (a field that holds none) must stay NoType: OP_RETURN would make it None
        auto *keep = new Chunk();
        keep->write(OpCode::OP_NOTYPE, line, col);
        keep->write(OpCode::OP_RETURN, line, col);
        f->defaultRetChunks.push_back(keep);
        fn.type = ValueType::FUNCTION;
        fn.ref = std::shared_ptr<HeapObject>(f);
        caller.write(OpCode::OP_CONSTANT, line, col);
        caller.write((uint8_t)caller.addConstant(fn), line, col);
        caller.write(OpCode::OP_CALL, line, col);
        caller.write((uint8_t)(nargs + 2), line, col);
        caller.write(OpCode::OP_RETURN, line, col);
        built = true;
    }
    Value run(const Value &self, const Value &objCls, const Value *args, size_t n) {
        if (!built) build();
        __YLease lease;
        VM &vm = *lease.vm;
        vm.stack.push_back(self);
        vm.stack.push_back(objCls);
        for (size_t i = 0; i < n; i++) vm.stack.push_back(args[i]);
        vm.run(caller);
        return vm.stack.back();
    }
    Value operator()(const Value *args, size_t n) { return run(Value::None(), __y_any_class(), args, n); }
    Value operator()(const std::vector<Value> &args) { return run(Value::None(), __y_any_class(), args.data(), args.size()); }
    Value operator()(const Value &a) { return run(Value::None(), __y_any_class(), &a, 1); }
    Value operator()(const Value &a, const Value &b) { Value v[2] = {a, b}; return run(Value::None(), __y_any_class(), v, 2); }
};

// operators with an object operand: the VM's instruction, so dunders, fallbacks and errors are the VM's
inline OpCode __y_opcode_of(TokenType t) {
    switch (t) {
    case TokenType::PLUS: return OpCode::OP_ADD;
    case TokenType::MINUS: return OpCode::OP_SUB;
    case TokenType::STAR: return OpCode::OP_MUL;
    case TokenType::SLASH: return OpCode::OP_DIV;
    case TokenType::FLOOR_DIV: return OpCode::OP_FLOOR_DIV;
    case TokenType::MOD: return OpCode::OP_MOD;
    case TokenType::POW: return OpCode::OP_POW;
    case TokenType::BITWISE_AND: return OpCode::OP_BITWISE_AND;
    case TokenType::BITWISE_OR: return OpCode::OP_BITWISE_OR;
    case TokenType::BITWISE_XOR: return OpCode::OP_BITWISE_XOR;
    case TokenType::BITWISE_SHL: return OpCode::OP_BITWISE_SHL;
    case TokenType::BITWISE_SHR: return OpCode::OP_BITWISE_SHR;
    case TokenType::GT: return OpCode::OP_GT;
    case TokenType::GTE: return OpCode::OP_GTE;
    case TokenType::LT: return OpCode::OP_LT;
    case TokenType::LTE: return OpCode::OP_LTE;
    case TokenType::EQ: return OpCode::OP_EQ;
    case TokenType::NEQ: return OpCode::OP_NEQ;
    case TokenType::STRICT_EQ: return OpCode::OP_STRICT_EQ;
    case TokenType::STRICT_NEQ: return OpCode::OP_STRICT_NEQ;
    case TokenType::IS: return OpCode::OP_IS;
    case TokenType::IS_NOT: return OpCode::OP_IS_NOT;
    case TokenType::IS_IN: return OpCode::OP_IS_IN;
    case TokenType::IS_NOT_IN: return OpCode::OP_IS_NOT_IN;
    case TokenType::XOR: return OpCode::OP_XOR;
    case TokenType::NXOR: return OpCode::OP_NXOR;
    default: throw InternalError("operator not supported on objects in transpiled code", 0, 0);
    }
}
inline Value __y_obj_binop(TokenType op, const Value &a, const Value &b) {
    if (op == TokenType::BITWISE_NOT) return __y_unop(OpCode::OP_BITWISE_NOT, b); // `!!x` is emitted as 0 !! x
    static std::unordered_map<int, __YOp *> ops; // one op per operator, shared by every site
    auto &slot = ops[(int)op];
    if (!slot) slot = new __YOp(__y_opcode_of(op), 2);
    return (*slot)(a, b);
}
inline Value __y_unop(OpCode op, const Value &a) {
    static std::unordered_map<int, __YOp *> ops;
    auto &slot = ops[(int)op];
    if (!slot) slot = new __YOp(op, 1);
    return (*slot)(a);
}
inline bool __y_obj_truthy(const Value &v) { return !__y_unop(OpCode::OP_NOT, v).isTruthy(); }
// == and != are truthiness comparisons for plain values; an object answers with __equals__ / __differs__
inline bool __y_eq(const Value &a, const Value &b) {
    if (a.type == ValueType::INSTANCE || b.type == ValueType::INSTANCE) return __y_binop(TokenType::EQ, a, b).isTruthy();
    return __y_is_truthy(a) == __y_is_truthy(b);
}
inline bool __y_neq(const Value &a, const Value &b) {
    if (a.type == ValueType::INSTANCE || b.type == ValueType::INSTANCE) return __y_binop(TokenType::NEQ, a, b).isTruthy();
    return __y_is_truthy(a) != __y_is_truthy(b);
}
template <typename B> inline bool __y_eq(const Value &a, const B &b) { return __y_eq(a, __y_val(b)); }
template <typename A> inline bool __y_eq(const A &a, const Value &b) { return __y_eq(__y_val(a), b); }
template <typename B> inline bool __y_neq(const Value &a, const B &b) { return __y_neq(a, __y_val(b)); }
template <typename A> inline bool __y_neq(const A &a, const Value &b) { return __y_neq(__y_val(a), b); }

// --- fast paths ---
// The common cases of property reads and writes and of method calls are answered here, with the same checks the VM
// makes (access, const, type locks); anything unusual (and every error) goes to the VM instruction, which then
// raises exactly its error. A method call that stays in C++ also does not nest a VM run() (which is limited to 500).
// the FunctionObject of a transpiled method: the C++ body behind it
struct __YNative : FunctionObject {
    NativeFunc body;
    using FunctionObject::FunctionObject;
};
inline int __y_call_depth = 0; // nested method calls that stayed in C++
struct __YDepth {
    __YDepth() {
        if (++__y_call_depth >= 20000) {
            __y_call_depth--;
            throw RecursionError("Maximum recursion depth exceeded (20000 nested calls). Check the base case of the recursive function.", 0, 0);
        }
    }
    ~__YDepth() { __y_call_depth--; }
};
inline bool __y_member_ok(AccessLevel access, ClassObject *decl, ClassObject *caller) { // as `memberAllowed` in the VM
    if (access == AccessLevel::PUBLIC) return true;
    if (!caller) return false;
    if (access == AccessLevel::PRIVATE) return caller == decl;
    return std::find(caller->mro.begin(), caller->mro.end(), decl) != caller->mro.end();
}
// may `caller` use field `name` of `cls` (as `checkFieldAccess`)? false also where the VM would raise AccessError
inline bool __y_field_ok(ClassObject *cls, const std::string &name, ClassObject *caller) {
    for (auto *decl : cls->mro) {
        auto it = decl->fieldAccess.find(name);
        if (it == decl->fieldAccess.end()) continue;
        if (__y_member_ok(it->second, decl, caller)) return true;
        return false;
    }
    return true;
}
inline Value __y_get_prop(__YOp &op, const Value &obj) {
    if (obj.type == ValueType::INSTANCE && op.op == OpCode::OP_GET_PROPERTY && !(op.name[0] == '_' && op.name[1] == '_')) {
        auto *inst = static_cast<InstanceObject *>(obj.ref.get());
        auto it = inst->fields.find(op.name);
        if (it != inst->fields.end() && __y_field_ok(inst->klass, op.name, op.owner ? *op.owner : nullptr)) {
            Value r = it->second;
            if (obj.isConst) r.isConst = true; // a property of a const object is const
            return r;
        }
    }
    return op(obj);
}
inline Value __y_op2(__YOp &op, const Value &a, const Value &b) { return op(a, b); }
inline Value __y_set_prop(__YOp &op, const Value &obj, const Value &val) {
    if (obj.type == ValueType::INSTANCE && !obj.isConst && op.op == OpCode::OP_SET_PROPERTY && op.imm.size() == 1 && !(op.imm[0] & 28) && op.spec.empty() &&
        val.type != ValueType::REFERENCE && !(op.name[0] == '_' && op.name[1] == '_')) { // a plain assignment `o.f = v`
        auto *inst = static_cast<InstanceObject *>(obj.ref.get());
        auto it = inst->fields.find(op.name);
        if (it != inst->fields.end() && !it->second.isLocked && !(inst->klass->isErrorClass && (op.name == "code" || op.name == "line" || op.name == "col")) &&
            __y_field_ok(inst->klass, op.name, op.owner ? *op.owner : nullptr)) {
            bool plain = true;
            for (auto *c : inst->klass->mro)
            {
                auto ff = c->fieldFlags.find(op.name);
                if ((ff != c->fieldFlags.end() && ff->second) || c->fieldSpecs.count(op.name)) { plain = false; break; } // const / typed / declared-type fields: the VM checks
            }
            if (plain) {
                it->second = val;
                return val;
            }
        }
    }
    return op(obj, val);
}
// obj.name(args): objects, classes and super() go to the VM's OP_INVOKE; everything else keeps the built-in method path
inline Value __y_invoke(__YOp &op, Value obj, std::vector<Value> args) {
    const Value &o = (obj.type == ValueType::REFERENCE && obj.get_ptr_safe()) ? *obj.get_ptr_safe() : obj;
    bool viaVm = o.type == ValueType::INSTANCE || o.type == ValueType::SUPER;
    if (o.type == ValueType::CLASS) { // a built-in module (Math.Sqrt(...)): its functions are static fields
        auto *cls = static_cast<ClassObject *>(o.ref.get());
        auto it = cls->staticFields.find(op.name);
        viaVm = !(it != cls->staticFields.end() && it->second.type == ValueType::NATIVE_FUNCTION);
    }
    if (!viaVm) return __y_method_call(op.name, obj, std::move(args));
    if (args.size() > 250) throw TooManyArgumentsError("Too many arguments", 0, 0);
    if (obj.type == ValueType::INSTANCE && op.op == OpCode::OP_INVOKE) { // an ordinary call of a method that takes exactly these arguments
        auto *inst = static_cast<InstanceObject *>(obj.ref.get());
        ClassObject *caller = op.owner ? *op.owner : nullptr;
        if (!inst->fields.count(op.name))
            for (auto *anc : inst->klass->mro) {
                auto mi = anc->methods.find(op.name);
                if (mi == anc->methods.end()) continue;
                if (!__y_member_ok(mi->second.access, anc, caller) || mi->second.func.type != ValueType::FUNCTION) break;
                auto *nm = dynamic_cast<__YNative *>(mi->second.func.ref.get());
                if (!nm || nm->isCached || nm->returnType != ValueType::NOTYPE || nm->returnSpec || nm->returnsConst || nm->params.size() != args.size() + 2) break;
                bool fits = true;
                for (size_t i = 0; i < args.size() && fits; i++) {
                    const ParamSpec &p = nm->params[i + 2];
                    const Value &a = args[i];
                    fits = !(p.isVariadic || p.isKwargs || p.spec || p.mode != CopyMode::SHALLOW || (p.type != ValueType::NOTYPE && a.type != p.type) || a.type == ValueType::PAIRED || a.type == ValueType::OMIT_MARKER);
                }
                if (!fits) break;
                for (size_t i = 0; i < args.size(); i++) { // the binder's work for a parameter that fits as it is
                    Value &a = args[i];
                    if (a.ref && (a.type == ValueType::LIST || a.type == ValueType::SET || a.type == ValueType::TUPLE || a.type == ValueType::DICT)) a = (shallowCopy)(a);
                    const ParamSpec &p = nm->params[i + 2];
                    if (p.isConst) a.isConst = true;
                    if (p.type != ValueType::NOTYPE) a.isLocked = true; // a typed parameter is locked to its type
                }
                args.insert(args.begin(), {obj, __y_class_value(inst->klass)}); // self, obj, then the arguments
                __YDepth depth;
                Value r = nm->body(args, 0, 0);
                if (r.type == ValueType::NOTYPE) r = Value::None();
                return r;
            }
    }
    return op(obj, Value::List(std::move(args)));
}
inline Value __y_super(__YOp &op, const Value &self, const Value &obj) { return op.run(self, obj, nullptr, 0); }
// calling something that is not a plain native function: a class (constructor), a method read off a class, an object with __call__
inline Value __y_call_vm(const Value &callee, const std::vector<Value> &args, __YOp *site) {
    static __YOp anywhere(OpCode::OP_CALL, 2);
    if (args.size() > 250) throw TooManyArgumentsError("Too many arguments", 0, 0);
    return (site ? *site : anywhere)(Value::List(args), callee);
}

// a call inside a method: same as __y_call, but a class is constructed on behalf of the method's class
inline Value __y_call_in(__YOp &site, Value callee, const std::vector<Value> &args) {
    if (callee.type == ValueType::REFERENCE && callee.get_ptr_safe()) callee = *callee.get_ptr_safe();
    if (callee.type == ValueType::CLASS || callee.type == ValueType::FUNCTION || callee.type == ValueType::OVERLOAD || callee.type == ValueType::INSTANCE)
        return __y_call_vm(callee, args, &site);
    return __y_call(callee, args);
}
// `o.f op= v`: an object on the left runs its in-place dunder (__plus_eq__, ...); anything else is the plain operator
inline Value __y_iop(OpCode inplace, TokenType plain, const Value &a, const Value &b) {
    if (a.type == ValueType::INSTANCE) {
        static std::unordered_map<int, __YOp *> ops;
        auto &slot = ops[(int)inplace];
        if (!slot) slot = new __YOp(inplace, 2);
        return (*slot)(a, b);
    }
    return __y_binop(plain, a, b);
}
inline Value __y_neg(const Value &v) {
    if (v.type == ValueType::INSTANCE) return __y_unop(OpCode::OP_NEGATE, v);
    return __y_sub(Value::Int(0), v);
}

// `x op= v` on a variable: an object runs its in-place dunder
inline Value __y_iadd(const Value &a, const Value &b) { return __y_iop(OpCode::OP_IADD, TokenType::PLUS, a, b); }
inline Value __y_isub(const Value &a, const Value &b) { return __y_iop(OpCode::OP_ISUB, TokenType::MINUS, a, b); }
inline Value __y_imul(const Value &a, const Value &b) { return __y_iop(OpCode::OP_IMUL, TokenType::STAR, a, b); }
inline Value __y_idiv(const Value &a, const Value &b) { return __y_iop(OpCode::OP_IDIV, TokenType::SLASH, a, b); }
inline Value __y_shallow_copy(const Value &v) {
    if (v.type == ValueType::INSTANCE) {
        if (v.ref.use_count() == 1) return v; // nothing else holds this brand-new object: nothing to copy (as OP_SHALLOW_COPY)
        static __YOp op(OpCode::OP_SHALLOW_COPY, 1);
        return op(v);
    }
    return (shallowCopy)(v);
}
inline Value __y_deep_copy(const Value &v) {
    if (v.type == ValueType::INSTANCE) {
        static __YOp op(OpCode::OP_DEEP_COPY, 1);
        return op(v);
    }
    CloneDunderScope scope; // nested objects meet their __clone__ inside the copy
    return (deepCopy)(v);
}
// `!==` has its own dunder (__distinct__), not the negation of __identical__
// comparisons as values: an object's dunder answers with whatever it returns (not necessarily a bool)
#define Y_VCMP(NAME, BOOLFN, TOK)                                                                                         \
    inline Value NAME(const Value &a, const Value &b) {                                                                  \
        if (a.type == ValueType::INSTANCE || b.type == ValueType::INSTANCE) return __y_binop(TokenType::TOK, a, b);      \
        return Value::Bool(BOOLFN(a, b));                                                                                \
    }                                                                                                                    \
    template <class A, class B> inline Value NAME(const A &a, const B &b) { return Value::Bool(BOOLFN(a, b)); }          \
    template <class B> inline Value NAME(const Value &a, const B &b) { return NAME(a, __y_val(b)); }                     \
    template <class A> inline Value NAME(const A &a, const Value &b) { return NAME(__y_val(a), b); }
inline bool __y_strict_neq(const Value &a, const Value &b) {
    if (a.type == ValueType::INSTANCE || b.type == ValueType::INSTANCE) return __y_binop(TokenType::STRICT_NEQ, a, b).isTruthy();
    return !a.strictEquals(b);
}
Y_VCMP(__y_veq, __y_eq, EQ)
Y_VCMP(__y_vneq, __y_neq, NEQ)
Y_VCMP(__y_vseq, __y_strict_eq, STRICT_EQ)
Y_VCMP(__y_vsneq, __y_strict_neq, STRICT_NEQ)
Y_VCMP(__y_vlt, __y_lt, LT)
Y_VCMP(__y_vlte, __y_lte, LTE)
Y_VCMP(__y_vgt, __y_gt, GT)
Y_VCMP(__y_vgte, __y_gte, GTE)
// `for x in obj`: an object gives its __traverse__ (a list, ... or an iterator object); anything else is left alone
inline Value __y_to_stream(const Value &v) {
    if (v.type != ValueType::INSTANCE) return v;
    static __YOp op(OpCode::OP_TO_STREAM, 1);
    return op(v);
}
// one step of an iterator object (OP_FOR_ITER): its __advance__(step); false when it raises IteratorError
inline bool __y_advance(const Value &stream, long long step, Value &out) {
    auto *inst = static_cast<InstanceObject *>(stream.ref.get());
    ClassObject *cls = inst->klass;
    const Value *adv = nullptr;
    for (auto *a : cls->mro)
        if (a->methods.count("__advance__")) { adv = &a->methods["__advance__"].func; break; }
    if (!adv) throw TypeError("Iterator object missing '__advance__' method", 0, 0);
    try {
        out = __y_call_vm(*adv, {stream, __y_class_value(cls), Value::Int(step)});
    } catch (const LangError &e) {
        if (e.type == "IteratorError") return false;
        throw;
    }
    out = (shallowCopy)(out);
    out.isLocked = false;
    out.isConst = false;
    return true;
}
inline Value __y_obj_index(const Value& base, const Value& index) {
    static __YOp op(OpCode::OP_GET_INDEX, 2);
    return op(base, index);
}
inline void __y_obj_set_index(const Value& base, const Value& index, const Value& val) {
    static __YOp op(OpCode::OP_SET_INDEX, 3);
    Value a[3] = {base, index, val};
    op(a, 3);
}
// `@x` on an object with __ref__: the hook's result is what the reference stands for
inline bool __y_ref_hook(const Value &v, Value &out) {
    if (v.type != ValueType::INSTANCE) return false;
    auto *cls = static_cast<InstanceObject *>(v.ref.get())->klass;
    for (auto *a : cls->mro) {
        auto it = a->methods.find("__ref__");
        if (it == a->methods.end()) continue;
        out = __y_call_vm(it->second.func, {v, __y_class_value(cls)});
        return true; // (a hook that returns the object itself still gives the object by value: the VM's check for that runs before the method has returned)
    }
    return false;
}
// A Warning thrown by a destructor is only an error if some try on the call stack catches it (the VM looks at the
// handlers of its frames). A transpiled try is C++ code, so while its body runs a stand-in frame with a handler for
// its catch types sits in transpiled_vm: the OP_CATCH list `warningCaught` reads.
inline Chunk *__y_try_chunk(const std::vector<std::string> &types) {
    auto *c = new Chunk();
    c->write(OpCode::OP_CATCH, 0, 0);
    c->write((uint8_t)types.size(), 0, 0);
    for (auto &t : types) c->write((uint8_t)c->addConstant(Value::String(t)), 0, 0);
    c->write(OpCode::OP_JUMP_IF_FALSE, 0, 0);
    c->write((uint8_t)0, 0, 0);
    c->write((uint8_t)0, 0, 0);
    c->write(OpCode::OP_POP, 0, 0);
    c->write(OpCode::OP_RETURN, 0, 0);
    return c;
}
struct __YTryReg {
    explicit __YTryReg(Chunk *c) {
        CallFrame f;
        f.function = nullptr;
        f.ip = nullptr;
        f.basePointer = 0;
        ExceptionHandler h;
        h.chunk = c;
        h.catchAddress = 0;
        h.finallyAddress = -1;
        h.stackDepth = 0;
        h.scopeDepth = 0;
        f.handlerStack.push_back(h);
        transpiled_vm.frames.push_back(std::move(f));
    }
    ~__YTryReg() { transpiled_vm.frames.pop_back(); }
};
// a typed parameter that the C++ signature does not carry (object(), list(), string(), ...): the binder's check
inline void __y_check_param(const Value &v, ValueType want, const char *name) {
    Value c = v;
    if (!coerceToType(c, want))
        throw TypeError(std::string("Type mismatch for '") + name + "': expected " + typeSpecName(want) + ", got " + typeSpecName(v.type == ValueType::REFERENCE && v.get_ptr_safe() ? v.get_ptr_safe()->type : v.type), 0, 0);
}
// `-> Point`: the value a function returns must fit its declared type
inline Value __y_ret_spec(Value v, const char *specText, const char *fn) {
    static std::unordered_map<std::string, std::shared_ptr<TypeSpec>> specs;
    auto &sp = specs[specText];
    if (!sp) sp = parseTypeSpecText(specText);
    enforceType(v, sp, std::string("the return value of '") + fn + "'", 0, 0);
    return v;
}
// `define class X` at run time: the name must be free (a class cannot be redefined: its instances point at it)
inline void __y_define_class(const std::shared_ptr<Env> &env, const char *name, const Value &cls, int line, int col) {
    if (env->exists(name) && env->get(name).type == ValueType::CLASS)
        throw NameError(std::string("Cannot redefine class '") + name + "'", line, col);
    env->set(name, cls, false, false);
}
// a destructor that failed under a `catch Warning` waits for the next point where the VM raises it (end of a try, a
// return, a delete); here those points call this
inline void __y_pending() { if (g_pendingWarning) transpiled_vm.raisePendingWarning(); }
template <class F> inline decltype(auto) __y_pend(F &&f) {
    if constexpr (std::is_void_v<decltype(f())>) { f(); __y_pending(); }
    else { decltype(auto) r = f(); __y_pending(); return r; }
}
// `delete x`: the object's __destruct__ runs now and every other reference to it reads NoType. The VM scrubs the
// references it can reach (globals, its stacks); the Envs of running calls and blocks are reached here.
inline void __y_delete(__YOp &del, const Value &ref) {
    Value target = ref;
    while (target.type == ValueType::REFERENCE && target.get_ptr_safe()) target = *target.get_ptr_safe();
    del(ref);
    if (target.type == ValueType::INSTANCE && target.ref.use_count() > 1) {
        gcKillTarget = target.ref.get();
        transpiled_vm.markEnv(y_transpile_globals.get());
        for (Env *e : __y_live_envs) transpiled_vm.markEnv(e);
        gcKillTarget = nullptr;
    }
    __y_pending();
}
// the elements of whatever a comprehension or a multi-collection `for` walks: an object gives its __traverse__
// (an iterator object is driven through __advance__ to its end), anything else is as before
inline std::vector<Value> __y_iter_vector(const Value &v) {
    Value st = __y_to_stream(v);
    if (st.type == ValueType::INSTANCE) {
        std::vector<Value> out;
        Value item;
        for (long long step = 0; __y_advance(st, step, item); step++) out.push_back(item);
        return out;
    }
    return __y_to_vector(transpiled_vm.prepareIterable(st, 0, 0));
}
// `f(@x)` binding a `Value&` parameter: x itself, or what x's __ref__ hook returned instead
inline Value &__y_hooked_ref(const std::shared_ptr<Env> &env, const std::string &name) {
    Value &v = __y_env_val_ref(env, name);
    Value h;
    if (__y_ref_hook(v, h)) {
        static std::deque<Value> keep; // the callee only needs it during the call
        keep.push_back(h);
        if (keep.size() > 64) keep.pop_front();
        return keep.back();
    }
    return v;
}
// nand / nor: objects answer with __nand__ / __r_nand__ (all operands are evaluated first)
inline Value __y_nandnor(TokenType op, const Value &a, const Value &b) {
    if (a.type == ValueType::INSTANCE || b.type == ValueType::INSTANCE) {
        static __YOp nand(OpCode::OP_NAND, 2), nor(OpCode::OP_NOR, 2);
        return op == TokenType::NAND ? nand(a, b) : nor(a, b);
    }
    bool x = __y_is_truthy(a), y = __y_is_truthy(b);
    return Value::Bool(op == TokenType::NAND ? !(x && y) : !(x || y));
}
// x++ / x-- on a variable: an object runs __increment__ / __decrement__ (or its += / + fallbacks)
inline Value __y_inc(const Value &v) {
    if (v.type == ValueType::INSTANCE) { static __YOp op(OpCode::OP_INCDEC, 1, nullptr, {1}); return op(v); }
    return __y_add(v, Value::Int(1LL));
}
// `x++;` as a statement: an object without any of the increment dunders gets the VM's INC_LOCAL message
inline Value __y_inc_stmt(const Value &v) {
    if (v.type == ValueType::INSTANCE) {
        auto *cls = static_cast<InstanceObject *>(v.ref.get())->klass;
        bool has = false;
        for (auto *a : cls->mro) has = has || a->methods.count("__increment__") || a->methods.count("__plus_eq__") || a->methods.count("__plus__");
        if (!has)
            throw TypeError("Unsupported operand type for ++ (or += 1): " + cls->name, 0, 0).help("define __increment__ (or __plus_eq__/__plus__) in the class");
    }
    return __y_inc(v);
}
// x++ / x-- as an expression: `old` is the value before (an object: a deep copy taken before its in-place dunder ran), the result the new value
inline Value __y_incdec_post(const Value &v, bool inc, Value &old) {
    if (v.type == ValueType::INSTANCE) {
        static __YOp ops[2] = {[] { __YOp o(OpCode::OP_INCDEC, 1, nullptr, {2}); o.pre = {(uint8_t)OpCode::OP_DUP}; o.tail = {(uint8_t)OpCode::OP_BUILD_TUPLE, 2}; return o; }(),
                               [] { __YOp o(OpCode::OP_INCDEC, 1, nullptr, {3}); o.pre = {(uint8_t)OpCode::OP_DUP}; o.tail = {(uint8_t)OpCode::OP_BUILD_TUPLE, 2}; return o; }()};
        Value r = ops[inc ? 1 : 0](v);
        auto &el = static_cast<TupleObject *>(r.ref.get())->elements;
        old = el[0]; // (a tuple's elements are const: these two are plain values again)
        old.isConst = false;
        Value nv = el[1];
        nv.isConst = false;
        return nv;
    }
    old = v;
    return inc ? __y_add(v, Value::Int(1LL)) : __y_sub(v, Value::Int(1LL));
}
inline Value __y_dec(const Value &v) {
    if (v.type == ValueType::INSTANCE) { static __YOp op(OpCode::OP_INCDEC, 1, nullptr, {0}); return op(v); }
    return __y_sub(v, Value::Int(1LL));
}

// --- building a class ---
// one VM instruction that is run once (class construction): [pushes] op bytes
inline Value __y_run_once(const std::vector<Value> &pushes, OpCode op, const std::function<void(Chunk &)> &operands, int line, int col, const char *spec = nullptr, const char *specName = "") {
    Chunk ch;
    for (auto &v : pushes) {
        ch.write(OpCode::OP_CONSTANT, line, col);
        ch.write((uint8_t)ch.addConstant(v), line, col);
    }
    if (spec && *spec) {
        ch.typeSpecs.push_back(parseTypeSpecText(spec));
        ch.write(OpCode::OP_CHECK_TYPE, line, col);
        ch.write((uint8_t)0, line, col);
        ch.write((uint8_t)ch.addConstant(Value::String(specName)), line, col);
    }
    ch.write(op, line, col);
    operands(ch);
    ch.write(OpCode::OP_RETURN, line, col);
    __YLease lease;
    lease.vm->run(ch);
    return lease.vm->stack.back();
}
inline Value __y_class_new(const char *name, const std::vector<Value> &parents, int line, int col) {
    std::vector<Value> pushes = parents;
    pushes.push_back(Value::String(name));
    return __y_run_once(pushes, OpCode::OP_CLASS, [&](Chunk &c) { c.write((uint8_t)parents.size(), line, col); }, line, col);
}
// a declared (static or instance) field; `value` is NoType for an instance field (only its access and flags are recorded)
inline void __y_class_field(const Value &cls, const Value &value, int flags, const char *name, const char *spec, int line, int col) {
    __y_run_once({cls, value}, OpCode::OP_CLASS_FIELD, [&](Chunk &c) {
        c.write((uint8_t)flags, line, col);
        c.write((uint8_t)c.addConstant(Value::String(name)), line, col);
    }, line, col, spec, name);
}
inline void __y_class_method(const Value &cls, const Value &fn, int access, int line, int col) {
    if (static_cast<FunctionObject *>(fn.ref.get())->name == "__destruct__") __y_has_destructors = true;
    __y_run_once({cls, fn}, OpCode::OP_METHOD, [&](Chunk &c) { c.write((uint8_t)access, line, col); }, line, col);
}
inline ParamSpec __y_param(const char *name, CopyMode mode, ValueType type, bool isConst, bool isVariadic, bool isKwargs, std::function<Value()> dflt = nullptr, const char *spec = "") {
    ParamSpec p{name, mode, type, nullptr, nullptr, isConst, isVariadic, isKwargs};
    if (*spec) p.spec = parseTypeSpecText(spec);
    if (dflt) { // the default is evaluated by the VM at each call that omits it: a chunk that calls the C++ expression
        auto *ch = new Chunk();
        ch->write(OpCode::OP_CONSTANT, 0, 0);
        ch->write((uint8_t)ch->addConstant(Value::Native([dflt](const std::vector<Value> &, int, int) { return dflt(); })), 0, 0);
        ch->write(OpCode::OP_CALL, 0, 0);
        ch->write((uint8_t)0, 0, 0);
        ch->write(OpCode::OP_RETURN, 0, 0);
        p.defaultChunk = ch;
    }
    return p;
}
// the FunctionObject of a method: parameters (self and obj first), and a chunk that hands the bound parameters to `body`
inline Value __y_method(const char *name, std::vector<ParamSpec> params, ValueType rt, bool retConst, bool retRef, bool cached, const char *retSpec, NativeFunc body) {
    std::vector<ParamSpec> all;
    all.push_back({"self", CopyMode::SHALLOW, ValueType::NOTYPE, nullptr, nullptr, false, false, false});
    all.push_back({"obj", CopyMode::SHALLOW, ValueType::NOTYPE, nullptr, nullptr, false, false, false});
    for (auto &p : params) all.push_back(p);
    auto *ch = new Chunk();
    for (size_t i = 0; i < all.size(); i++) {
        ch->write(all[i].mode == CopyMode::REF ? OpCode::OP_REF_LOCAL : OpCode::OP_GET_LOCAL, 0, 0);
        ch->write((uint8_t)i, 0, 0);
    }
    ch->write(OpCode::OP_CONSTANT, 0, 0);
    ch->write((uint8_t)ch->addConstant(Value::Native(body)), 0, 0);
    ch->write(OpCode::OP_CALL, 0, 0);
    ch->write((uint8_t)all.size(), 0, 0);
    ch->write(OpCode::OP_RETURN, 0, 0);
    auto *f = new __YNative(all, rt, {}, retConst, {}, nullptr, cached, ch, retRef);
    f->body = body;
    if (*retSpec) f->returnSpec = parseTypeSpecText(retSpec);
    f->name = name;
    Value v;
    v.type = ValueType::FUNCTION;
    v.ref = std::shared_ptr<HeapObject>(f);
    return v;
}
