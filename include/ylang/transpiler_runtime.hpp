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
[[noreturn]] inline void __y_throw_value(const Value &v, int line, int col) { throwErrorValue(v, line, col); }
[[noreturn]] inline void __y_throw_typed(const char *type, const Value &v, int line, int col) {
    throw makeError(type, v.type == ValueType::STRING ? v.asString() : valueToString(v), line, col);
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
inline std::string __y_script_name = "program.ymm"; // set by the generated main, quoted in error locations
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
inline void __y_stack_init(char *base) {
    __y_stack_base = base;
    long size = 1L << 20; // Windows default
#if !defined(_WIN32)
    struct rlimit rl;
    size = (getrlimit(RLIMIT_STACK, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY) ? (long)rl.rlim_cur : 8L << 20;
#endif
    __y_stack_room = size - (256L << 10);
}
inline void __y_stack_check() {
    if (__y_stack_base - (char *)__builtin_frame_address(0) > __y_stack_room)
        throw RecursionError("Stack Overflow Maximum call stack size exceeded.", 0, 0);
}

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
inline Value __y_make_ref(const std::shared_ptr<Env>& env, const std::string& name) {
    auto& var = __y_lookup(env, name);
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
inline bool __y_is_truthy(const Value& v) { return v.isTruthy(); }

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
inline Value __y_get_index(const Value& base, const Value& index) { return indexValue(base, index, 0, 0); }
inline Value __y_get_index(const Value& base, long long idx) {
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
    return Value::None();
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
