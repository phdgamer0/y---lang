#pragma once
#ifdef _MSC_VER
#include "msvc_compat.hpp" // the GCC builtins used below; libraries do not get the /FI of y---lang's own targets (found next to this header, whatever -I the library uses)
#endif

#include "ylang/int128.hpp"
#include <exception>
#include <typeinfo>
#if defined(__GLIBCXX__) || defined(_LIBCPP_VERSION)
#include <cxxabi.h>
#endif
#include <optional>
#include "ylang/objects.hpp"
#include "ylang/vm.hpp"
#include "ylang/conc.hpp"
#include "ylang/diagnostics.hpp"
#include "ylang/ast.hpp"
#include "ylang/type_test.hpp"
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
// like __y_val, but an lvalue Value is passed on as it is (for a callee that takes `const Value &` and finishes before the next operand is evaluated)
template <class T> inline decltype(auto) __y_cv(T &&v) {
    if constexpr (std::is_same_v<std::remove_cv_t<std::remove_reference_t<T>>, Value> && std::is_lvalue_reference_v<T>) return static_cast<const Value &>(v);
    else return __y_val(std::forward<T>(v));
}

// --- Objects in operators ---
// An object takes part in an operator through its dunder (__plus__, __less__, ...): the VM runs those, so every
// operator helper of this file reaches the VM instruction through __y_binop (see "Classes and objects" at the end).
// Plain values still go to EvaluateConstBinary (the macro below routes every later use through __y_binop).
inline Value __y_obj_binop(TokenType op, const Value &a, const Value &b);
inline Value __y_unop(OpCode op, const Value &a);
inline Value __y_deep_copy(const Value &v);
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
    // EvaluateConstBinary raises plain runtime_errors; the VM turns them into typed errors (throwOpError) and handles `list * int` itself
    try {
        if (op == TokenType::STAR && a.type == ValueType::LIST && b.type == ValueType::INT) {
            auto *l = static_cast<ListObject *>(a.ref.get());
            std::vector<Value> res;
            if (b.iVal > 0 && !l->elements.empty()) {
                if ((unsigned long long)b.iVal > 50000000ULL / l->elements.size()) throw MemoryError("List repetition too large", 0, 0);
                res.reserve(l->elements.size() * b.iVal);
                ShareInstancesScope share_; // [obj] * n shares the instances (like the VM)
                for (long long i = 0; i < b.iVal; i++)
                    for (const auto &el : l->elements) res.push_back(el.type == ValueType::INSTANCE ? el : __y_deep_copy(el));
            }
            return Value::List(res);
        }
        return EvaluateConstBinary(op, a, b);
    } catch (const std::runtime_error &e) {
        throwOpError(e, 0, 0);
    }
}
#define EvaluateConstBinary(op, a, b) __y_binop(op, a, b)
// `let b = a` / `$a`: an object may define __copy__ / __clone__, which the VM's copy instructions run
inline Value __y_shallow_copy(const Value &v);
inline Value __y_deep_copy(const Value &v);
#define shallowCopy(v) __y_shallow_copy(v)
#define deepCopy(v) __y_deep_copy(v)
struct __YOp;
inline bool __y_via_dunder(__YOp &op, const Value &a, const Value *b, Value &out);
inline Value __y_call_nested(const Value &self, const Value &func, const std::vector<Value> &args);
inline Value __y_call_vm(const Value &callee, const std::vector<Value> &args, __YOp *site = nullptr);
inline Value __y_call_direct(const Value &callee, const std::vector<Value> &args, __YOp *site = nullptr);
inline bool __y_obj_truthy(const Value &v);
template <int ID> inline bool __y_no_dunder(const Value &inst, const char *name); // true: the object's class has no such method (cached per class for the current g_classEpoch)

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

// the position of the operation that raised an error the helpers could not place (see __Y_AT in the generated file)
template <class F> inline decltype(auto) __y_at_wrap(int line, int col, F &&f) {
    try { return f(); } catch (LangError &e) { if (e.line == 0) { e.line = line; e.col = col; } throw; }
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
    if (q >= 9223372036854775808.0 || q < -9223372036854775808.0) __y_int_overflow(); // only reached when the result is stored into a typed int
    return (long long)q;
}
inline double __y_negd(double x) { return -x; }
inline double __y_fmod(double a, double b) {
    if (b == 0.0) throw DivisionByZeroError("Modulo by zero", 0, 0);
    double r = std::fmod(a, b);
    return (r != 0 && ((r < 0) != (b < 0))) ? r + b : r;
}
inline long long __y_shr(long long a, long long b) { if (b < 0) throw ValueError("Negative shift count", 0, 0); return b >= 63 ? (a < 0 ? -1 : 0) : a >> b; }

// --- Errors: same types and report as the VM ---
// the error being handled, as a LangError (vm_ops throws plain runtime_errors; the VM converts them per opcode)
inline LangError __y_current_error() {
#if defined(__GLIBCXX__) || defined(_LIBCPP_VERSION)
    // the common case (a y-- throw) without rethrowing to find the type: both libraries keep the object pointer as the only member of exception_ptr
    if (abi::__cxa_current_exception_type() == &typeid(LangError)) {
        std::exception_ptr p = std::current_exception();
        static_assert(sizeof(p) == sizeof(void *), "exception_ptr layout");
        return *static_cast<const LangError *>(*reinterpret_cast<void **>(&p));
    }
#endif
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
// A Warning that no try catches is shown on stderr and the program goes on after the throw (as in the VM's run loop).
// While a transpiled try runs a stand-in frame holds its catch types (__YTryReg), which is what warningCaught reads.
inline std::string __y_script_name = "program.ymm"; // set by the generated main, quoted in error locations
[[gnu::always_inline]] inline void __y_throw_or_warn(LangError &e) {
    if (isWarningError(e) && !warningCaught(e)) {
        std::cout.flush();
        renderDiagnostic(std::cerr, toDiagnostic(e, true), "", __y_script_name);
        return;
    }
    throw std::move(e);
}
// `throw Type, msg` in a function the caller runs as f<true> (see NtTry in the transpiler): the error waits in the slot, the function returns, the caller
// takes it and jumps to its handler. false: nothing to unwind (a Warning that no try catches is shown and the function goes on, as __y_throw_or_warn does).
inline std::optional<LangError> __y_nt_slot;
inline bool __y_throw_nt(const char *type, const Value &v, int line, int col) {
    LangError e = makeError(type, v.type == ValueType::STRING ? v.asString() : valueToString(v), line, col);
    if (isWarningError(e) && !warningCaught(e)) {
        std::cout.flush();
        renderDiagnostic(std::cerr, toDiagnostic(e, true), "", __y_script_name);
        return false;
    }
    __y_nt_slot.emplace(std::move(e));
    return true;
}
// the error a handler found no catch for, thrown again: the object the C++ throw carried, else (an error that arrived by a jump) the LangError
[[noreturn]] inline void __y_rethrow(std::exception_ptr &ep, const LangError &e) {
    if (ep) std::rethrow_exception(ep);
    throw e;
}
inline void __y_throw_value(const Value &v, int line, int col) {
    try { throwErrorValue(v, line, col); } catch (LangError &e) { __y_throw_or_warn(e); }
}
[[gnu::always_inline]] inline void __y_throw_typed(const char *type, const Value &v, int line, int col) {
    LangError e = makeError(type, v.type == ValueType::STRING ? v.asString() : valueToString(v), line, col);
    __y_throw_or_warn(e);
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
inline long __y_thread_stack = 0; // size of the stack __y_run_big_stack gave the program (0: the process stack)
inline void __y_stack_init(char *base) {
    __y_stack_base = base;
    long size = 256L << 20; // Windows: what the program is linked with (-Wl,--stack,268435456 in CMakeLists.txt, ymm -t and the test harness)
#if !defined(_WIN32)
    struct rlimit rl;
    size = (getrlimit(RLIMIT_STACK, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY) ? (long)rl.rlim_cur : 8L << 20;
#endif
    if (__y_thread_stack) size = __y_thread_stack;
    __y_stack_room = size - (256L << 10);
}
inline void __y_stack_check() {
    // a frame outside the program's own stack is in a task of the VM's scheduler (its stack has a limit of its own and can lie right below this one) or in another thread
    char *at = (char *)__builtin_frame_address(0);
    const unsigned long long used = (unsigned long long)(__y_stack_base - at), room = (unsigned long long)__y_stack_room;
    if (__builtin_expect(used <= room, 1)) return;
    const int task = concTaskStack(at);
    if (task > 0 || (task < 0 && used < room + (256ULL << 10)))
        throw RecursionError("Stack Overflow Maximum call stack size exceeded.", 0, 0);
}

// the VM allows 20,000 nested calls and then raises this error; a call guard counts them the same way
inline long __y_depth = 0;
// the same limit as the VM's (20,000 by default); YMM_MAX_DEPTH=N changes it at run time. The native stack must hold that many frames (else the stack guard below raises first).
inline long __y_max_depth = [] { const char *e = std::getenv("YMM_MAX_DEPTH"); long n = e ? std::atol(e) : 0; return n >= 100 && n <= 5000000 ? n : 20000L; }(); // the VM accepts 100 .. 5,000,000
// The VM checks a return value after the return left its try blocks: the error is not seen by a catch of the same function. The check here runs inside
// the C++ try, so it marks the depth of the function; the catch clauses of that function rethrow (a catch that lets an error through clears the mark).
inline long g_retChkDepth = -1;
// A parameter's check (`Type mismatch for 'a'`) knows the call depth it was raised at: the VM binds the arguments after all of them are
// evaluated, so a call that evaluates several arguments holds this error back (__YDefer) until the others have run.
struct __YCkErr : TypeError {
    long depth;
    explicit __YCkErr(const std::string &m) : TypeError(m, 0, 0), depth(__y_depth) {}
};
struct __YDefer {
    int idx = INT_MAX;
    std::exception_ptr ep;
    template <class F> auto run(int k, F &&f) -> std::decay_t<decltype(f())> {
        try { return f(); }
        catch (__YCkErr &e) {
            if (e.depth != __y_depth) throw;
            if (k < idx) { idx = k; ep = std::current_exception(); }
            return std::decay_t<decltype(f())>{};
        }
    }
    void check() { if (ep) std::rethrow_exception(ep); }
};
inline void __y_retchk_mark() { g_retChkDepth = __y_depth; }
struct __YFrame {
    __YFrame() {
        if (__y_depth >= __y_max_depth) throw RecursionError("Maximum recursion depth exceeded (" + std::to_string(__y_max_depth) + " nested calls). Check the base case of the recursive function.", 0, 0);
        __y_depth++;
        __y_stack_check();
    }
    ~__YFrame() { __y_depth--; }
};
// The VM runs its script inside run(), so its count of nested runs starts at 1 (it refuses the 501st: "500 nested native-to-VM calls").
// The program runs inside one run() too, so the same shapes stop at the same depth.
inline int __y_call_main(int (*f)(int, char **), int argc, char **argv) {
    int rc = 1;
    VM outer;
    Chunk ch;
    ch.write(OpCode::OP_CONSTANT, 0, 0);
    ch.write((uint8_t)ch.addConstant(Value::Native([&](const std::vector<Value> &, int, int) -> Value { rc = f(argc, argv); return Value::None(); })), 0, 0);
    ch.write(OpCode::OP_CALL, 0, 0);
    ch.write((uint8_t)0, 0, 0);
    ch.write(OpCode::OP_RETURN, 0, 0);
    outer.run(ch);
    return rc;
}
#if !defined(_WIN32)
#include <pthread.h>
struct __YMainArgs { int (*f)(int, char **); int argc; char **argv; int rc; TaskHot hot; TaskCtx *ctx; };
// the VM's per-task state is per thread (N2): the program thread continues the starting thread's state (what static initialisers made, the collector list) and hands it back at the end
inline void *__y_main_thread(void *p) {
    auto *a = static_cast<__YMainArgs *>(p);
    g_hot = a->hot;
    g_taskCtx = a->ctx;
    a->rc = __y_call_main(a->f, a->argc, a->argv);
    a->hot = g_hot;
    return nullptr;
}
// the program runs on a 1 GB (reserved, not committed) stack so that 20,000 nested calls fit like in the VM
inline int __y_run_big_stack(int (*f)(int, char **), int argc, char **argv) {
    __YMainArgs a{f, argc, argv, 1, g_hot, &taskCtx()};
    pthread_attr_t attr;
    pthread_t th;
    __y_thread_stack = 1L << 30;
    if (pthread_attr_init(&attr) == 0 && pthread_attr_setstacksize(&attr, (size_t)__y_thread_stack) == 0 && pthread_create(&th, &attr, __y_main_thread, &a) == 0) {
        pthread_join(th, nullptr);
        g_hot = a.hot;
        return a.rc;
    }
    __y_thread_stack = 0;
    return __y_call_main(f, argc, argv);
}
#else
inline int __y_run_big_stack(int (*f)(int, char **), int argc, char **argv) { return __y_call_main(f, argc, argv); }
#endif

// --- Untyped locals kept as a C++ Value instead of in current_env (mirror Env::get / Env::assign) ---
inline Value &__y_rd(Value &v) {
    if (v.type == ValueType::REFERENCE)
        if (Value *t = v.get_ptr_safe()) return *t;
    return v;
}
inline const Value &__y_rd(const Value &v) {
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
        if (isLocked && tgt->type == ValueType::FLOAT && (nv.type == ValueType::INT || nv.type == ValueType::BIGINT)) // `@x: float` is a declared float: it widens an int
            return __y_store_val(slot, isConst, isLocked, Value::Float(nv.asFloat()), alias);
        if ((!isLocked || slot.fw == FW_REF_BIGINT) && !refTakes(slot, nv)) checkRefWrite(slot, nv, 0, 0); // first: it may widen an int (a typed `@x: T` parameter: its own lock speaks)
        if ((tgt->isLocked || isLocked) && lockForbids(slot, *tgt, nv))
            throw TypeError("Cannot change type of locked variable via reference: it holds " + typeSpecName(tgt->type) + ", got " + typeSpecName(nv.type), 0, 0);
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
// a parameter's value arrived with the const / lock flags of the argument (the VM's binder keeps them): a store honours them
inline void __y_assign_param(Value &var, Value v) {
    if (v.type == ValueType::REFERENCE) { var = std::move(v); return; }
    __y_store_val(var, var.isConst, var.isLocked, v);
}
// binds a parameter in the Env: the flags of the argument join those of the parameter
inline void __y_bind(const std::shared_ptr<Env> &env, const char *name, const Value &v, bool locked, bool isConst) { env->set(name, v, locked || v.isLocked, isConst || (v.isConst && (v.type == ValueType::INSTANCE || (name[0] == 's' && !__builtin_strcmp(name, "self"))))); } // a const argument is not const in the callee, but a const receiver stays const
// 2, not true: the parameter is const because of its argument, not by its declaration, so it can be pointed elsewhere
inline int __y_ref_const(const Value &v) { // a const reference, or one to a place that holds a const object or collection (a const scalar behind a plain reference is seen by the store, with its own text)
    const Value *t = v.type == ValueType::REFERENCE ? v.get_ptr_safe() : nullptr;
    return v.isConst || (t && t->isConst && t->ref) ? 2 : 0;
}
inline Value __y_flagged(Value v, bool isConst, bool isLocked) { v.isConst |= isConst; v.isLocked |= isLocked; return v; }
inline void __y_plain(Value &v) {
    static_assert(offsetof(Value, isLocked) == offsetof(Value, isConst) + 1, "the two flags are tested with one load");
    unsigned short both; __builtin_memcpy(&both, &v.isConst, 2); // one load for const and lock: this runs at every return of a variable
    if (__builtin_expect(both != 0, 0) &&(v.type == ValueType::BIGINT || (!v.ref && (v.type == ValueType::INT || v.type == ValueType::FLOAT || v.type == ValueType::BOOL)))) v.isConst = v.isLocked = false;
}
inline Value __y_plain_r(Value v) { __y_plain(v); return v; }
inline Value __y_own_str(Value v) { // `return self.name`: the caller gets a copy of a string field, never the field's own string
    if (v.type != ValueType::STRING || v.ref.use_count() == 1) return v;
    Value own = Value::String(static_cast<StringObject *>(v.ref.get())->value);
    own.isConst = v.isConst, own.isLocked = v.isLocked;
    return own;
}
inline Value __y_flagged_const(Value v) {
    switch (v.type) { case ValueType::STRING: case ValueType::LIST: case ValueType::SET: case ValueType::TUPLE: case ValueType::DICT: case ValueType::VECTOR: return v; default: v.isConst = true; return v; }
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
    if (v.type == ValueType::BIGINT) __y_int_overflow(); // an int() stays an int(): no growing into a BigInt
    // a native int variable only ever holds an int: anything else is the locked-type error of the VM
    throw TypeError("Cannot change type of locked variable: it holds int(), got " + typeSpecName(v.type), 0, 0);
}

// a store into a native float / bool that is type-locked (typed parameter, `:=`): only a value of that type fits
inline double __y_lock_float(const Value &v0) {
    const Value &v = v0.type == ValueType::REFERENCE && v0.get_ptr_safe() ? *v0.get_ptr_safe() : v0;
    if (v.type == ValueType::FLOAT) return v.fVal;
    throw TypeError("Cannot change type of locked variable: it holds float(), got " + typeSpecName(v.type), 0, 0);
}
inline bool __y_lock_bool(const Value &v0) {
    const Value &v = v0.type == ValueType::REFERENCE && v0.get_ptr_safe() ? *v0.get_ptr_safe() : v0;
    if (v.type == ValueType::BOOL) return v.bVal;
    throw TypeError("Cannot change type of locked variable: it holds bool(), got " + typeSpecName(v.type), 0, 0);
}
// a write through an `@x: int` parameter
inline long long __y_to_int_ref(const Value& v0) {
    const Value &v = v0.type == ValueType::REFERENCE && v0.get_ptr_safe() ? *v0.get_ptr_safe() : v0;
    if (v.type == ValueType::INT) return v.iVal;
    throw TypeError("Cannot change type of locked variable via reference: it holds int(), got " + typeSpecName(v.type), 0, 0);
}
inline long long __y_to_int_ref(long long v) { return v; }
// the same for `@x: float` (an int is widened) and `@x: bool`: never a silent conversion of another type
inline double __y_to_float_ref(double v) { return v; }
inline double __y_to_float_ref(long long v) { return (double)v; }
inline double __y_to_float_ref(const Value& v0) {
    const Value &v = v0.type == ValueType::REFERENCE && v0.get_ptr_safe() ? *v0.get_ptr_safe() : v0;
    if (v.type == ValueType::FLOAT) return v.fVal;
    if (v.type == ValueType::INT || v.type == ValueType::BIGINT) return v.asFloat();
    throw TypeError("Cannot change type of locked variable via reference: it holds float(), got " + typeSpecName(v.type), 0, 0);
}
inline bool __y_to_bool_ref(bool v) { return v; }
inline bool __y_to_bool_ref(const Value& v0) {
    const Value &v = v0.type == ValueType::REFERENCE && v0.get_ptr_safe() ? *v0.get_ptr_safe() : v0;
    if (v.type == ValueType::BOOL) return v.bVal;
    throw TypeError("Cannot change type of locked variable via reference: it holds bool(), got " + typeSpecName(v.type), 0, 0);
}
inline bool __y_to_bool_ref(long long v) { return __y_to_bool_ref(Value::Int(v)); }
inline bool __y_to_bool_ref(double v) { return __y_to_bool_ref(Value::Float(v)); }
inline double __y_to_float(double v) { return v; }
inline double __y_to_float(long long v) { return (double)v; }
inline double __y_to_float(const Value& v) { return v.asFloat(); }

inline bool __y_to_bool(bool v) { return v; }
inline bool __y_to_bool(long long v) { return v != 0; }
inline bool __y_to_bool(const Value& v) { return v.isTruthy(); }

inline std::string __y_to_str(const std::string& v) { return v; }
inline std::string __y_to_str(const char* v) { return std::string(v); }
inline std::string __y_to_str(const Value& v) { return v.asString(); }
// a store into a native string that is type-locked (typed parameter): only a string fits
inline std::string __y_lock_str(const Value &v0) {
    const Value &v = v0.type == ValueType::REFERENCE && v0.get_ptr_safe() ? *v0.get_ptr_safe() : v0;
    if (v.type == ValueType::STRING) return v.asString();
    throw TypeError("Cannot change type of locked variable: it holds string(), got " + typeSpecName(v.type), 0, 0);
}

// arguments for typed parameters: the VM's fit rules (coerceToType) and its error text
// the marker of a return value: "^fname@line:col", the position of the `return`
[[noreturn]] inline void __y_ret_mismatch(const char *n, const char *want, const std::string &got) {
    std::string fn = n + 1;
    int line = 0, col = 0;
    if (size_t at = fn.rfind('@'); at != std::string::npos) line = std::atoi(fn.c_str() + at + 1), col = std::atoi(fn.c_str() + fn.find(':', at) + 1), fn.resize(at);
    __y_retchk_mark();
    throw TypeError("Return type mismatch in '" + fn + "': expected " + want + ", got " + got, line, col);
}
[[noreturn]] inline void __y_type_mismatch(const char *n, const char *want, const Value &got) {
    if (n[0] == '^') // "^fname": a return value, not a parameter
        __y_ret_mismatch(n, want, typeSpecName(got.type));
    throw __YCkErr(std::string("Type mismatch for '") + n + "': expected " + want + ", got " + typeSpecName(got.type));
}
inline bool __y_ret_conv(const Value &v, const char *tname, ValueType want, Value &out); // below, after y_transpile_globals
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
    { Value c; if (n[0] == '^' && __y_ret_conv(v, "int", ValueType::INT, c)) return c.iVal; }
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
    { Value c; if (n[0] == '^' && __y_ret_conv(v, "float", ValueType::FLOAT, c)) return c.fVal; }
    __y_type_mismatch(n, "float()", v);
}
inline bool __y_arg_bool(bool v, const char *) { return v; }
inline bool __y_arg_bool(const Value &v0, const char *n) {
    const Value &v = v0.type == ValueType::REFERENCE && v0.get_ptr_safe() ? *v0.get_ptr_safe() : v0;
    if (v.type == ValueType::BOOL) return v.bVal;
    { Value c; if (n[0] == '^' && __y_ret_conv(v, "bool", ValueType::BOOL, c)) return c.bVal; }
    __y_type_mismatch(n, "bool()", v);
}
// the check of a typed scalar parameter that the callee keeps as a Value (it checks again on entry): done at the call site, in argument order
inline Value __y_pre_int(Value v, const char *n) { (void)__y_arg_int(v, n); return v; }
inline Value __y_pre_float(Value v, const char *n) { (void)__y_arg_float(v, n); return v; }
inline Value __y_pre_bool(Value v, const char *n) { (void)__y_arg_bool(v, n); return v; }
inline std::string __y_arg_str(const std::string &v, const char *) { return v; }
inline std::string __y_arg_str(const char *v, const char *) { return v; }
inline std::string __y_arg_str(const Value &v0, const char *n) {
    const Value &v = v0.type == ValueType::REFERENCE && v0.get_ptr_safe() ? *v0.get_ptr_safe() : v0;
    if (v.type == ValueType::STRING) return v.asString();
    { Value c; if (n[0] == '^' && __y_ret_conv(v, "string", ValueType::STRING, c)) return c.asString(); }
    __y_type_mismatch(n, "string()", v);
}
inline std::string __y_arg_str(long long v, const char *n) { return __y_arg_str(Value::Int(v), n); } // `-> str` with a native number: the VM's conversion or error
inline std::string __y_arg_str(double v, const char *n) { return __y_arg_str(Value::Float(v), n); }
inline std::string __y_arg_str(bool v, const char *n) { return __y_arg_str(Value::Bool(v), n); }
inline Value __y_ret_text(const Value &v0, const char *n, bool held) { // `-> str` that may hand back a text somebody else holds: checked like __y_arg_str, the const mark kept; held: the very text, else a copy
    const Value &v = v0.type == ValueType::REFERENCE && v0.get_ptr_safe() ? *v0.get_ptr_safe() : v0;
    Value r = held && v.type == ValueType::STRING ? v : Value::String(__y_arg_str(v, n));
    r.isConst = v.type == ValueType::STRING && (v.isConst || v0.isConst);
    r.isLocked = false;
    return r;
}
template <class T> [[noreturn]] inline T __y_omitted_arg(const char *name) {
    throw MissingArgumentError(std::string("Argument '") + name + "' cannot be omitted.", 0, 0);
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
// A read of an Env variable by name (built-ins, loop variables kept in the Env, ...) remembers where it found the Var:
// the cache holds while no Env gained or lost a name anywhere (g_envShape, the VM's own guard for its global slots) and the
// lookup starts in the same Env; the value is read from the Var every time, so a rebinding is seen. An alias, a reference
// and a name that is not bound take the general path (and its errors).
struct __YSite { Var *var = nullptr; Env *env = nullptr; uint64_t shape = 0; std::string name; };
template <int N> inline __YSite &__y_site() { static __YSite s; return s; }
inline Value __y_get_site(__YSite &s, const std::shared_ptr<Env>& env, const char *name) {
    if (s.var == nullptr || s.shape != g_envShape || s.env != env.get()) {
        s.var = nullptr;
        if (s.name.empty()) s.name = name;
        for (Env *e = env.get(); e; e = e->parent.get()) {
            auto it = e->vars.find(s.name);
            if (it != e->vars.end()) { s.var = &it->second; s.env = env.get(); s.shape = g_envShape; break; }
        }
        if (!s.var) return __y_get(env, s.name);
    }
    Var &v = *s.var;
    if (v.alias || v.value.type == ValueType::REFERENCE) return env->get(s.name);
    Value val = v.value;
    val.isConst = v.isConst;
    val.isLocked = v.isLocked;
    return val;
}
inline void __y_rebind_env(const std::shared_ptr<Env> &env, const std::string &name, const Value &ref);
inline void __y_assign(const std::shared_ptr<Env>& env, const std::string& name, Value v) {
    Var &var = __y_lookup(env, name);
    if (!var.alias && v.type != ValueType::REFERENCE && transpiled_vm.globals && (var.isConst || var.value.type == ValueType::CLASS)) { // a global const names itself in the VM's message
        auto g = transpiled_vm.globals->vars.find(name);
        if (g != transpiled_vm.globals->vars.end() && &g->second == &var) {
            if (var.value.type == ValueType::CLASS && !var.isConst) throw NameError("Cannot reassign class '" + name + "'", 0, 0); // VM: its instances point at it
            throw ConstError(std::string("Cannot assign to const ") + (var.value.type == ValueType::REFERENCE ? "reference '" : "variable '") + name + "'", 0, 0);
        }
    }
    if (v.type == ValueType::REFERENCE) return __y_rebind_env(env, name, v);
    const bool valueConst = var.value.type == ValueType::REFERENCE && var.value.frozen && !var.value.isConst; // const only because the value it refers to is: the store says so ("via reference")
    __y_store_val(var.value, var.isConst && !valueConst, var.isLocked, v, var.alias);
}
inline bool __y_ref_hook(const Value &v, Value &out); // an object's __ref__ (see "Classes and objects")
// a reference to an Env variable dies when the variable is deleted (the VM: reads NoType, writes are dropped)
inline std::unordered_map<const Var*, unsigned> __y_var_gen;
struct __YVarRef : DeclaredRefObject { // holds its scope's Env weakly: when the scope ends the reference is dead, as in the VM
    std::weak_ptr<Env> env; std::string name; unsigned gen;
    std::shared_ptr<Env> keep; // a closure's `@` capture holds its scope: the variable outlives the call that made it
    __YVarRef(const std::shared_ptr<Env>& start, const std::string& n) : name(n) {
        Env *e = start.get();
        while (e && !e->vars.count(n)) e = e->parent.get();
        std::shared_ptr<Env> owner;
        for (std::shared_ptr<Env> c = start; c; c = c->parent) if (c.get() == e) { owner = c; break; }
        env = owner;
        auto it = e ? __y_var_gen.find(&e->vars.at(n)) : __y_var_gen.end(); gen = it == __y_var_gen.end() ? 0 : it->second;
    }
    Value *get_ptr() override {
        auto e = env.lock();
        if (!e) return deadRefTarget();
        auto vi = e->vars.find(name);
        if (vi == e->vars.end()) return deadRefTarget();
        Var &var = vi->second;
        auto it = __y_var_gen.find(&var);
        if ((it == __y_var_gen.end() ? 0 : it->second) != gen) return deadRefTarget();
        if (var.alias) return var.alias;
        if (var.value.type == ValueType::REFERENCE && var.value.get_ptr_safe()) return var.value.get_ptr_safe();
        return &var.value;
    }
};
inline Value __y_make_ref(const std::shared_ptr<Env>& env, const std::string& name) {
    auto& var = __y_lookup(env, name);
    {
        Value hooked;
        if (__y_ref_hook(var.alias ? *var.alias : var.value, hooked)) return hooked;
    }
    Value r;
    if (var.alias && !(var.value.type == ValueType::REFERENCE && var.value.ref && var.value.ref->type == ValueType::REFERENCE)) r = Value::Reference(var.alias, nullptr);
    else if (var.value.type == ValueType::REFERENCE && var.value.get_ptr_safe()) r = var.value;
    else r = Value::FromExisting(std::make_shared<__YVarRef>(env, name), ValueType::REFERENCE);
    if (var.isConst) constPlace(r, true); // a reference to a const variable is const
    return r;
}
// `@a` of a variable with a declared type
inline Value __y_typed_ref(Value r, const std::shared_ptr<TypeSpec> &sp, const Value &owner) { declareRef(r, sp, owner); return r; }
// an argument of a `Value&` parameter: the place itself, or the reference object when what is stored must be checked (a declared type, an element, a field)
inline Value &__y_ref_place(const Value &a) {
    Value *t = a.get_ptr_safe();
    if (!t) return const_cast<Value &>(a);
    if (a.ref && a.ref->type == ValueType::REFERENCE) {
        auto *var = dynamic_cast<__YVarRef *>(a.ref.get());
        if (!var || var->declared) return const_cast<Value &>(a);
    }
    return *t;
}
// `function<<@x>>(...)`: the closure keeps the scope of x alive, so it may be called after the function that made it has returned (as in the VM)
inline Value __y_make_ref_keep(const std::shared_ptr<Env>& env, const std::string& name) {
    Value r = __y_make_ref(env, name);
    if (r.ref && r.ref->type == ValueType::REFERENCE)
        if (auto *vr = dynamic_cast<__YVarRef *>(r.ref.get())) vr->keep = vr->env.lock();
    return r;
}
// `@x` of a const that is kept as a C++ variable: a const reference to a place of its own that lives as long as the reference
inline Value __y_const_ref(Value v) {
    auto env = std::make_shared<Env>();
    env->declare("x", v, false, true);
    return __y_make_ref_keep(env, "x");
}
// a `@x` parameter bound to a reference: a reference into a typed list / dict keeps its element check (and can die), the others alias the target
inline void __y_bind_refparam(const std::shared_ptr<Env> &env, const char *name, const Value &ref, bool locked, int isConst) {
    if (ref.ref && ref.ref->type == ValueType::REFERENCE) { // a reference object keeps knowing when its target dies: the parameter never holds a raw pointer a callee could pass on (`@y`)
        Var v; v.value = ref; v.value.frozen = isConst == 2; v.isLocked = locked; v.isConst = isConst; v.seq = env->seqOf(name);
        if (dynamic_cast<__YVarRef *>(ref.ref.get())) v.alias = ref.get_ptr_safe(); // the variable lives through the call: reads take the pointer, `@y` hands on the reference object
        env->vars[name] = v;
    } else {
        env->setAlias(name, ref.get_ptr_safe(), locked, isConst);
    }
}
// a `@x` parameter whose argument is a plain place
inline void __y_bind_alias(const std::shared_ptr<Env> &env, const char *name, const Value &place, bool locked, int isConst) {
    env->setAlias(name, const_cast<Value *>(&place), locked, isConst);
    env->vars[name].value.frozen = isConst == 2;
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
    env->declare(name, v, locked, isConst || (v.type == ValueType::REFERENCE && v.isConst));
    if (v.type == ValueType::REFERENCE) __y_lookup(env, name).alias = nullptr; // read through the reference object, which can die
}

// `r = @y`: r now refers to y's place (a reference may not point at the place it is stored in)
inline void __y_rebind(Value &slot, const Value &ref) {
    checkRefLoop(ref, &slot, 0, 0);
    bool l = slot.isLocked;
    pointAgain(slot, ref, 0, 0);
    slot.isLocked = l;
}
inline void __y_rebind_env(const std::shared_ptr<Env> &env, const std::string &name, const Value &ref) {
    Var &var = __y_lookup(env, name);
    checkRefLoop(ref, &var.value, 0, 0);
    Env *owner = env.get(); // the variable lives in an enclosing scope: rebind it there, not in this block
    while (owner && !owner->vars.count(name)) owner = owner->parent.get();
    Value slot = var.alias && var.value.type != ValueType::REFERENCE ? Value::Reference(var.alias, nullptr) : var.value; // (its flags say whether the variable or the place it refers to is const)
    slot.frozen = var.value.frozen;
    slot.isConst = var.isConst;
    pointAgain(slot, ref, 0, 0);
    const bool c = slot.isConst, fromPlace = slot.frozen;
    owner->set(name, ref, var.isLocked, c);
    var.alias = nullptr; // no raw alias: a reference must be able to die
    var.value.frozen = fromPlace;
    var.value.fw = slot.fw; // FW_REF_BIGINT stays with the parameter
}
inline Value __y_const(Value v) { v.isConst = true; return v; } // the value a `let const` holds
// `x = v` for a variable declared with a type: the VM's check (and coercion) against the declared spec
inline Value __y_typed(Value v, const std::shared_ptr<TypeSpec> &sp, const char *name) {
    enforceType(v, sp, std::string("'") + name + "'", 0, 0);
    return v;
}
// a plain parameter binds a shallow copy, a `$` parameter a deep one (a reference argument is read through first for `$`)
// shallowCopy(v) of the core, without the call and the copy for a value that has no storage to copy
inline Value __y_sc(Value &&v) {
    switch (v.type) {
    case ValueType::LIST: case ValueType::SET: case ValueType::TUPLE: case ValueType::DICT: case ValueType::VECTOR: case ValueType::STRING: case ValueType::INSTANCE: return shallowCopy(v); // (an object may define __copy__)
    case ValueType::INT: case ValueType::FLOAT: case ValueType::BOOL: case ValueType::NONE: case ValueType::BIGINT: v.isConst = v.isLocked = false; return std::move(v); // OP_SHALLOW_COPY clears the flags of a number
    default: return std::move(v);
    }
}
// the VM's freshConstant: a container loaded as a chunk constant is a fresh deep copy each time
inline Value __y_fresh_const(const Value &c) {
    switch (c.type) {
    case ValueType::LIST: case ValueType::DICT: case ValueType::SET: case ValueType::TUPLE: case ValueType::VECTOR: return deepCopy(c);
    default: return c;
    }
}
// what the VM's binder does with a by-value argument: a shallow copy of whatever has storage (list, set, tuple, dict, vector, string; objects stay shared)
inline void __y_bind_copy(Value &a) { if (a.ref) a = (shallowCopy)(a); }
inline Value __y_nt(Value v) { return v.type == ValueType::NOTYPE ? Value::None() : std::move(v); }
inline Value __y_shallow(Value v, bool constParam = false) {
    if (constParam && isModuleValue(v)) return v; // a module goes to a const parameter as it is
    if (v.type == ValueType::REFERENCE || v.type == ValueType::INSTANCE || v.type == ValueType::CLASS) return v;
    if (!v.ref) return v; // a scalar keeps the const / lock flags of its variable, as the VM's binder leaves it
    // only a value that shallowCopy really copies (string, collections) comes out without the flags: a BigInt, a function ... is passed on as it is
    if (v.type != ValueType::STRING && v.type != ValueType::LIST && v.type != ValueType::SET && v.type != ValueType::TUPLE && v.type != ValueType::DICT && v.type != ValueType::VECTOR) return v;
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
// the value of `name` as a call argument: a variable that is a reference stays one, anything else is read (copied) as usual
inline Value __y_arg_val(const std::shared_ptr<Env>& env, const std::string& name) {
    auto& var = __y_lookup(env, name);
    if (var.alias && !(var.value.type == ValueType::REFERENCE && var.value.ref && var.value.ref->type == ValueType::REFERENCE)) return Value::Reference(var.alias, nullptr);
    if (var.value.type == ValueType::REFERENCE && var.value.get_ptr_safe()) return var.value;
    return env->get(name);
}

inline long long& __y_env_int_ref(const std::shared_ptr<Env>& env, const std::string& name, const char *param = nullptr) {
    auto& var = __y_lookup(env, name);
    Value &t = var.alias ? *var.alias : (var.value.type == ValueType::REFERENCE && var.value.get_ptr_safe()) ? *var.value.get_ptr_safe() : var.value;
    if (param && t.type != ValueType::INT) throw TypeError(std::string("Type mismatch for '") + param + "': expected int(), got " + typeSpecName(t.type), 0, 0);
    return t.iVal;
}
inline double& __y_env_float_ref(const std::shared_ptr<Env>& env, const std::string& name, const char *param = nullptr) {
    auto& var = __y_lookup(env, name);
    Value &t = var.alias ? *var.alias : (var.value.type == ValueType::REFERENCE && var.value.get_ptr_safe()) ? *var.value.get_ptr_safe() : var.value;
    if (param && t.type != ValueType::FLOAT) throw TypeError(std::string("Type mismatch for '") + param + "': expected float(), got " + typeSpecName(t.type), 0, 0);
    return t.fVal;
}
inline bool& __y_env_bool_ref(const std::shared_ptr<Env>& env, const std::string& name, const char *param = nullptr) {
    auto& var = __y_lookup(env, name);
    Value &t = var.alias ? *var.alias : (var.value.type == ValueType::REFERENCE && var.value.get_ptr_safe()) ? *var.value.get_ptr_safe() : var.value;
    if (param && t.type != ValueType::BOOL) throw TypeError(std::string("Type mismatch for '") + param + "': expected bool(), got " + typeSpecName(t.type), 0, 0);
    return t.bVal;
}
inline Value& __y_env_val_ref(const std::shared_ptr<Env>& env, const std::string& name) {
    auto& var = __y_lookup(env, name);
    if (var.alias) return *var.alias;
    if (var.value.type == ValueType::REFERENCE && var.value.get_ptr_safe()) return *var.value.get_ptr_safe();
    if (var.isConst) var.value.isConst = true; // the place is const: a parameter bound to it must see that
    return var.value;
}

// --- Truthiness ---
inline bool __y_is_truthy(bool b) { return b; }
inline bool __y_is_truthy(long long n) { return n != 0; }
inline bool __y_is_truthy(double d) { return d != 0.0; }
inline bool __y_is_truthy(const std::string& s) { return !s.empty(); }
inline bool __y_is_truthy(const Value& v) { return v.type == ValueType::INSTANCE ? __y_obj_truthy(v) : v.isTruthy(); }

// --- Runtime-behaviour helpers: the VM's own rules for what the fast paths do not cover ---
// a native function is called as func(args, line, col) by the VM; keyword arguments are the PAIRED tail
// dict and set literals are built the way OP_BUILD_DICT / OP_BUILD_SET do (source order; a repeated key keeps its first place and takes the last value)
inline Value __y_dict_lit(const std::vector<std::pair<Value, Value>> &kv) {
    auto dict = std::make_shared<DictObject>();
    for (size_t i = 0; i < kv.size(); i++) {
        Value key = kv[i].first;
        if (key.type == ValueType::LIST || key.type == ValueType::SET) {
            key = deepCopy(key);
            key.isConst = true;
        }
        dictSlot(dict->items, key) = kv[i].second;
    }
    return Value::Dict(dict->items);
}
inline Value __y_set_lit(const std::vector<Value> &els) {
    auto set = std::make_shared<SetObject>();
    for (size_t i = 0; i < els.size(); i++) {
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
    constPlace(r, base.isConst);
    return r;
}

// for-each: the streams and the counter of OP_TO_STREAM / OP_UNPACK_DICT / OP_FOR_ITER. The counter lives in the generated loop
// (`skip n` adds to it); next(i) fills `v` with the loop variables of step i, false once any stream is exhausted.
inline bool __y_advance(const Value &stream, long long step, Value &out); // an iterator object (see "Classes and objects")
struct __YLoop {
    std::vector<Value> streams;
    std::vector<Value> v;
    unsigned refMask = 0, constMask = 0;
    bool noCopy = false; // a comprehension binds its variable to the element itself (the VM copies only for a `for` statement)
    bool dictKeys = false; // the first stream holds the keys of a dict
    const RangeObject *rng = nullptr; // `for x in a..b`: one plain range, stepped here without the generic stream code
    __YLoop(const std::vector<Value> &cols, unsigned refs, unsigned consts = 0) : refMask(refs), constMask(consts) {
        for (size_t i = 0; i < cols.size(); i++) {
            if ((refs & (1u << i))) { // `for @v in d` is refused for a dict
                const Value *p = &cols[i];
                while (p->type == ValueType::REFERENCE && p->get_ptr_safe()) p = p->get_ptr_safe();
                if (p->type == ValueType::DICT) throw OwnershipError("Cannot loop over the keys of a dictionary by reference", 0, 0);
            }
            streams.push_back(toStream(cols[i]));
        }
        if (streams.size() == 1 && streams[0].type == ValueType::RANGE && !refs && !consts) rng = static_cast<RangeObject *>(streams[0].ref.get());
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
                if (e.type == ValueType::TUPLE) { // a tuple marks every element const: only `frozen` says an object was const before
                    ks.back().isConst = false;
                    vs.back().isConst = false;
                }
                else if ((x.isConst || x.frozen) && vs.back().type == ValueType::INSTANCE) vs.back().frozen = true;
            }
            if (refs & 2u) throw TypeError("Cannot unpack a " + std::string(typeName(x.type)) + "() into two variables with '@' (only a dict gives references; a list of pairs is a copy)", 0, 0);
        } else if (x.type == ValueType::DICT) {
            auto d = std::static_pointer_cast<DictObject>(x.ref);
            dictKeys = true;
            for (const auto &pair : d->items) {
                ks.push_back(pair.first);
                if (refs & 2u) {
                    Value r = Value::FromExisting(std::make_shared<DictRefObject>(d, pair.first), ValueType::REFERENCE);
                    constPlace(r, x.isConst);
                    vs.push_back(r);
                } else {
                    vs.push_back(pair.second);
                    if (x.isConst && vs.back().type == ValueType::INSTANCE) vs.back().frozen = true; // 27 Dec 2026: an object out of a const dict stays const
                }
            }
            refMask = 0; // the values already are references
        } else {
            throw TypeError("Cannot unpack a " + std::string(typeName(x.type)) + "() into two variables (needs a dict or a list of pairs)", 0, 0);
        }
        streams.push_back(Value::List(ks));
        streams.push_back(Value::List(vs));
    }
    // `for a, b, c in rows`: a list of n-element tuples (OP_UNPACK_STREAMS)
    __YLoop(const Value &x0, size_t n, unsigned consts, std::nullptr_t) : constMask(consts) {
        Value x = x0;
        while (x.type == ValueType::REFERENCE && x.get_ptr_safe()) x = *x.get_ptr_safe();
        if (x.type != ValueType::LIST && x.type != ValueType::TUPLE)
            throw TypeError("Cannot unpack a " + std::string(typeName(x.type)) + "() into " + std::to_string(n) + " loop variables (needs a list of tuples)", 0, 0);
        std::vector<std::vector<Value>> parts(n);
        for (const Value &e : x.type == ValueType::LIST ? static_cast<ListObject *>(x.ref.get())->elements : static_cast<TupleObject *>(x.ref.get())->elements) {
            if (e.type != ValueType::TUPLE && e.type != ValueType::LIST)
                throw TypeError("Cannot unpack " + std::string(typeName(e.type)) + "() into " + std::to_string(n) + " loop variables (expected a tuple)", 0, 0);
            const auto &row = e.type == ValueType::LIST ? static_cast<ListObject *>(e.ref.get())->elements : static_cast<TupleObject *>(e.ref.get())->elements;
            if (row.size() != n)
                throw TypeError("Cannot unpack a " + std::to_string(row.size()) + "-element " + typeName(e.type) + " into " + std::to_string(n) + " loop variables", 0, 0);
            for (size_t k = 0; k < n; k++) {
                parts[k].push_back(row[k]);
                if (e.type == ValueType::TUPLE) parts[k].back().isConst = false;
            }
        }
        for (auto &p : parts) streams.push_back(Value::List(p));
    }
    Value toStream(const Value &c) {
        if (c.type == ValueType::INSTANCE) {
            auto d = tryCastDunder(c, "__traverse__", 0, 0, transpiled_vm.globals, transpiled_vm.methodResolver, transpiled_vm.importResolver);
            if (d.first) {
                ValueType rt = d.second.type; // OP_TO_STREAM's check
                if (rt != ValueType::LIST && rt != ValueType::SET && rt != ValueType::TUPLE && rt != ValueType::STRING && rt != ValueType::VECTOR && rt != ValueType::RANGE && rt != ValueType::INSTANCE)
                    throw TypeError("__traverse__ must return a list, tuple, set, string, vector, range or an iterator object", 0, 0);
                return d.second;
            }
        }
        dictKeys = dictKeys || c.type == ValueType::DICT;
        return transpiled_vm.prepareIterable(c, 0, 0);
    }
    bool next(long long &i) {
        if (i < 0) i = 0; // `skip -n` past the start begins again at the first element
        v.clear();
        if (rng) { // same arithmetic as the RANGE branch below; its items are scalars, which the copy at the end leaves as they are
            double cur = rng->start + (rng->step * i);
            bool in = rng->step > 0 ? (rng->endInclusive ? cur <= rng->end : cur < rng->end) : (rng->endInclusive ? cur >= rng->end : cur > rng->end);
            if (!in) return false;
            v.push_back(rng->isFloat ? Value::Float(cur) : Value::Int((long long)cur));
            return true;
        }
        for (size_t k = 0; k < streams.size(); k++) {
            Value &s = streams[k];
            bool ref = refMask & (1u << k);
            if (ref && (s.type == ValueType::STRING || s.type == ValueType::RANGE || s.type == ValueType::SET))
                throw TypeError(std::string("Cannot loop by reference over a ") + typeName(s.type) + "(): its items are not stored places", 0, 0);
            if (s.type == ValueType::LIST) {
                auto *l = static_cast<ListObject *>(s.ref.get());
                if (i >= (long long)l->elements.size()) return false;
                if (ref) { v.push_back(Value::FromExisting(std::make_shared<ListRefObject>(std::static_pointer_cast<ListObject>(s.ref), (int)i), ValueType::REFERENCE)); constPlace(v.back(), s.isConst || s.frozen); } // the elements of a const list are const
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
                const std::string &str = s.asString();
                if (i >= (long long)str.size()) return false;
                v.push_back(Value::String(std::string(1, str[i])));
            } else if (s.type == ValueType::VECTOR) {
                auto *vec = static_cast<VectorObject *>(s.ref.get());
                if (i >= (long long)vec->elements.size()) return false;
                if (ref) { v.push_back(Value::FromExisting(std::make_shared<VectorRefObject>(s.ref, (int)i), ValueType::REFERENCE)); constPlace(v.back(), s.isConst || s.frozen); }
                else v.push_back(vec->elements[i]);
            } else if (s.type == ValueType::RANGE) {
                auto *r = static_cast<RangeObject *>(s.ref.get());
                double cur = r->start + (r->step * i);
                bool in = r->step > 0 ? (r->endInclusive ? cur <= r->end : cur < r->end) : (r->endInclusive ? cur >= r->end : cur > r->end);
                if (!in) return false;
                v.push_back(r->isFloat ? Value::Float(cur) : Value::Int((long long)cur));
            } else if (s.type == ValueType::INSTANCE) { // an iterator object: one __advance__ call per step (OP_FOR_ITER)
                Value nv;
                if (!__y_advance(s, i, nv)) return false;
                v.push_back(nv);
            } else {
                throw TypeError("Unsupported stream type in iterator", 0, 0);
            }
        }
        if (noCopy && dictKeys) v[0] = dictKeyOut(v[0]); // a comprehension may put the key in its result
        for (size_t k = 0; k < v.size(); k++) { // `for v in l` binds a copy; `@v` aliases
            // 27 Dec 2026: an object out of a const container, or one that was const before, stays const (the name is rebindable: `frozen`); a tuple marks all its elements const, so there only `frozen` counts
            const bool inTuple = k < streams.size() && streams[k].type == ValueType::TUPLE;
            const bool keepConst = v[k].type == ValueType::INSTANCE && ((k < streams.size() && !inTuple && (streams[k].isConst || streams[k].frozen)) || v[k].frozen || (v[k].isConst && !inTuple));
            if (!noCopy && !(refMask & (1u << k)) && v[k].type != ValueType::REFERENCE) {
                v[k] = (shallowCopy)(v[k]);
                v[k].isLocked = false;
                v[k].isConst = false;
            }
            if (keepConst && v[k].type == ValueType::INSTANCE) v[k].frozen = true;
            if (noCopy && (!v[k].ref || v[k].type == ValueType::BIGINT) && v[k].type != ValueType::REFERENCE) v[k].isConst = v[k].isLocked = false; // as OP_FOR_ITER: a number is a value of its own
            if (constMask & (1u << k)) v[k].isConst = true;
        }
        return true;
    }
};

// `skip n` inside a for-each: moves the loop counter, saturating like OP_SKIP_ITER
inline void __y_skip(long long &idx, const Value &amount) {
    if (amount.type == ValueType::BIGINT) throw ValueError("skip amount is too large (it must fit a 64-bit int)", 0, 0);
    if (amount.type != ValueType::INT) throw TypeError("skip amount must be an int, got " + std::string(typeName(amount.type)) + "()", 0, 0);
    long long n = amount.iVal;
    if (n == 0) throw ValueError("skip amount must not be 0", 0, 0);
    if (__builtin_sub_overflow(n, 1LL, &n)) n = LLONG_MIN; // `skip n` ends the round (a `continue` follows) and skips n - 1 more
    if (__builtin_add_overflow(idx, n, &idx)) idx = n > 0 ? LLONG_MAX - 1 : LLONG_MIN;
    else if (idx == LLONG_MAX) idx = LLONG_MAX - 1;
}
// binds a loop variable for one step: a const one (`for @const v`, or a tuple element read by reference) is a fresh const binding
inline void __y_bind_loop(const std::shared_ptr<Env> &env, const char *name, const Value &v) {
    auto it = env->vars.find(name);
    if (it != env->vars.end() && (v.isConst || it->second.isConst)) env->vars.erase(it);
    env->set(name, v, false, v.isConst);
    if (v.type == ValueType::REFERENCE) env->vars[name].alias = nullptr; // no raw pointer: a reference into a list must be able to die
}
// (a, b): a reference cannot be an element of a tuple
inline Value __y_tuple_lit(std::vector<Value> els) {
    for (const auto &e : els)
        if (e.type == ValueType::REFERENCE) throw OwnershipError("Cannot take a reference into a tuple (tuple elements cannot be referenced)", 0, 0);
    for (auto &e : els)
        if (e.type == ValueType::INSTANCE && e.isConst) e.frozen = true; // the tuple marks every element const; `frozen` remembers an object that was const before (27 Dec 2026, as OP_BUILD_TUPLE)
    return Value::Tuple(std::move(els));
}
// xor (0), nxor (1), nand (2), nor (3) of two already evaluated operands
inline Value __y_nandnor(TokenType op, const Value &a, const Value &b);
inline Value __y_logic(int kind, const std::array<Value, 2> &v) {
    if (v[0].type == ValueType::INSTANCE || v[1].type == ValueType::INSTANCE) { // dunders: __xor__, __nand__, ...
        static const TokenType toks[] = {TokenType::XOR, TokenType::NXOR, TokenType::NAND, TokenType::NOR};
        return kind >= 2 ? __y_nandnor(toks[kind], v[0], v[1]) : __y_binop(toks[kind], v[0], v[1]);
    }
    bool a = v[0].isTruthy(), b = v[1].isTruthy();
    switch (kind) {
    case 0: return Value::Bool(a != b);
    case 1: return Value::Bool(a == b);
    case 2: return Value::Bool(!(a && b));
    default: return Value::Bool(!(a || b));
    }
}
// `a ^ b` / `a ^= b`: symmetric difference when a is a set (b must be one), else xor; `a | b` / `a & b` with a set on the left and a non-set right
[[noreturn]] inline void __y_set_bar_fail(const char *op, const Value &r0) {
    const Value &r = r0.type == ValueType::REFERENCE && r0.get_ptr_safe() ? *r0.get_ptr_safe() : r0;
    throw TypeError(std::string("a set ") + op + " needs a set on the right, got " + std::string(typeName(r.type)) + " (use `" + (op[0] == '|' ? "or" : op[0] == '&' ? "and" : "xor") + "` for a logical test)", 0, 0);
}
inline Value __y_set_xor(const std::array<Value, 2> &v) {
    const Value &a0 = v[0], &b0 = v[1];
    const Value &a = a0.type == ValueType::REFERENCE && a0.get_ptr_safe() ? *a0.get_ptr_safe() : a0;
    const Value &b = b0.type == ValueType::REFERENCE && b0.get_ptr_safe() ? *b0.get_ptr_safe() : b0;
    if (a.type == ValueType::SET) {
        if (b.type != ValueType::SET) __y_set_bar_fail("^", b);
        return __y_binop(TokenType::BITWISE_XOR, a, b);
    }
    return __y_logic(0, std::array<Value, 2>{a0, b0});
}
// `a is b`: identity for objects, an instance test for `e is SomeClass`, equal value for scalars (OP_IS)
inline bool __y_is(const Value &a, const Value &b) { return __y_binop(TokenType::IS, a, b).isTruthy(); }
inline Value __y_bitnot(const Value &v0) {
    const Value &v = v0.type == ValueType::REFERENCE && v0.get_ptr_safe() ? *v0.get_ptr_safe() : v0;
    if (v.type == ValueType::INSTANCE) return __y_unop(OpCode::OP_BITWISE_NOT, v); // __bit_not__
    if (v.type == ValueType::INT) return Value::Int(~v.iVal);
    if (v.type == ValueType::BOOL) return Value::Int(~(long long)v.bVal);
    if (v.type == ValueType::BIGINT) return __y_binop(TokenType::MINUS, Value::Int(-1), v);
    throw TypeError("Bitwise NOT requires an integer", 0, 0);
}
// ordering of `<` (0), `<=` (1), `>` (2), `>=` (3) for anything but int/int and float/float, as OP_LT..OP_GTE
inline bool __y_cmp_slow(int mode, const Value &a, const Value &b) {
    requireOrderable(a, b, 0, 0);
    bool r;
    auto less = [](const Value &x, const Value &y) { return orderLess(x, y, transpiled_vm.globals, transpiled_vm.methodResolver, transpiled_vm.importResolver); };
    bool nan = (a.type == ValueType::FLOAT && std::isnan(a.fVal)) || (b.type == ValueType::FLOAT && std::isnan(b.fVal));
    if (setOrder(a, b, mode, r)) return r;
    if (mode == 0) return less(a, b);
    if (mode == 2) return less(b, a);
    if (nan) return false;
    return mode == 1 ? !less(b, a) : !less(a, b);
}

// --- Comparisons ---
// an int against a float: beyond 2**53 the VM compares exactly (the int may not be representable as a double)
inline bool __y_exactish(long long a) { return a > (1LL << 53) || a < -(1LL << 53); }
inline bool __y_lt(long long a, long long b) { return a < b; }
inline bool __y_lt(double a, double b) { return a < b; }
inline bool __y_lt(long long a, double b) { return __y_exactish(a) ? __y_cmp_slow(0, Value::Int(a), Value::Float(b)) : (double)a < b; }
inline bool __y_lt(double a, long long b) { return __y_exactish(b) ? __y_cmp_slow(0, Value::Float(a), Value::Int(b)) : a < (double)b; }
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
inline bool __y_lte(long long a, double b) { return __y_exactish(a) ? __y_cmp_slow(1, Value::Int(a), Value::Float(b)) : (double)a <= b; }
inline bool __y_lte(double a, long long b) { return __y_exactish(b) ? __y_cmp_slow(1, Value::Float(a), Value::Int(b)) : a <= (double)b; }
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
inline bool __y_gt(long long a, double b) { return __y_exactish(a) ? __y_cmp_slow(2, Value::Int(a), Value::Float(b)) : (double)a > b; }
inline bool __y_gt(double a, long long b) { return __y_exactish(b) ? __y_cmp_slow(2, Value::Float(a), Value::Int(b)) : a > (double)b; }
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
inline bool __y_gte(long long a, double b) { return __y_exactish(a) ? __y_cmp_slow(3, Value::Int(a), Value::Float(b)) : (double)a >= b; }
inline bool __y_gte(double a, long long b) { return __y_exactish(b) ? __y_cmp_slow(3, Value::Float(a), Value::Int(b)) : a >= (double)b; }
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
inline bool __y_strict_eq(const Value& a, const Value& b) {
    if (a.type == ValueType::INT && b.type == ValueType::INT) return a.iVal == b.iVal;
    if (a.type == ValueType::INSTANCE || b.type == ValueType::INSTANCE) {
        // an object against a non-object (`n !== None`) without an __identical__ is the plain comparison (false: the types differ); the VM instruction is not needed
        if (a.type == ValueType::INSTANCE && b.type != ValueType::INSTANCE && b.type != ValueType::REFERENCE && __y_no_dunder<0>(a, "__identical__")) return false;
        if (b.type == ValueType::INSTANCE && a.type != ValueType::INSTANCE && a.type != ValueType::REFERENCE && __y_no_dunder<0>(b, "__identical__")) return false;
        return __y_binop(TokenType::STRICT_EQ, a, b).isTruthy(); // __identical__
    }
    return a.strictEquals(b);
}
inline bool __y_strict_eq(long long a, long long b) { return a == b; }
inline bool __y_strict_eq(double a, double b) { return a == b; }
inline bool __y_strict_eq(bool a, bool b) { return a == b; }
inline bool __y_strict_eq(const std::string& a, const std::string& b) { return a == b; }
inline bool __y_strict_eq(const char* a, const std::string& b) { return std::string(a) == b; }
inline bool __y_strict_eq(const std::string& a, const char* b) { return a == std::string(b); }

// A value of another kind than the scalar can still be equal to it: a bigint by its number, a reference by its target, an object through its __identical__
inline bool __y_other_equal(const Value& v, const Value& scalar, bool scalarFirst) {
    if (v.type != ValueType::BIGINT && v.type != ValueType::REFERENCE && v.type != ValueType::INSTANCE) return false;
    return scalarFirst ? __y_strict_eq(scalar, v) : __y_strict_eq(v, scalar);
}
inline bool __y_strict_eq(long long a, const Value& b) { return b.type == ValueType::INT ? b.iVal == a : __y_other_equal(b, Value::Int(a), true); }
inline bool __y_strict_eq(const Value& a, long long b) { return a.type == ValueType::INT ? a.iVal == b : __y_other_equal(a, Value::Int(b), false); }
inline bool __y_strict_eq(int a, const Value& b) { return b.type == ValueType::INT ? b.iVal == (long long)a : __y_other_equal(b, Value::Int(a), true); }
inline bool __y_strict_eq(const Value& a, int b) { return a.type == ValueType::INT ? a.iVal == (long long)b : __y_other_equal(a, Value::Int(b), false); }
inline bool __y_strict_eq(double a, const Value& b) { return b.type == ValueType::FLOAT ? b.fVal == a : __y_other_equal(b, Value::Float(a), true); }
inline bool __y_strict_eq(const Value& a, double b) { return a.type == ValueType::FLOAT ? a.fVal == b : __y_other_equal(a, Value::Float(b), false); }
inline bool __y_strict_eq(bool a, const Value& b) { return b.type == ValueType::BOOL ? b.bVal == a : __y_other_equal(b, Value::Bool(a), true); }
inline bool __y_strict_eq(const Value& a, bool b) { return a.type == ValueType::BOOL ? a.bVal == b : __y_other_equal(a, Value::Bool(b), false); }
inline bool __y_strict_eq(const std::string& a, const Value& b) { return b.type == ValueType::STRING ? b.asString() == a : __y_other_equal(b, Value::String(a), true); }
inline bool __y_strict_eq(const Value& a, const std::string& b) { return a.type == ValueType::STRING ? a.asString() == b : __y_other_equal(a, Value::String(b), false); }
inline bool __y_strict_eq(const char* a, const Value& b) { return b.type == ValueType::STRING ? b.asString() == a : __y_other_equal(b, Value::String(a), true); }
inline bool __y_strict_eq(const Value& a, const char* b) { return a.type == ValueType::STRING ? a.asString() == b : __y_other_equal(a, Value::String(b), false); }

template <typename T1, typename T2>
inline bool __y_strict_eq(const T1& a, const T2& b) {
    if constexpr (std::is_same_v<T1, T2>) return a == b;
    else return false;
}

inline bool __y_strict_neq(const Value &a, const Value &b);
template <typename T1, typename T2>
inline bool __y_strict_neq(const T1& a, const T2& b) {
    if constexpr (std::is_same_v<T1, Value> != std::is_same_v<T2, Value>) {
        bool object;
        if constexpr (std::is_same_v<T1, Value>) object = a.type == ValueType::INSTANCE;
        else object = b.type == ValueType::INSTANCE;
        if (object) return __y_strict_neq(__y_val(a), __y_val(b)); // __distinct__
    }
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
    if (rhs.type == ValueType::VECTOR) {
        for (const auto& item : static_cast<VectorObject*>(rhs.ref.get())->elements)
            if (item.strictEquals(lhs)) return true; // `is in` is `===` (ruling 9, 2026-12-14)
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
    return __y_binop(TokenType::PLUS, a, b);
}

inline Value __y_add(const Value& a, const std::string& b) { return __y_add(a, Value::String(b)); }
inline Value __y_add(const std::string& a, const Value& b) { return __y_add(Value::String(a), b); }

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
    return __y_div(a, Value::Int(b)); // a BigInt quotient is rounded once, exactly (the VM's SLASH)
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
    if (a.isNumber() && b.isNumber() && a.type != ValueType::BIGINT && b.type != ValueType::BIGINT) {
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

inline ValueMap* __y_get_dict_ptr(Value& val) {
    if (val.type == ValueType::REFERENCE && val.get_ptr_safe()) {
        return __y_get_dict_ptr(*val.get_ptr_safe());
    }
    if (val.type == ValueType::DICT) {
        return &static_cast<DictObject*>(val.ref.get())->items;
    }
    return nullptr;
}

inline const ValueMap* __y_get_dict_ptr(const Value& val) {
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
// base[index] as OP_GET_INDEX: an element of a const value is const
inline Value __y_get_index(const Value& base0, const Value& index, int line = 0, int col = 0) {
    if (base0.type == ValueType::LIST && index.type == ValueType::INT) {
        const auto &el = static_cast<ListObject *>(base0.ref.get())->elements;
        long long k = index.iVal < 0 ? index.iVal + (long long)el.size() : index.iVal;
        if (k >= 0 && k < (long long)el.size()) {
            Value e = el[k];
            if (e.type == ValueType::REFERENCE && e.get_ptr_safe() == deadRefTarget()) return Value::NoType(); // a dead reference reads NoType
            if (base0.isConst) e.isConst = true;
            return e;
        }
    }
    if (base0.type == ValueType::DICT && (index.type == ValueType::INT || index.type == ValueType::STRING)) { // a present key: one lookup (a module, a missing key and every error take the general path)
        auto *d = static_cast<DictObject *>(base0.ref.get());
        if (!d->isModule) {
            auto it = d->items.find(index);
            if (it != d->items.end()) { Value e = it->second; if (base0.isConst) e.isConst = true; return e; }
        }
    }
    if (base0.type == ValueType::STRING && index.type == ValueType::INT) { // indexValue copies the whole string for one character; read it in place
        const std::string &str = static_cast<StringObject *>(base0.ref.get())->value;
        long long k = index.iVal < 0 ? index.iVal + (long long)str.size() : index.iVal;
        if (k >= 0 && k < (long long)str.size()) {
            Value e = Value::String(std::string(1, str[k]));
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
    if (base.type == ValueType::INSTANCE) return __y_obj_index(base, index);
    Value r = indexValue(base, index, line, col);
    if (baseConst) r.isConst = true;
    return r;
}
inline Value __y_get_index(const Value& base, long long idx, int line = 0, int col = 0) { return __y_get_index(base, Value::Int(idx), line, col); }
inline Value __y_get_index(const Value& base, const std::string& key, int line = 0, int col = 0) { return __y_get_index(base, Value::String(key), line, col); } // a typed str variable or parameter
inline Value __y_slice(const Value& start, const Value& end, const Value& step) {
    return buildSlice(start, end, step, 0, 0);
}
inline Value __y_range(const Value& start, const Value& end, const Value& step, bool si, bool ei) {
    checkRangeBounds(start, end, step, 0, 0);
    bool isFloat = start.type == ValueType::FLOAT || end.type == ValueType::FLOAT || step.type == ValueType::FLOAT;
    if (step.asFloat() == 0) throw ValueError("range step must not be zero", 0, 0);
    return Value::Range(start.asFloat(), end.asFloat(), step.asFloat(), si, ei, isFloat);
}
// @l[i]: a reference to a list element (negative i counts from the end, as in the VM)

inline long long& __y_ref_int(const Value &r, const char *param) {
    Value *p = r.type == ValueType::REFERENCE ? r.get_ptr_safe() : nullptr;
    if (!p) throw RuntimeError("Null pointer dereference.", 0, 0);
    if (p->type != ValueType::INT) throw TypeError(std::string("Type mismatch for '") + param + "': expected int(), got " + typeSpecName(p->type), 0, 0);
    return p->iVal;
}
inline double& __y_ref_float(const Value &r, const char *param) {
    Value *p = r.type == ValueType::REFERENCE ? r.get_ptr_safe() : nullptr;
    if (!p) throw RuntimeError("Null pointer dereference.", 0, 0);
    if (p->type != ValueType::FLOAT) throw TypeError(std::string("Type mismatch for '") + param + "': expected float(), got " + typeSpecName(p->type), 0, 0);
    return p->fVal;
}
inline bool& __y_ref_bool(const Value &r, const char *param) {
    Value *p = r.type == ValueType::REFERENCE ? r.get_ptr_safe() : nullptr;
    if (!p) throw RuntimeError("Null pointer dereference.", 0, 0);
    if (p->type != ValueType::BOOL) throw TypeError(std::string("Type mismatch for '") + param + "': expected bool(), got " + typeSpecName(p->type), 0, 0);
    return p->bVal;
}
// `return a` of a `-> @T` function where `a` is a C++ Value (or Value&): a reference to that place (a reference stays one)
inline Value __y_ref_of(Value &a) { return a.type == ValueType::REFERENCE ? a : Value::Reference(&a, nullptr); }
// `@base[index]` for a list, vector or dict (OP_REF_INDEX)
inline Value __y_index_ref(Value base, const Value &index0) {
    while (base.type == ValueType::REFERENCE && base.get_ptr_safe()) base = *base.get_ptr_safe();
    Value index = index0;
    while (index.type == ValueType::REFERENCE && index.get_ptr_safe()) index = *index.get_ptr_safe();
    Value r;
    if (base.type == ValueType::LIST || base.type == ValueType::VECTOR) {
        bool isList = base.type == ValueType::LIST;
        if (isList && index.type == ValueType::BIGINT) throw IndexError("List index out of range", 0, 0);
        if (isList && index.type != ValueType::INT) throw TypeError("List index must be an integer", 0, 0);
        long long i = index.asInt();
        long long n = isList ? (long long)static_cast<ListObject *>(base.ref.get())->elements.size() : (long long)static_cast<VectorObject *>(base.ref.get())->elements.size();
        if (i < 0) i += n;
        if (i < 0 || i >= n) throw IndexError(isList ? "List index out of range" : "Vector index out of range", 0, 0);
        if (isList) r = Value::FromExisting(std::make_shared<ListRefObject>(std::static_pointer_cast<ListObject>(base.ref), (int)i), ValueType::REFERENCE);
        else r = Value::FromExisting(std::make_shared<VectorRefObject>(base.ref, (int)i), ValueType::REFERENCE);
    } else if (base.type == ValueType::DICT) {
        auto d = std::static_pointer_cast<DictObject>(base.ref);
        if (d->items.find(index) == d->items.end()) throw KeyError("Cannot take a reference to a missing dictionary key", 0, 0);
        r = Value::FromExisting(std::make_shared<DictRefObject>(d, index), ValueType::REFERENCE);
    } else throw OwnershipError("Cannot take reference of this type (" + typeSpecName(base.type) + " elements cannot be referenced)", 0, 0);
    constPlace(r, base.isConst);
    return r;
}
// `f(xs[i])` for an `@` parameter, written without `@` (OP_REF_INDEX_ARG): a slice, a letter of a text, an element of a tuple or bytes is passed as a value
inline Value __y_index_arg(Value base, const Value &index0) {
    while (base.type == ValueType::REFERENCE && base.get_ptr_safe()) base = *base.get_ptr_safe();
    const Value *index = &index0;
    while (index->type == ValueType::REFERENCE && index->get_ptr_safe()) index = index->get_ptr_safe();
    const ValueType b = base.type, k = index->type;
    if (b == ValueType::TUPLE && k == ValueType::INT) return __y_sc(__y_get_index(base, *index)); // (the function may change its parameter, but not what the tuple holds)
    if (b == ValueType::STRING || b == ValueType::TUPLE || b == ValueType::BYTES || ((b == ValueType::LIST || b == ValueType::VECTOR) && k != ValueType::INT && k != ValueType::BIGINT)) return __y_get_index(base, *index);
    return __y_index_ref(base, *index);
}
// `base[index] = val`, the checks and errors of OP_SET_INDEX (the base may be a reference or a const variable's value)
// `dst = o` for two values that hold no heap object (the common element store): the flags and the 8-byte union, no reference count
inline void __y_assign_scalar(Value &dst, const Value &o) {
    if (!dst.ref && !o.ref) {
        dst.type = o.type; dst.isConst = o.isConst; dst.isLocked = o.isLocked; dst.isAddress = o.isAddress;
        std::memcpy(&dst.iVal, &o.iVal, sizeof(dst.iVal));
    } else
        dst = o;
}
inline void __y_set_index(const Value& base0, const Value& index0, const Value& val) {
    if (!base0.isConst && base0.type == ValueType::LIST && index0.type == ValueType::INT) { // an element of a list, in range: OP_SET_INDEX's checks without the copies
        auto *list = static_cast<ListObject *>(base0.ref.get());
        long long idx = index0.iVal < 0 ? index0.iVal + (long long)list->elements.size() : index0.iVal;
        if (idx >= 0 && idx < (long long)list->elements.size()) {
            if (list->elemSpec) checkElementWrite(base0, val, 0, 0);
            if (val.type == ValueType::REFERENCE) checkRefLoop(val, &list->elements[idx], 0, 0);
            __y_assign_scalar(list->elements[idx], val);
            return;
        }
    }
    if (!base0.isConst && base0.type == ValueType::DICT && (index0.type == ValueType::INT || index0.type == ValueType::STRING)) {
        auto *dict = static_cast<DictObject *>(base0.ref.get());
        if (dict->elemSpec) checkDictWrite(base0, index0, val, 0, 0);
        auto it = dict->items.find(index0);
        if (it != dict->items.end()) {
            if (val.type == ValueType::REFERENCE) checkRefLoop(val, &it->second, 0, 0);
            it->second = val;
        } else {
            Value key0 = index0; // index0 may be the variable itself (count 1): the copy makes a held key look shared
            dictSlot(dict->items, key0) = val;
        }
        return;
    }
    Value base = base0;
    while (base.type == ValueType::REFERENCE && base.get_ptr_safe()) base = *base.get_ptr_safe();
    if (base.type == ValueType::INSTANCE) return __y_obj_set_index(base, index0, val);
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
        if (index.type == ValueType::SLICE) throw TypeError("A dictionary has no slices: index it with one key", 0, 0);
        auto *dict = static_cast<DictObject *>(base.ref.get());
        if (index.type == ValueType::LIST || index.type == ValueType::SET) {
            index = deepCopy(index);
            index.isConst = true;
        }
        checkDictWrite(base, index, val, 0, 0);
        if (auto it = dict->items.find(index); it != dict->items.end()) checkRefLoop(val, &it->second, 0, 0);
        dictSlot(dict->items, index) = val;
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
        throw TypeError("A set has no positions: it does not support indexing or slicing", 0, 0);
    } else if (base.type == ValueType::TUPLE) {
        throw MutationError("Tuple object does not support item assignment", 0, 0);
    } else {
        throw MutationError("Object does not support item assignment", 0, 0);
    }
}
inline void __y_set_index(const Value& base, long long idx, const Value& val) { __y_set_index(base, Value::Int(idx), val); }
inline void __y_set_index(const Value& base, const std::string& key, const Value& val) { __y_set_index(base, Value::String(key), val); }

// --- Dynamic Function Invocation ---
inline Value __y_call(const Value &callee0, const std::vector<Value>& args) {
    Value deref;
    const Value *cp = &callee0;
    if (callee0.type == ValueType::REFERENCE && callee0.get_ptr_safe()) { deref = *callee0.get_ptr_safe(); cp = &deref; }
    const Value &callee = *cp;
    if (callee.type == ValueType::NATIVE_FUNCTION) {
        auto* nf = static_cast<NativeFunctionObject*>(callee.ref.get());
        if (nf->held.size() == 2 && nf->held[0].type == ValueType::INSTANCE && (nf->held[1].type == ValueType::FUNCTION || nf->held[1].type == ValueType::OVERLOAD))
            return __y_call_nested(nf->held[0], nf->held[1], args); // a bound method (`let m = obj.f`): the VM runs it in a nested run with frames of its own
        int pos_count = 0;
        while (pos_count < (int)args.size() && args[pos_count].type != ValueType::PAIRED) pos_count++;
        int kw_count = (int)args.size() - pos_count;
        return nf->func(args, pos_count, kw_count);
    }
    if (callee.type == ValueType::FUNCTION) { // the VM allows one level less for a search that calls its target through a value (ch08/limit counts it): one extra frame for the outermost such call, not per level
        static bool inValueCall = false;
        if (inValueCall) return __y_call_direct(callee, args);
        __YFrame viaValue;
        struct Flag { Flag() { inValueCall = true; } ~Flag() { inValueCall = false; } } flag;
        return __y_call_direct(callee, args);
    }
    if (callee.type == ValueType::OVERLOAD) return __y_call_direct(callee, args);
    if (callee.type == ValueType::CLASS || callee.type == ValueType::INSTANCE)
        return __y_call_vm(callee, args);
    throw NotCallableError("Object is not callable: " + (callee.type == ValueType::NONE ? std::string("None") : std::string(typeName(callee.type)) + "()"), 0, 0);
}

// --- Scope Restoration ---
// the Envs of the calls and blocks that are running: `delete` scrubs the other references to a deleted object from them
inline std::vector<Env*> __y_live_envs;
// A call or block ends: its locals die in the order they were made (the VM pops its stack slots that way; an Env
// would free them in hash order), so the destructors run in that order. Heap objects are listed newest first.
// While an error unwinds towards a try block the VM pops the slots top down: then the newest local dies first. An error that
// no try block can take is not unwound by the VM at all: the survivors die at the end, oldest first (runExitDestructors).
inline int __y_try_depth = 0; // open transpiled try blocks
struct __YTryDepth { __YTryDepth() { __y_try_depth++; } ~__YTryDepth() { __y_try_depth--; } };
inline bool __y_has_destructors = false; // some class has a __destruct__
inline void __y_release_env(Env *e) { // the variables let go of what they hold in the order the VM pops their slots: the last one declared first
    if (!__y_has_destructors || e->vars.size() < 2) return;
    std::vector<Var *> held;
    bool anyDtor = false;
    for (auto &kv : e->vars) {
        Var &v = kv.second;
        if (v.value.type == ValueType::REFERENCE) { // `let r = @obj.f` keeps obj alive: it goes where the VM pops the slot of r
            auto *pr = v.value.ref ? dynamic_cast<PropRefObject *>(v.value.ref.get()) : nullptr;
            if (!pr) continue;
            if (pr->inst && pr->inst->needsDestruct) anyDtor = true;
        } else if (v.alias || !v.value.ref) continue;
        else if (v.value.type == ValueType::INSTANCE && static_cast<InstanceObject *>(v.value.ref.get())->needsDestruct) anyDtor = true;
        held.push_back(&v);
    }
    if (!anyDtor || held.size() < 2) return;
    std::sort(held.begin(), held.end(), [](Var *a, Var *b) { return a->seq > b->seq; });
    for (Var *v : held) v->value = Value::None();
}
// an error no try block can take is not unwound by the VM: the scopes it leaves stay alive and their objects die with the program
inline std::vector<std::shared_ptr<Env>> __y_zombie_envs;
struct __YEnvReg {
    Env *env;
    std::shared_ptr<Env> keep;
    int uncaught = std::uncaught_exceptions(); // more at the destructor: an error is unwinding this scope
    explicit __YEnvReg(const std::shared_ptr<Env>& e) : env(e.get()), keep(e) { __y_live_envs.push_back(env); }
    ~__YEnvReg() {
        bool unwinding = std::uncaught_exceptions() > uncaught;
        if (unwinding && __y_try_depth == 0) __y_zombie_envs.push_back(keep);
        else __y_release_env(env); // ruling 2 (2026-12-14): a call's locals die newest first too
        __y_live_envs.pop_back();
    }
};
// `return @x` in a nested function: x is a local of this very call (one of the scopes made since the call began: __y_live_envs[base..]) unless it is a reference
inline void __y_ret_local(const std::shared_ptr<Env> &env, const char *name, size_t base) {
    for (Env *e = env.get(); e; e = e->parent.get()) {
        auto it = e->vars.find(name);
        if (it == e->vars.end()) continue;
        if (it->second.alias || it->second.value.type == ValueType::REFERENCE) return;
        for (size_t i = base; i < __y_live_envs.size(); i++)
            if (__y_live_envs[i] == e) throw OwnershipError("Cannot return a reference to a local variable", 0, 0);
        return;
    }
}
struct EnvRestorer {
    std::shared_ptr<Env>& current_env;
    std::shared_ptr<Env> previous_env;
    int uncaught = std::uncaught_exceptions();
    EnvRestorer(std::shared_ptr<Env>& ce) : current_env(ce), previous_env(ce) {
        current_env = std::make_shared<Env>();
        current_env->parent = previous_env;
        __y_live_envs.push_back(current_env.get());
    }
    ~EnvRestorer() {
        bool unwinding = std::uncaught_exceptions() > uncaught;
        if (unwinding && __y_try_depth == 0 && __y_has_destructors) __y_zombie_envs.push_back(current_env);
		else __y_release_env(current_env.get()); // a block's slots are popped top down: the newest local dies first (a call's own Env goes newest first too: __YEnvReg, ruling 2 of 2026-12-14)
		__y_live_envs.pop_back();
		current_env = previous_env;
    }
};

// --- Globals & Method Dispatch ---
inline std::shared_ptr<Env> y_transpile_globals = std::make_shared<Env>();
// A by-value list or dict argument of a callee that only reads it (see RoWalk in prepass.cpp): passed as it is, while the built-ins
// the callee calls still are the built-ins (anything else could run code that writes the caller's list). Everything else is copied.
inline std::unordered_map<std::string, std::shared_ptr<HeapObject>> __y_pure_builtins; // `abs`, `length`: taken when the program starts
inline bool __y_scalar(const Value &e) {
    switch (e.type) {
    case ValueType::NOTYPE: case ValueType::NONE: case ValueType::INT: case ValueType::FLOAT:
    case ValueType::STRING: case ValueType::BOOL: case ValueType::BIGINT: return true;
    default: return false;
    }
}
inline bool __y_only_scalars(const Value &v) {
    if (v.type == ValueType::LIST) {
        for (const Value &e : static_cast<ListObject *>(v.ref.get())->elements) if (!__y_scalar(e)) return false;
    } else {
        for (const auto &kv : static_cast<DictObject *>(v.ref.get())->items) if (!__y_scalar(kv.first) || !__y_scalar(kv.second)) return false;
    }
    return true;
}
inline Value __y_shallow_ro(Value v, std::initializer_list<const char *> calls, bool constParam = false) {
    if (v.type == ValueType::LIST || v.type == ValueType::DICT) {
        bool intact = true;
        for (const char *n : calls) {
            auto want = __y_pure_builtins.find(n);
            auto it = y_transpile_globals->vars.find(n);
            if (want == __y_pure_builtins.end() || it == y_transpile_globals->vars.end() || it->second.alias || it->second.value.ref != want->second) { intact = false; break; }
        }
        if (intact && __y_only_scalars(v)) return v; // an element object could run an operator method that writes this list
    }
    return __y_shallow(std::move(v), constParam);
}
inline void __y_check_imports(const char *lib, std::initializer_list<const char *> syms, int line, int col) {
    for (const char *sym : syms)
        if (!y_transpile_globals->exists(sym)) {
            throw InvalidImportError(std::string("Module '") + lib + "' does not export '" + sym + "'", line, col);
        }
}
inline std::shared_ptr<Env> __y_fresh_env() { auto e = std::make_shared<Env>(); e->parent = y_transpile_globals; return e; }

inline bool __y_ret_conv(const Value &v, const char *tname, ValueType want, Value &out) {
    if (v.type == ValueType::BIGINT && want == ValueType::INT) return false; // int() never takes a BigInt
    auto it = y_transpile_globals->vars.find(tname);
    if (it == y_transpile_globals->vars.end() || it->second.value.type != ValueType::NATIVE_FUNCTION) return false;
    std::vector<Value> args;
    if (v.type != ValueType::NONE && v.type != ValueType::NOTYPE) args.push_back(v);
    try { out = static_cast<NativeFunctionObject *>(it->second.value.ref.get())->func(args, 0, 0); } catch (...) { return false; }
    return out.type == want;
}

inline Interpreter *y_transpile_interp = nullptr; // for imports written inside functions
inline void __y_import_scratch(const char *lib, std::initializer_list<const char *> syms, int line, int col) {
    std::vector<std::string> names(syms.begin(), syms.end());
    for (const auto &sym : names)
        if (y_transpile_globals->exists(sym)) {
            auto scratch = std::make_shared<Env>();
            y_transpile_interp->resolveImport(lib, names, scratch);
            if (!scratch->existsLocal(sym)) throw InvalidImportError(std::string("Module '") + lib + "' does not export '" + sym + "'", line, col);
        }
}

inline bool __y_list_functional(const std::string &method, const Value &list, const Value &fn0, Value &result);
// The VM pops the nearest handler before it pops the stack slots of the failed call, so an object that dies there (the
// half-built instance of a constructor that threw) does not see that handler: a Warning from its destructor goes to the
// handlers further out only. Native releases such objects in a catch clause of its own while this hides the innermost try.
struct __YHideTry {
    bool hidden = false;
    CallFrame saved;
    __YHideTry() {
        auto &fr = transpiled_vm.frames;
        if (!fr.empty() && !fr.back().function && !fr.back().handlerStack.empty()) { saved = std::move(fr.back()); fr.pop_back(); hidden = true; }
    }
    ~__YHideTry() { if (hidden) transpiled_vm.frames.push_back(std::move(saved)); }
};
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

std::vector<Value> bindNamedMethodValues(const Value &recv, const std::string &method, const std::vector<Value> &args, int line, int col); // src/vm.cpp
inline Value __y_method_call(const std::string& method, Value obj, std::vector<Value> args, int line = 0, int col = 0) {
    if (obj.type == ValueType::REFERENCE && obj.get_ptr_safe()) { bool c = obj.isConst; obj = *obj.get_ptr_safe(); if (c) obj.isConst = true; } // `let const r = @l`: the reference's const stays
    if (obj.type == ValueType::CLASS) { // a built-in module (Math.Sqrt(...)): its functions are static fields
        auto *cls = static_cast<ClassObject *>(obj.ref.get());
        auto it = cls->staticFields.find(method);
        if (it != cls->staticFields.end() && it->second.type == ValueType::NATIVE_FUNCTION)
            return static_cast<NativeFunctionObject *>(it->second.ref.get())->func(args, 0, 0);
    }
    for (const Value &a : args)
        if (a.type == ValueType::PAIRED && static_cast<PairedObject *>(a.ref.get())->pct) { args = bindNamedMethodValues(obj, method, args, line, col); break; }
    if (obj.type == ValueType::LIST && args.size() == 1 && args[0].type == ValueType::FUNCTION) {
        Value r;
        if (__y_list_functional(method, obj, args[0], r)) return r;
    }
    // the resolver takes AST nodes: wrap the values in stack nodes (nothing to free when the method throws)
    std::optional<ValueExpr> small[4];
    std::vector<ValueExpr> big;
    std::vector<Expr*> exprArgs;
    exprArgs.reserve(args.size());
    if (args.size() <= 4) {
        for (size_t i = 0; i < args.size(); i++) { small[i].emplace(args[i]); exprArgs.push_back(&*small[i]); }
    } else {
        big.reserve(args.size());
        for (auto& arg : args) { big.emplace_back(arg); exprArgs.push_back(&big.back()); }
    }
    ValueExpr dummyObject(obj);
    MethodCallExpr mockAST(&dummyObject, method, exprArgs);
    mockAST.line = line; mockAST.col = col; // the call site: an error of the method names it, as the VM does
    return transpiled_vm.methodResolver(&mockAST);
}

// runs the chunk of an `import` statement (compiled by the transpiler) on the global scope
inline void __y_run_import(Chunk &c) { transpiled_vm.run(c); }

// an `import` inside a function or block: the VM runs the same chunk with a scratch scope as its globals (the module is
// loaded once however often it is imported, and the const rules are the VM's); the caller binds the names it asked for
// into the local scope with __y_bind_import
inline std::shared_ptr<Env> __y_run_import_scoped(Chunk &c) {
    auto scratch = std::make_shared<Env>();
    auto home = transpiled_vm.globals;
    if (!transpiled_vm.homeGlobals) transpiled_vm.homeGlobals = home; // the VM records the globals of its first module load
    transpiled_vm.globals = scratch;
    try { transpiled_vm.run(c); } catch (...) { transpiled_vm.globals = home; throw; }
    transpiled_vm.globals = home;
    return scratch;
}
inline void __y_bind_import(const std::shared_ptr<Env>& scratch, const std::shared_ptr<Env>& env, const char *name) {
    auto it = scratch->vars.find(name);
    if (it == scratch->vars.end()) return;
    env->vars.erase(name); // bound again by the next iteration of a loop body: a const from the last one must not block it
    env->set(name, it->second.value, it->second.isLocked, it->second.isConst);
}
// a named import of a function or a class is const (the VM's OP_DEFINE_VAR does this for the imports it runs)
inline void __y_const_imports(std::initializer_list<const char *> names) {
    for (const char *n : names) {
        auto it = y_transpile_globals->vars.find(n);
        if (it == y_transpile_globals->vars.end()) continue;
        ValueType t = it->second.value.type;
        if (t == ValueType::FUNCTION || t == ValueType::NATIVE_FUNCTION || t == ValueType::OVERLOAD || t == ValueType::CLASS) it->second.isConst = true;
    }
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
    bool refVal = false;          // OP_SET_PROPERTY of a reference (`o.f = @v`): the field gets the reference itself, not the value it points at
    std::unique_ptr<__YOp> refOp; // the same site for that case (made when first needed)
    // per-site answer for the last class seen (like the VM's Chunk::attrCache): valid while cls, the calling class and g_classEpoch are the same
    ClassObject *acCls = nullptr, *acCaller = nullptr;
    uint64_t acEpoch = 0;
    bool acOk = false;     // property read: access allowed; property write: plain field (no const / lock / type rule); invoke: acNm is usable
    void *acNm = nullptr;  // invoke: the __YNative of the method
    bool acHit(ClassObject *k, ClassObject *caller) const { return acCls == k && acCaller == caller && acEpoch == g_classEpoch; }
    void acSet(ClassObject *k, ClassObject *caller, bool ok, void *nm = nullptr) { acCls = k; acCaller = caller; acEpoch = g_classEpoch; acOk = ok; acNm = nm; }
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
            ch->write(op == OpCode::OP_DELETE || (refVal && i == nargs - 1) ? OpCode::OP_REF_LOCAL : OpCode::OP_GET_LOCAL, line, col);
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
        for (int i = 0; i < nargs + 2; i++) ps.push_back({i == 0 ? "self" : i == 1 ? "obj" : "x", (op == OpCode::OP_INC_INDEX || (refVal && i == nargs + 1)) ? CopyMode::REF : CopyMode::SHALLOW /* the binder must not copy the container it updates, nor read through the reference a field is given (`o.f = @v`) */, ValueType::NOTYPE, nullptr, nullptr, false, false, false});
        auto *f = new FunctionObject(ps, ValueType::NOTYPE, {}, false, {}, nullptr, false, ch, false);
        f->name = "<" + (named ? name : OpCodeToString(op)) + ">";
        f->keepArgFlags = true;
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
        const size_t base = vm.stack.size();
        vm.stack.push_back(self);
        vm.stack.push_back(objCls);
        for (size_t i = 0; i < n; i++) vm.stack.push_back(args[i]);
        try { vm.run(caller); }
        catch (...) { __YHideTry hide; vm.stack.resize(base); throw; } // the half-built object of a failed constructor dies as the error leaves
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
    if ((op == TokenType::IS_IN || op == TokenType::IS_NOT_IN) && b.type == ValueType::INSTANCE) { // `x is in obj`: __has__ / __lacks__ in one nested run, as the VM does
        const char *first = op == TokenType::IS_IN ? "__has__" : "__lacks__", *other = op == TokenType::IS_IN ? "__lacks__" : "__has__";
        for (int pass = 0; pass < 2; pass++)
            for (auto *anc : static_cast<InstanceObject *>(b.ref.get())->klass->mro) {
                auto mi = anc->methods.find(pass ? other : first);
                if (mi == anc->methods.end()) continue;
                Value r = __y_call_nested(b, mi->second.func, {a});
                return Value::Bool(pass ? !r.isTruthy() : r.isTruthy());
            }
    }
    Value viaDunder;
    if (__y_via_dunder(*slot, a, &b, viaDunder)) return viaDunder;
    return (*slot)(a, b);
}
inline Value __y_unop(OpCode op, const Value &a) {
    static std::unordered_map<int, __YOp *> ops;
    auto &slot = ops[(int)op];
    if (!slot) slot = new __YOp(op, 1);
    Value viaDunder;
    if (__y_via_dunder(*slot, a, nullptr, viaDunder)) return viaDunder;
    return (*slot)(a);
}
inline bool __y_obj_truthy(const Value &v) {
    // the VM asks __to_bool__ itself (one nested run); asking the instruction as well would nest a second run per level
    auto d = tryCastDunder(v, "__to_bool__", 0, 0, transpiled_vm.globals, transpiled_vm.methodResolver, transpiled_vm.importResolver);
    if (d.first) return d.second.isTruthy();
    return !__y_unop(OpCode::OP_NOT, v).isTruthy();
}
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
// What a call through a function value needs to enter a native body without a nested VM::run (see __y_call): the VM binds the
// arguments in a run that ends at the body's first instruction (the trampoline below records them), the body then runs here.
inline bool __y_has_ref_param(const std::vector<ParamSpec> &ps) { for (auto &p : ps) if (p.mode == CopyMode::REF) return true; return false; }
// strictRet: the declared return spec. The FunctionObject itself carries `spec | None`: the VM's binding run (see __y_enter_direct) returns the trampoline's
// None through OP_RETURN, which must not fail; the real check is made on the body's result (full run: in the trampoline, direct run: __y_finish_return).
struct __YCell { NativeFunc body; FunctionObject *fn = nullptr; bool direct = false, ctor = false; std::shared_ptr<TypeSpec> strictRet; };
struct __YCapture { std::vector<const __YCell *> targets; const __YCell *hit = nullptr; std::vector<Value> args; };
inline __YCapture *__y_capture = nullptr;
inline Value __y_trampoline(const std::shared_ptr<__YCell> &cell) {
    return Value::Native([cell](const std::vector<Value> &a, int l, int c) -> Value {
        __YCapture *cap = __y_capture;
        if (cap && !cap->hit && cell->direct && std::find(cap->targets.begin(), cap->targets.end(), cell.get()) != cap->targets.end()) {
            cap->hit = cell.get();
            cap->args = a;
            // a `@` parameter that was given a plain value is bound by the VM to its own stack slot, which is gone when the body runs here:
            // the body gets the value itself (it binds a by-value argument as an alias of the parameter, as a direct call does)
            for (size_t i = 0; i < cap->args.size() && i < cell->fn->params.size(); i++)
                if (cell->fn->params[i].mode == CopyMode::REF && cap->args[i].type == ValueType::REFERENCE && cap->args[i].ref && dynamic_cast<StackRefObject *>(cap->args[i].ref.get()))
                    cap->args[i] = *cap->args[i].get_ptr_safe();
            return Value::None();
        }
        Value res = cell->body(a, l, c);
        if (cell->strictRet && !cell->ctor) {
            if (res.type == ValueType::NOTYPE) res = Value::None();
            enforceType(res, cell->strictRet, "the return value of '" + cell->fn->name + "'", l, c);
        }
        return res;
    });
}
struct __YNative : FunctionObject {
    NativeFunc body;
    void *direct = nullptr; // a method whose parameters are all plain (untyped, by value): the C++ function (const Value &self, const Value &obj, Value...), callable without a vector
    std::shared_ptr<__YCell> cell;
    using FunctionObject::FunctionObject;
};
// A call through a function value whose target is a transpiled function: the VM binds the arguments (defaults, keywords, `omit`,
// typed and reference parameters, overload choice, all its errors) in a run that stops at the body's first instruction, then the body
// runs here, so a recursion through function values is not limited by the 500 nested VM runs. What the VM's OP_RETURN does to the
// result (return type, default, const) is done by a one-instruction function when the result needs it.
inline Value __y_finish_return(FunctionObject *fn, Value res) {
    if (res.type == ValueType::NOTYPE) res = Value::None();
    if (!fn->returnSpec && fn->defaultRetChunks.empty() && !fn->returnsConst && !fn->returnsRef &&
        (fn->returnType == ValueType::NOTYPE || res.type == fn->returnType))
        return res;
    std::shared_ptr<TypeSpec> strict = fn->returnSpec;
    if (auto *nn = dynamic_cast<__YNative *>(fn); nn && nn->cell && nn->cell->strictRet) strict = nn->cell->strictRet;
    auto *ch = new Chunk();
    const bool ref = res.type == ValueType::REFERENCE; // `return @self.items`: a parameter would take the value it points to
    ch->write(ref ? OpCode::OP_CONSTANT : OpCode::OP_GET_LOCAL, 0, 0); // else an argument, not a constant: a constant list is copied with its elements when it is read
    ch->write(ref ? (uint8_t)ch->addConstant(res) : (uint8_t)0, 0, 0);
    ch->write(OpCode::OP_RETURN, 0, 0);
    std::vector<ParamSpec> ps;
    if (!ref) ps.push_back({"r", CopyMode::SHALLOW, ValueType::NOTYPE, nullptr, nullptr, false, false, false});
    auto done = std::make_shared<FunctionObject>(ps, fn->returnType, std::vector<Expr *>{}, fn->returnsConst, std::vector<Stmt *>{}, nullptr, false, ch, fn->returnsRef);
    done->returnSpec = strict;
    done->name = fn->name;
    done->module = fn->module;
    done->keepArgFlags = true;
    Value fv;
    fv.type = ValueType::FUNCTION;
    fv.ref = done;
    return __y_call_vm(fv, ref ? std::vector<Value>{} : std::vector<Value>{res});
}
// run `viaVm` (a VM call that binds and enters one of `targets`) so that the entered body runs here and not inside the VM's nested run
template <class F> inline Value __y_enter_direct(std::vector<const __YCell *> targets, F &&viaVm) {
    __YCapture cap;
    cap.targets = std::move(targets);
    Value r;
    {
        struct Restore { __YCapture *saved = __y_capture; ~Restore() { __y_capture = saved; } } restore; // (no catch / rethrow: that is slow through 20,000 levels)
        __y_capture = &cap;
        r = viaVm();
    }
    if (!cap.hit) return r; // a cached result, or a target that is not a transpiled function
    __y_stack_check();
    FunctionObject *fn = cap.hit->fn;
    if (cap.hit->ctor) { // the VM's constructor frame already returned the object: the body only fills it in
        cap.hit->body(cap.args, 0, 0);
        return r;
    }
    // a `cached` function: the VM stored the trampoline's None for these arguments when its frame returned; the real result replaces it
    auto forget = [&] { if (cap.args.size() == 1) fn->singleArgCache.erase(cap.args[0]); else fn->cache.erase(cap.args); };
    if (fn->isCached) forget();
    Value res = __y_finish_return(fn, cap.hit->body(cap.args, 0, 0));
    if (fn->isCached) { if (cap.args.size() == 1) fn->singleArgCache[cap.args[0]] = res; else fn->cache[cap.args] = res; }
    return res;
}
inline const __YCell *__y_direct_cell(const Value &v) {
    if (v.type != ValueType::FUNCTION || !v.ref) return nullptr;
    auto *nf = dynamic_cast<__YNative *>(v.ref.get());
    return nf && nf->cell && nf->cell->direct ? nf->cell.get() : nullptr;
}
inline Value __y_call_direct(const Value &callee, const std::vector<Value> &args, __YOp *site) {
    std::vector<const __YCell *> targets;
    if (callee.type == ValueType::OVERLOAD) {
        for (auto &o : static_cast<OverloadObject *>(callee.ref.get())->overloads)
            if (auto *c = __y_direct_cell(o)) targets.push_back(c);
    } else if (auto *c = __y_direct_cell(callee)) targets.push_back(c);
    if (targets.empty()) return __y_call_vm(callee, args, site);
    return __y_enter_direct(std::move(targets), [&] { return __y_call_vm(callee, args, site); });
}

// list.map / select / reject / find / Any_Of / All_Of / None_Of with a function: the resolver runs a VM (and builds a chunk) per element; the same
// loop over a snapshot of the elements, calling the function the way a call through a value does (false: not one of these methods)
inline bool __y_list_functional(const std::string &method, const Value &list, const Value &fn0, Value &result) {
        int kind = method == "map" ? 1 : method == "select" ? 2 : method == "reject" ? 3 : method == "find" ? 4 : method == "Any_Of" ? 5 : method == "All_Of" ? 6 : method == "None_Of" ? 7 : 0;
        if (kind) {
            const Value fn = fn0;
            std::vector<Value> elements = static_cast<ListObject *>(list.ref.get())->elements, out;
            if (kind <= 3) out.reserve(elements.size());
            std::vector<Value> one(1);
            // every call runs inside a VM run of its own, as in the resolver: the VM counts those (500 nested), a recursion through map stops at the same depth
            Value ret;
            // a transpiled function (lambda) with one plain parameter and no return conversion: bind the argument as the VM's binder would and run the body (no second run)
            auto *nm = dynamic_cast<__YNative *>(fn.ref.get());
            const bool plain = nm && nm->cell && nm->cell->direct && !nm->isCached && nm->params.size() == 1 && nm->returnType == ValueType::NOTYPE && !nm->returnSpec && !nm->returnsConst && !nm->returnsRef &&
                               nm->defaultRetChunks.empty() && !nm->params[0].isVariadic && !nm->params[0].isKwargs && !nm->params[0].spec && nm->params[0].mode == CopyMode::SHALLOW && nm->params[0].type == ValueType::NOTYPE;
            Value step = Value::Native([&](const std::vector<Value> &, int, int) -> Value {
                const Value &e = one[0];
                if (plain && e.type != ValueType::PAIRED && e.type != ValueType::OMIT_MARKER) {
                    __y_stack_check();
                    std::vector<Value> full(1, e);
                    __y_bind_copy(full[0]);
                    if (nm->params[0].isConst) full[0].isConst = true;
                    ret = nm->body(full, 0, 0);
                    if (ret.type == ValueType::NOTYPE) ret = Value::None();
                } else
                    ret = __y_call(fn, one);
                return Value::None();
            });
            Chunk ch;
            ch.write(OpCode::OP_CONSTANT, 0, 0);
            ch.write((uint8_t)ch.addConstant(step), 0, 0);
            ch.write(OpCode::OP_CALL, 0, 0);
            ch.write((uint8_t)0, 0, 0);
            ch.write(OpCode::OP_RETURN, 0, 0);
            for (const Value &elem : elements) {
                one[0] = __y_fresh_const(elem); // the VM passes the element as a chunk constant: a container is deep-copied (freshConstant), the binder then shallow-copies
                if (elem.type == ValueType::INSTANCE && (list.isConst || list.frozen)) one[0].frozen = true; // an object of a const list stays const in the callback (ruling of 30 Dec 2026)
                { __YLease lease; lease.vm->run(ch); }
                if (kind == 1) { out.push_back(ret); continue; }
                bool matches = ret.isTruthy();
                switch (kind) {
                case 2: if (matches) out.push_back(elem); break;
                case 3: if (!matches) out.push_back(elem); break;
                case 4: if (matches) { result = elem; return true; } break;
                case 5: if (matches) { result = Value::Bool(true); return true; } break;
                case 6: if (!matches) { result = Value::Bool(false); return true; } break;
                case 7: if (matches) { result = Value::Bool(false); return true; } break;
                }
            }
            switch (kind) {
            case 4: result = Value::None(); return true;
            case 5: result = Value::Bool(false); return true;
            case 6: case 7: result = Value::Bool(true); return true;
            }
            result = Value::List(out);
            return true;
        }
    return false;
}
// An operator on an object runs a dunder in the VM instruction's own run (the VM counts it as one frame, not as a nested run): the VM
// binds the arguments, the body then runs here (as for a call through a function value), so a recursion through `+`, `<`, `[]`, unary `-`,
// ... is limited by the 20,000 frames and not by the 500 nested runs. Only the dunder the instruction would call is a target.
inline bool __y_dunder_names(OpCode op, const char *&l, const char *&r);
inline bool __y_dunder_names(OpCode op, const char *&l, const char *&r) {
    switch (op) {
    case OpCode::OP_ADD: l = "__plus__"; r = "__r_plus__"; return true;
    case OpCode::OP_SUB: l = "__minus__"; r = "__r_minus__"; return true;
    case OpCode::OP_MUL: l = "__times__"; r = "__r_times__"; return true;
    case OpCode::OP_DIV: l = "__divide__"; r = "__r_divide__"; return true;
    case OpCode::OP_FLOOR_DIV: l = "__int_divide__"; r = "__r_int_divide__"; return true;
    case OpCode::OP_MOD: l = "__modulo__"; r = "__r_modulo__"; return true;
    case OpCode::OP_POW: l = "__power__"; r = "__r_power__"; return true;
    case OpCode::OP_BITWISE_AND: l = "__bit_and__"; r = "__r_bit_and__"; return true;
    case OpCode::OP_BITWISE_OR: l = "__bit_or__"; r = "__r_bit_or__"; return true;
    case OpCode::OP_BITWISE_XOR: l = "__bit_xor__"; r = "__r_bit_xor__"; return true;
    case OpCode::OP_BITWISE_SHL: l = "__bit_shl__"; r = "__r_bit_shl__"; return true;
    case OpCode::OP_BITWISE_SHR: l = "__bit_shr__"; r = "__r_bit_shr__"; return true;
    case OpCode::OP_GT: l = "__greater__"; r = "__less__"; return true;
    case OpCode::OP_GTE: l = "__greater_eq__"; r = "__less_eq__"; return true;
    case OpCode::OP_LT: l = "__less__"; r = "__greater__"; return true;
    case OpCode::OP_LTE: l = "__less_eq__"; r = "__greater_eq__"; return true;
    case OpCode::OP_EQ: l = r = "__equals__"; return true;
    case OpCode::OP_NEQ: l = r = "__differs__"; return true;
    case OpCode::OP_STRICT_EQ: l = r = "__identical__"; return true;
    case OpCode::OP_STRICT_NEQ: l = r = "__distinct__"; return true;
    case OpCode::OP_IADD: return __y_dunder_names(OpCode::OP_ADD, l, r);
    case OpCode::OP_ISUB: return __y_dunder_names(OpCode::OP_SUB, l, r);
    case OpCode::OP_IMUL: return __y_dunder_names(OpCode::OP_MUL, l, r);
    case OpCode::OP_IDIV: return __y_dunder_names(OpCode::OP_DIV, l, r);
    case OpCode::OP_GET_INDEX: l = "__at__"; r = nullptr; return true;
    case OpCode::OP_NEGATE: l = "__negative__"; r = nullptr; return true;
    case OpCode::OP_BITWISE_NOT: l = "__invert__"; r = nullptr; return true;
    default: return false;
    }
}
// the nearest method `name` of the object `v0`: found (even when it needs the VM), and the cell of its body (null: not a direct one)
inline bool __y_find_dunder(const Value &v0, const char *name, const __YCell *&cell) {
    const Value &v = (v0.type == ValueType::REFERENCE && v0.get_ptr_safe()) ? *v0.get_ptr_safe() : v0;
    if (v.type != ValueType::INSTANCE) return false;
    for (auto *anc : static_cast<InstanceObject *>(v.ref.get())->klass->mro) {
        auto mi = anc->methods.find(name);
        if (mi == anc->methods.end()) continue;
        cell = __y_direct_cell(mi->second.func);
        return true;
    }
    return false;
}
template <int ID> inline bool __y_no_dunder(const Value &inst, const char *name) {
    static ClassObject *k = nullptr; // the last class seen without it (valid for this g_classEpoch)
    static uint64_t e = 0;
    ClassObject *c = static_cast<InstanceObject *>(inst.ref.get())->klass;
    if (k == c && e == g_classEpoch) return true;
    const __YCell *cell = nullptr;
    if (__y_find_dunder(inst, name, cell)) return false;
    k = c;
    e = g_classEpoch;
    return true;
}
inline bool __y_via_dunder(__YOp &op, const Value &a, const Value *b, Value &out) {
    if (a.type != ValueType::INSTANCE && !(b && b->type == ValueType::INSTANCE)) return false;
    const char *l = nullptr, *r = nullptr;
    if (!__y_dunder_names(op.op, l, r)) return false;
    const __YCell *c = nullptr;
    bool found = a.type == ValueType::INSTANCE && __y_find_dunder(a, l, c);
    if (!found && b && r) found = __y_find_dunder(*b, r, c);
    if (!found || !c) return false;
    out = __y_enter_direct({c}, [&] { return b ? op(a, *b) : op(a); });
    return true;
}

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
    if (obj.type == ValueType::DICT && op.op == OpCode::OP_GET_PROPERTY) { // `module.name`: the op's parameter copy would lose the module link
        auto *d = static_cast<DictObject *>(obj.ref.get());
        Value key = Value::String(op.name);
        if (d->isModule && d->items.count(key)) { d->refreshModule(key); Value r = d->items[key]; if (obj.isConst) r.isConst = true; return r; }
    }
    if (obj.type == ValueType::INSTANCE && op.op == OpCode::OP_GET_PROPERTY && !(op.name[0] == '_' && op.name[1] == '_')) {
        auto *inst = static_cast<InstanceObject *>(obj.ref.get());
        ClassObject *caller = op.owner ? *op.owner : nullptr;
        if (!op.acHit(inst->klass, caller)) op.acSet(inst->klass, caller, __y_field_ok(inst->klass, op.name, caller));
        auto it = op.acOk ? inst->fields.find(op.name) : inst->fields.end();
        if (it != inst->fields.end()) {
            Value r = it->second;
            if (obj.isConst || obj.frozen) r.isConst = true; // a property of a const object is const
            return r;
        }
    }
    return op(obj);
}
inline Value __y_get_super(__YOp &op, const Value &self, const Value &obj) { return op.run(self, __y_any_class(), &obj, 1); } // `obj.__super__` inside a method: the op's frame has the site's class (owner) and its self
inline Value __y_op2(__YOp &op, const Value &a, const Value &b) { return op(a, b); }
inline Value __y_set_prop(__YOp &op, const Value &obj, const Value &val) {
    if (obj.type == ValueType::DICT && obj.isConst && op.op == OpCode::OP_SET_PROPERTY) // the op's parameter copy would drop the const flag
        throw ConstError("Cannot change property '" + op.name + "' of a const object", op.line, op.col);
    if (obj.type == ValueType::INSTANCE && !obj.isConst && !obj.frozen && op.op == OpCode::OP_SET_PROPERTY && op.imm.size() == 1 && !(op.imm[0] & 28) && op.spec.empty() &&
        val.type != ValueType::REFERENCE && !(op.name[0] == '_' && op.name[1] == '_')) { // a plain assignment `o.f = v`
        auto *inst = static_cast<InstanceObject *>(obj.ref.get());
        ClassObject *caller = op.owner ? *op.owner : nullptr;
        if (!op.acHit(inst->klass, caller)) {
            bool plain = !(inst->klass->isErrorClass && (op.name == "code" || op.name == "line" || op.name == "col")) && __y_field_ok(inst->klass, op.name, caller);
            for (auto *c : inst->klass->mro) {
                auto ff = c->fieldFlags.find(op.name);
                if ((ff != c->fieldFlags.end() && ff->second) || c->fieldSpecs.count(op.name)) { plain = false; break; } // const / typed / declared-type fields: the VM checks
            }
            op.acSet(inst->klass, caller, plain);
        }
        if (op.acOk) {
            auto it = inst->fields.find(op.name);
            if (it != inst->fields.end() && !it->second.isLocked) {
                it->second = val;
                return val;
            }
        }
    }
    // `let self.f = v` (a declaration): once the VM has run it for this class and caller, a repeat only stores the value with the declared const / lock flags
    // (the class tables it writes are the same, and g_classEpoch is part of the key)
    if (obj.type == ValueType::INSTANCE && !obj.isConst && !obj.frozen && op.op == OpCode::OP_SET_PROPERTY && op.imm.size() == 1 && (op.imm[0] & 16) && op.spec.empty() &&
        val.type != ValueType::REFERENCE && !(op.name[0] == '_' && op.name[1] == '_')) {
        auto *inst = static_cast<InstanceObject *>(obj.ref.get());
        ClassObject *caller = op.owner ? *op.owner : nullptr;
        if (op.acHit(inst->klass, caller) && op.acOk) {
            Value v = val;
            v.isConst = op.imm[0] & 4;
            v.isLocked = op.imm[0] & 8;
            if (v.type == ValueType::INSTANCE && val.isConst && !(op.imm[0] & 4)) v.frozen = true; // a const object stored by a declaration stays const (27 Dec 2026, as the VM)
            inst->fields[op.name] = v;
            return v;
        }
        op(obj, val);
        op.acSet(inst->klass, caller, true);
        Value v = val; // the op's parameter binder copied a container argument; the VM instruction stores the value itself (a list stays shared)
        v.isConst = op.imm[0] & 4;
        v.isLocked = op.imm[0] & 8;
        if (v.type == ValueType::INSTANCE && val.isConst && !(op.imm[0] & 4)) v.frozen = true;
        inst->fields[op.name] = v;
        return v;
    }
    if (val.type == ValueType::REFERENCE && op.op == OpCode::OP_SET_PROPERTY) {
        if (!op.refOp) { op.refOp.reset(new __YOp(op.op, op.nargs, op.name.c_str(), op.imm, op.line, op.col, op.owner, op.spec.c_str())); op.refOp->refVal = true; }
        return (*op.refOp)(obj, val);
    }
    return op(obj, val);
}
// the exact-fit method call of a plain instance (see __y_invoke); false: take the general path (nothing was changed)
inline bool __y_invoke_fast(__YOp &op, Value &obj, const Value *args, size_t n, Value &out) {
    if (obj.type != ValueType::INSTANCE || op.op != OpCode::OP_INVOKE || n > 255) return false;
        auto *inst = static_cast<InstanceObject *>(obj.ref.get());
        ClassObject *caller = op.owner ? *op.owner : nullptr;
        if (!op.acHit(inst->klass, caller)) { // which method this class gives the site, and whether a call may skip the VM's binder
            __YNative *hit = nullptr;
            for (auto *anc : inst->klass->mro) {
                auto mi = anc->methods.find(op.name);
                if (mi == anc->methods.end()) continue;
                if (!__y_member_ok(mi->second.access, anc, caller) || mi->second.func.type != ValueType::FUNCTION) break;
                auto *nm = dynamic_cast<__YNative *>(mi->second.func.ref.get());
                if (!nm || nm->isCached || nm->returnType != ValueType::NOTYPE || nm->returnSpec || nm->returnsConst) break;
                hit = nm;
                break;
            }
            op.acSet(inst->klass, caller, hit != nullptr, hit);
        }
        if (op.acOk && !inst->fields.count(op.name)) { // (a field of that name hides the method)
            auto *nm = static_cast<__YNative *>(op.acNm);
            if (nm->params.size() == n + 2) {
                bool fits = true;
                for (size_t i = 0; i < n && fits; i++) {
                    const ParamSpec &p = nm->params[i + 2];
                    const Value &a = args[i];
                    fits = !(p.isVariadic || p.isKwargs || p.spec || p.mode != CopyMode::SHALLOW || (p.type != ValueType::NOTYPE && a.type != p.type) || a.type == ValueType::PAIRED || a.type == ValueType::OMIT_MARKER);
                }
                if (fits) {
                    std::vector<Value> full; // self, obj, then the arguments (the binder's work for a parameter that fits as it is)
                    full.reserve(n + 2);
                    Value klassVal = __y_class_value(inst->klass);
                    full.push_back(std::move(obj)); // (obj is the call's own copy of the receiver; `inst` stays alive in full[0])
                    full.push_back(std::move(klassVal));
                    for (size_t i = 0; i < n; i++) {
                        Value a = args[i];
                        __y_bind_copy(a);
                        const ParamSpec &p = nm->params[i + 2];
                        if (p.isConst) a.isConst = true;
                        if (p.type != ValueType::NOTYPE) a.isLocked = true; // a typed parameter is locked to its type
                        full.push_back(std::move(a));
                    }
                    out = nm->body(full, 0, 0);
                    if (out.type == ValueType::NOTYPE) out = Value::None();
                    return true;
                }
            }
        }
    return false;
}
// obj.name(args): objects, classes and super() go to the VM's OP_INVOKE; everything else keeps the built-in method path
inline Value __y_invoke(__YOp &op, Value obj, std::vector<Value> args) {
    const Value &o = (obj.type == ValueType::REFERENCE && obj.get_ptr_safe()) ? *obj.get_ptr_safe() : obj;
    if (o.type == ValueType::DICT && static_cast<DictObject *>(o.ref.get())->isModule) { // `module.f(...)`: a member (function, class) the module's own VM code defined
        auto &members = static_cast<DictObject *>(o.ref.get())->items;
        auto member = members.find(Value::String(op.name));
        if (member != members.end()) { const Value held = member->second; return __y_call(held, args); } // (a function may replace itself while it runs)
    }
    bool viaVm = o.type == ValueType::INSTANCE || o.type == ValueType::SUPER;
    if (o.type == ValueType::CLASS) { // a built-in module (Math.Sqrt(...)): its functions are static fields
        auto *cls = static_cast<ClassObject *>(o.ref.get());
        auto it = cls->staticFields.find(op.name);
        viaVm = !(it != cls->staticFields.end() && it->second.type == ValueType::NATIVE_FUNCTION);
    }
    if (!viaVm) {
        if (o.type == ValueType::LIST && args.size() == 1 && !o.isConst && !obj.isConst && op.name == "append" && !static_cast<ListObject *>(o.ref.get())->elemSpec) { // the resolver's own append
            static_cast<ListObject *>(o.ref.get())->elements.push_back(std::move(args[0]));
            return o;
        }
        return __y_method_call(op.name, obj, std::move(args), op.line, op.col);
    }
    if (args.size() > 255) throw TooManyArgumentsError("Too many arguments", 0, 0);
    { Value out; if (__y_invoke_fast(op, obj, args.data(), args.size(), out)) return out; }
    if (obj.type == ValueType::INSTANCE && op.op == OpCode::OP_INVOKE) { // a method with defaults, keywords, typed parameters...: the VM binds, the body runs here
        auto *inst = static_cast<InstanceObject *>(obj.ref.get());
        if (auto f = inst->fields.find(op.name); f != inst->fields.end()) {
            const Value held = f->second; // the function in a field may replace itself while it runs (`self.f = ...`): the call keeps it
            return op(obj, Value::List(std::move(args)));
        } else
            for (auto *anc : inst->klass->mro) {
                auto mi = anc->methods.find(op.name);
                if (mi == anc->methods.end()) continue;
                if (auto *c = __y_direct_cell(mi->second.func))
                    return __y_enter_direct({c}, [&] { return op(obj, Value::List(std::move(args))); });
                break;
            }
    }
    return op(obj, Value::List(std::move(args)));
}
// the emitted form `obj.m(a, b)`: no argument vector unless the general path needs one
inline Value __y_invoke(__YOp &op, Value obj, std::initializer_list<Value> il) {
    Value out;
    if (__y_invoke_fast(op, obj, il.begin(), il.size(), out)) return out;
    return __y_invoke(op, std::move(obj), std::vector<Value>(il));
}
// Per-site direct call of a method (the site's receiver is a local, nothing else can rebind it during the call): once the general call has shown which class
// and method the site reaches (the same per-site cache as __y_invoke_fast: class, calling class and g_classEpoch), the transpiled body is called without the
// argument vector, the std::function and the receiver copy. A field named like the method still hides it, as in __y_invoke_fast.
struct __YDirect { ClassObject *k = nullptr; uint64_t ep = 0; void *fn = nullptr; Value kv; };
template <int ID> inline __YDirect &__y_dsite() { static __YDirect d; return d; }
inline Value __y_invoke_d(__YOp &op, __YDirect &d, const Value &recv, std::initializer_list<Value> il) {
    if (recv.type == ValueType::INSTANCE && op.op == OpCode::OP_INVOKE) {
        auto *inst = static_cast<InstanceObject *>(recv.ref.get());
        if (inst->klass == d.k && d.ep == g_classEpoch && il.size() <= 4 && !inst->fields.count(op.name)) {
            bool fits = true;
            for (const Value &a : il) fits = fits && a.type != ValueType::PAIRED && a.type != ValueType::OMIT_MARKER;
            if (fits) {
                Value a[4];
                size_t i = 0;
                for (const Value &x : il) { a[i] = x; __y_bind_copy(a[i]); i++; }
                Value out;
                switch (il.size()) {
                case 0: out = ((Value (*)(const Value &, const Value &))d.fn)(recv, d.kv); break;
                case 1: out = ((Value (*)(const Value &, const Value &, Value))d.fn)(recv, d.kv, std::move(a[0])); break;
                case 2: out = ((Value (*)(const Value &, const Value &, Value, Value))d.fn)(recv, d.kv, std::move(a[0]), std::move(a[1])); break;
                case 3: out = ((Value (*)(const Value &, const Value &, Value, Value, Value))d.fn)(recv, d.kv, std::move(a[0]), std::move(a[1]), std::move(a[2])); break;
                default: out = ((Value (*)(const Value &, const Value &, Value, Value, Value, Value))d.fn)(recv, d.kv, std::move(a[0]), std::move(a[1]), std::move(a[2]), std::move(a[3])); break;
                }
                if (out.type == ValueType::NOTYPE) out = Value::None();
                return out;
            }
        }
    }
    Value r = __y_invoke(op, recv, il);
    if (recv.type == ValueType::INSTANCE && op.op == OpCode::OP_INVOKE && il.size() <= 4) { // remember what the general call found
        auto *inst = static_cast<InstanceObject *>(recv.ref.get());
        ClassObject *caller = op.owner ? *op.owner : nullptr;
        if (op.acHit(inst->klass, caller) && op.acOk && op.acNm) {
            auto *nm = static_cast<__YNative *>(op.acNm);
            if (nm->direct && nm->params.size() == il.size() + 2) {
                d.k = inst->klass; d.ep = g_classEpoch; d.fn = nm->direct; d.kv = __y_class_value(inst->klass);
            }
        }
    }
    return r;
}
inline Value __y_super(__YOp &op, const Value &self, const Value &obj) { return op.run(self, obj, nullptr, 0); }
// calling something that is not a plain native function: a class (constructor), a method read off a class, an object with __call__
// D208: no cycle collector in a transpiled program (owner 2026-12-23): a circle of instances lives until the program ends, where the survivors' destructors run.
inline Value __y_call_vm(const Value &callee, const std::vector<Value> &args, __YOp *site) {
    static __YOp anywhere(OpCode::OP_CALL, 2);
    if (args.size() > 255) throw TooManyArgumentsError("Too many arguments", 0, 0);
    // a class with a transpiled constructor, an object with a transpiled __call__: the body runs here, not inside a nested VM run
    const __YCell *c = nullptr;
    if (callee.type == ValueType::CLASS) {
        auto *cls = static_cast<ClassObject *>(callee.ref.get());
        // the constructor of the class, found once per class and g_classEpoch (as the site caches of __YOp): kNm when the plain path below may bind it, kCell for the VM's way
        static ClassObject *kCls = nullptr;
        static uint64_t kEpoch = 0;
        static __YNative *kNm = nullptr;
        static const __YCell *kCell = nullptr;
        if (kCls != cls || kEpoch != g_classEpoch) {
            kNm = nullptr;
            kCell = nullptr;
            for (auto *anc : cls->mro) {
                auto mi = anc->methods.find("__construct__");
                if (mi == anc->methods.end()) continue;
                if (mi->second.access == AccessLevel::PUBLIC && !cls->isErrorClass && !cls->hasFieldInit && !cls->inheritsFieldInit && mi->second.func.type == ValueType::FUNCTION) {
                    auto *nm = dynamic_cast<__YNative *>(mi->second.func.ref.get());
                    if (nm && nm->cell && nm->cell->direct && !nm->isCached) kNm = nm;
                }
                kCell = __y_direct_cell(mi->second.func);
                break;
            }
            kCls = cls;
            kEpoch = g_classEpoch;
        }
        if (__YNative *nm = kNm; nm && nm->params.size() == args.size() + 2) { // as the VM's OP_CALL on a class: the instance, then the constructor
            bool fits = true;
            for (size_t i = 0; i < args.size() && fits; i++) {
                const ParamSpec &p = nm->params[i + 2];
                const Value &a = args[i];
                fits = !(p.isVariadic || p.isKwargs || p.spec || p.mode != CopyMode::SHALLOW || (p.type != ValueType::NOTYPE && a.type != p.type) || a.type == ValueType::PAIRED || a.type == ValueType::OMIT_MARKER);
            }
            if (fits) {
                Value instance = Value::Instance(callee);
                std::vector<Value> full;
                full.reserve(args.size() + 2);
                full.push_back(instance);
                full.push_back(callee);
                for (size_t i = 0; i < args.size(); i++) {
                    Value a = args[i];
                    __y_bind_copy(a);
                    const ParamSpec &p = nm->params[i + 2];
                    if (p.isConst) a.isConst = true;
                    if (p.type != ValueType::NOTYPE) a.isLocked = true;
                    full.push_back(std::move(a));
                }
                try { nm->cell->body(full, 0, 0); }
                catch (...) { __YHideTry hide; full.clear(); instance = Value::None(); throw; } // see __YHideTry
                return instance;
            }
        }
        c = kCell;
    } else if (callee.type == ValueType::INSTANCE) {
        __y_find_dunder(callee, "__call__", c);
    }
    if (c) return __y_enter_direct({c}, [&] { return (site ? *site : anywhere)(Value::List(args), callee); });
    return (site ? *site : anywhere)(Value::List(args), callee);
}

// a call inside a method: same as __y_call, but a class is constructed on behalf of the method's class
inline Value __y_call_in(__YOp &site, Value callee, const std::vector<Value> &args) {
    if (callee.type == ValueType::REFERENCE && callee.get_ptr_safe()) callee = *callee.get_ptr_safe();
    if (callee.type == ValueType::FUNCTION || callee.type == ValueType::OVERLOAD) return __y_call_direct(callee, args, &site);
    if (callee.type == ValueType::CLASS || callee.type == ValueType::INSTANCE)
        return __y_call_vm(callee, args, &site);
    return __y_call(callee, args);
}
// `o.f op= v`: an object on the left runs its in-place dunder (__plus_eq__, ...); anything else is the plain operator
// run a method of an object to completion in one nested VM run (the VM's callMethodNested: bound methods, in-place dunders, __has__, ...)
inline Value __y_call_nested(const Value &self, const Value &func, const std::vector<Value> &args) {
    if (args.size() > 250) throw TooManyArgumentsError("Too many arguments for a bound method", 0, 0);
    struct Depth { long saved = __y_depth; ~Depth() { __y_depth = saved; } } depth; // the nested VM counts frames from its own main frame, not from ours (the native count has no frame for the script)
    __y_depth = 1;
    __YLease lease;
    VM &vm = *lease.vm;
    Chunk ch;
    auto pushConst = [&](const Value &v) { ch.write(OpCode::OP_CONSTANT, 0, 0); ch.write((uint8_t)ch.addConstant(v), 0, 0); };
    pushConst(self);
    pushConst(__y_class_value(static_cast<InstanceObject *>(self.ref.get())->klass));
    for (auto &a : args) pushConst(a);
    pushConst(func);
    ch.write(OpCode::OP_CALL, 0, 0);
    ch.write((uint8_t)(args.size() + 2), 0, 0);
    ch.write(OpCode::OP_RETURN, 0, 0);
    vm.run(ch);
    return vm.stack.empty() ? Value::None() : vm.stack.back();
}
inline Value __y_iop(OpCode inplace, TokenType plain, const Value &a, const Value &b) {
    if (a.type == ValueType::INSTANCE) {
        static std::unordered_map<int, __YOp *> ops;
        auto &slot = ops[(int)inplace];
        if (!slot) slot = new __YOp(inplace, 2);
        const char *eq = nullptr;
        switch (inplace) {
        case OpCode::OP_IADD: eq = "__plus_eq__"; break;
        case OpCode::OP_ISUB: eq = "__minus_eq__"; break;
        case OpCode::OP_IMUL: eq = "__times_eq__"; break;
        case OpCode::OP_IDIV: eq = "__divide_eq__"; break;
        default: break;
        }
        const __YCell *c = nullptr;
        if (eq) {
            for (auto *anc : static_cast<InstanceObject *>(a.ref.get())->klass->mro) {
                auto mi = anc->methods.find(eq);
                if (mi == anc->methods.end()) continue;
                // the VM runs an in-place dunder in a nested run (returning nothing keeps the object); one nested run here too
                Value r = __y_call_nested(a, mi->second.func, {b});
                return (r.type == ValueType::NONE || r.type == ValueType::NOTYPE) ? a : r;
            }
        }
        Value viaDunder;
        if (__y_via_dunder(*slot, a, &b, viaDunder)) return viaDunder;
        return (*slot)(a, b);
    }
    return __y_binop(plain, a, b);
}
inline Value __y_neg(const Value &v) {
    if (v.type == ValueType::INSTANCE) return __y_unop(OpCode::OP_NEGATE, v);
    const Value &d = v.type == ValueType::REFERENCE && v.get_ptr_safe() ? *v.get_ptr_safe() : v;
    switch (d.type) {
    case ValueType::INT: case ValueType::BIGINT: case ValueType::FLOAT: case ValueType::BOOL: case ValueType::VECTOR: case ValueType::INSTANCE: break;
    default: throw TypeError("Unsupported operand type for unary -: " + (d.type == ValueType::NONE ? std::string("None") : std::string(typeName(d.type)) + "()"), 0, 0);
    }
    if (d.type == ValueType::FLOAT) return Value::Float(-d.fVal); // IEEE negation: -(0.0) is -0.0
    return __y_sub(Value::Int(0), v);
}

// `x op= v` on a variable: an object runs its in-place dunder
// int/int and float/float answer directly (the plain operator's own result, overflow into a BigInt included); everything else goes the long way
inline Value __y_iadd(const Value &a, const Value &b) {
    if (a.type == ValueType::INT && b.type == ValueType::INT) { long long r; if (!__builtin_add_overflow(a.iVal, b.iVal, &r)) return Value::Int(r); }
    else if (a.type == ValueType::FLOAT && b.type == ValueType::FLOAT) return Value::Float(a.fVal + b.fVal);
    return __y_iop(OpCode::OP_IADD, TokenType::PLUS, a, b);
}
inline Value __y_isub(const Value &a, const Value &b) {
    if (a.type == ValueType::INT && b.type == ValueType::INT) { long long r; if (!__builtin_sub_overflow(a.iVal, b.iVal, &r)) return Value::Int(r); }
    else if (a.type == ValueType::FLOAT && b.type == ValueType::FLOAT) return Value::Float(a.fVal - b.fVal);
    return __y_iop(OpCode::OP_ISUB, TokenType::MINUS, a, b);
}
inline Value __y_imul(const Value &a, const Value &b) {
    if (a.type == ValueType::INT && b.type == ValueType::INT) { long long r; if (!__builtin_mul_overflow(a.iVal, b.iVal, &r)) return Value::Int(r); }
    else if (a.type == ValueType::FLOAT && b.type == ValueType::FLOAT) return Value::Float(a.fVal * b.fVal);
    return __y_iop(OpCode::OP_IMUL, TokenType::STAR, a, b);
}
inline Value __y_idiv(const Value &a, const Value &b) { return __y_iop(OpCode::OP_IDIV, TokenType::SLASH, a, b); }
// `self.f += v` on an int field: one lookup and the add in place when the sites' caches say the field is plain (the general line otherwise)
inline Value __y_field_iadd(__YOp &opSet, __YOp &opGet, const Value &obj, const Value &rhs) {
    if (obj.type == ValueType::INSTANCE && !obj.isConst && !obj.frozen && rhs.type == ValueType::INT && opSet.op == OpCode::OP_SET_PROPERTY && opGet.op == OpCode::OP_GET_PROPERTY &&
        opSet.imm.size() == 1 && !(opSet.imm[0] & 28) && opSet.spec.empty() && !(opSet.name[0] == '_' && opSet.name[1] == '_') && !(opGet.name[0] == '_' && opGet.name[1] == '_')) {
        auto *inst = static_cast<InstanceObject *>(obj.ref.get());
        ClassObject *caller = opSet.owner ? *opSet.owner : nullptr;
        if (opSet.acHit(inst->klass, caller) && opSet.acOk && opGet.acHit(inst->klass, opGet.owner ? *opGet.owner : nullptr) && opGet.acOk) {
            auto it = inst->fields.find(opGet.name);
            if (it != inst->fields.end()) {
                Value &f = it->second;
                long long r;
                if (f.type == ValueType::INT && !f.isLocked && !f.isConst && !f.isAddress && !__builtin_add_overflow(f.iVal, rhs.iVal, &r)) { f.iVal = r; return Value::None(); }
            }
        }
    }
    return __y_set_prop(opSet, obj, __y_iop(OpCode::OP_IADD, TokenType::PLUS, __y_get_prop(opGet, obj), rhs));
}
// a store into a native typed local (`let s: int`) of a value the transpiler cannot type: the Env path's checks in its order (the declared type,
// then the lock), so the errors are the VM's
inline long long __y_store_int(Value v, const char *n) {
    static const auto sp = parseTypeSpecText("int()");
    enforceType(v, sp, std::string("'") + n + "'", 0, 0);
    if (v.type == ValueType::INT) return v.iVal;
    throw TypeError("Cannot change type of locked variable: it holds int(), got " + typeSpecName(v.type), 0, 0);
}
inline double __y_store_float(Value v, const char *n) {
    static const auto sp = parseTypeSpecText("float()");
    enforceType(v, sp, std::string("'") + n + "'", 0, 0);
    if (v.type == ValueType::FLOAT) return v.fVal;
    throw TypeError("Cannot change type of locked variable: it holds float(), got " + typeSpecName(v.type), 0, 0);
}
inline bool __y_store_bool(Value v, const char *n) {
    static const auto sp = parseTypeSpecText("bool()");
    enforceType(v, sp, std::string("'") + n + "'", 0, 0);
    if (v.type == ValueType::BOOL) return v.bVal;
    throw TypeError("Cannot change type of locked variable: it holds bool(), got " + typeSpecName(v.type), 0, 0);
}
inline long long __y_st_int(const Value &v, const char *n) { return v.type == ValueType::INT ? v.iVal : __y_store_int(v, n); }
inline double __y_st_float(const Value &v, const char *n) { return v.type == ValueType::FLOAT ? v.fVal : __y_store_float(v, n); }
inline bool __y_st_bool(const Value &v, const char *n) { return v.type == ValueType::BOOL ? v.bVal : __y_store_bool(v, n); }
// `s op= v` on such a local: int / int and float / float inline, anything else the VM's arithmetic then the store checks
#define __Y_ST_OPS(NAME, BI, OPC, TOK, FOP) \
    inline long long __y_st_int_##NAME(long long c, const Value &r, const char *n) { long long x; if (r.type == ValueType::INT && !BI(c, r.iVal, &x)) return x; return __y_st_int(__y_iop(OpCode::OPC, TokenType::TOK, Value::Int(c), r), n); } \
    inline double __y_st_float_##NAME(double c, const Value &r, const char *n) { if (r.type == ValueType::FLOAT) return c FOP r.fVal; return __y_st_float(__y_iop(OpCode::OPC, TokenType::TOK, Value::Float(c), r), n); }
__Y_ST_OPS(add, __builtin_add_overflow, OP_IADD, PLUS, +)
__Y_ST_OPS(sub, __builtin_sub_overflow, OP_ISUB, MINUS, -)
__Y_ST_OPS(mul, __builtin_mul_overflow, OP_IMUL, STAR, *)
#undef __Y_ST_OPS
inline Value __y_shallow_copy(const Value &v) {
    if (v.type == ValueType::INSTANCE && v.isConst) { // the object stays const, the variable that takes it can be bound again (OP_SHALLOW_COPY)
        Value o = v;
        o.isConst = false;
        o.frozen = true;
        return __y_no_dunder<2>(o, "__copy__") ? o : __y_shallow_copy(o);
    }
    if (v.type == ValueType::INSTANCE) {
        if (v.ref.use_count() == 1) return v; // nothing else holds this brand-new object: nothing to copy (as OP_SHALLOW_COPY)
        if (__y_no_dunder<2>(v, "__copy__")) return v; // no __copy__: the instruction hands the same object back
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
    if (a.type == ValueType::INSTANCE || b.type == ValueType::INSTANCE) {
        if (a.type == ValueType::INSTANCE && b.type != ValueType::INSTANCE && b.type != ValueType::REFERENCE && __y_no_dunder<1>(a, "__distinct__")) return true; // see __y_strict_eq
        if (b.type == ValueType::INSTANCE && a.type != ValueType::INSTANCE && a.type != ValueType::REFERENCE && __y_no_dunder<1>(b, "__distinct__")) return true;
        return __y_binop(TokenType::STRICT_NEQ, a, b).isTruthy();
    }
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
    Value viaDunder;
    if (__y_via_dunder(op, base, &index, viaDunder)) return viaDunder;
    return op(base, index);
}
inline void __y_obj_set_index(const Value& base, const Value& index, const Value& val) {
    static __YOp op(OpCode::OP_SET_INDEX, 3);
    if (base.type == ValueType::INSTANCE && !base.isConst && !base.frozen) { // __put__ runs in one nested run (the VM's), not one for the instruction and one for the method
        for (auto *anc : static_cast<InstanceObject *>(base.ref.get())->klass->mro) {
            auto mi = anc->methods.find("__put__");
            if (mi == anc->methods.end()) continue;
            if (mi->second.func.type == ValueType::FUNCTION) { __y_call_nested(base, mi->second.func, {index, val}); return; }
            break;
        }
    }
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
inline void __y_check_param(Value &v, ValueType want, const char *name) {
    Value c = v;
    if (!coerceToType(c, want))
        throw TypeError(std::string("Type mismatch for '") + name + "': expected " + typeSpecName(want) + ", got " + typeSpecName(v.type == ValueType::REFERENCE && v.get_ptr_safe() ? v.get_ptr_safe()->type : v.type), 0, 0);
    if (v.type != ValueType::REFERENCE && c.type != ValueType::REFERENCE) v = c; // an int argument of a float parameter arrives as a float
    if (v.type == ValueType::REFERENCE) v.fw = want == ValueType::BIGINT ? FW_REF_BIGINT : 0;
}
inline void __y_check_param(const Value &v, ValueType want, const char *name) { Value c = v; __y_check_param(c, want, name); } // a `const` parameter is held as const Value &: checked, never widened in place
// `*nums: int()` / `**opts: int()`: every element is checked (and widened) as the VM binder does
inline void __y_check_pack(const Value &pack, ValueType want, const char *specText, const char *name) {
    std::shared_ptr<TypeSpec> sp;
    if (*specText) sp = parseTypeSpecText(specText);
    auto one = [&](Value &v) {
        if (sp) enforceType(v, sp, std::string("'") + name + "'", 0, 0);
        else if (!coerceToType(v, want))
            throw TypeError(std::string("Type mismatch for '") + name + "': expected " + typeSpecName(want) + ", got " + typeSpecName(v.type == ValueType::REFERENCE && v.get_ptr_safe() ? v.get_ptr_safe()->type : v.type), 0, 0);
    };
    if (pack.type == ValueType::TUPLE) for (auto &v : static_cast<TupleObject *>(pack.ref.get())->elements) one(v);
    else if (pack.type == ValueType::DICT) for (auto &kv : static_cast<DictObject *>(pack.ref.get())->items) one(kv.second);
}
// `-> Point`: the value a function returns must fit its declared type
inline Value __y_ret_spec(Value v, const char *specText, const char *fn, int line = 0, int col = 0) {
    static std::unordered_map<std::string, std::shared_ptr<TypeSpec>> specs;
    auto &sp = specs[specText];
    if (!sp) sp = parseTypeSpecText(specText);
    try { enforceType(v, sp, std::string("the return value of '") + fn + "'", line, col); } catch (LangError &) { __y_retchk_mark(); throw; }
    return v;
}
// a function declared `-> list` / `-> set` / `-> dict` / `-> tuple` / `-> vector` / `-> range` / `-> bigint`: the VM's OP_RETURN turns the result into that type
// (the constructor of the type, an int into a BigInt) or refuses it
inline Value __y_ret_vt(Value v, int t, const char *fn) {
    const ValueType rt = (ValueType)t;
    if (v.type == rt) return v;
    if (v.type == ValueType::REFERENCE && v.get_ptr_safe() && v.get_ptr_safe()->type == rt) return v;
    if (rt == ValueType::BIGINT && v.type == ValueType::INT) return Value::BigInt(v.asInt());
    const char *name = rt == ValueType::LIST ? "list" : rt == ValueType::SET ? "set" : rt == ValueType::DICT ? "dict" : rt == ValueType::TUPLE ? "tuple" : rt == ValueType::VECTOR ? "vector" : rt == ValueType::RANGE ? "range" : "";
    if (*name && transpiled_vm.globals && transpiled_vm.globals->exists(name)) {
        Value ctor = transpiled_vm.globals->get(name);
        std::vector<Value> args;
        if (v.type != ValueType::NONE && v.type != ValueType::NOTYPE) args.push_back(v);
        try {
            if (ctor.type == ValueType::NATIVE_FUNCTION) return static_cast<NativeFunctionObject *>(ctor.ref.get())->func(args, 0, 0);
            if (ctor.type == ValueType::OVERLOAD)
                for (const auto &o : static_cast<OverloadObject *>(ctor.ref.get())->overloads)
                    if (o.type == ValueType::NATIVE_FUNCTION) {
                        try { return static_cast<NativeFunctionObject *>(o.ref.get())->func(args, 0, 0); } catch (...) {}
                    }
        } catch (...) {}
    }
    if (v.type != ValueType::NONE) __y_retchk_mark(), throw TypeError("Return type mismatch in '" + std::string(fn) + "': expected " + typeSpecName(rt) + ", got " + typeSpecName(v.type), 0, 0);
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
// a Warning that nothing catches is shown and the program goes on (the run loop of the VM does the same with the throw)
inline void __y_pending() {
    if (!g_hot.pendingWarning) return;
    try { transpiled_vm.raisePendingWarning(); }
    catch (LangError &e) {
        if (!isWarningError(e) || warningCaught(e)) throw;
        std::cout.flush();
        renderDiagnostic(std::cerr, toDiagnostic(e, true), "", __y_script_name);
    }
}
template <class F> inline decltype(auto) __y_pend(F &&f) {
    if constexpr (std::is_void_v<decltype(f())>) { f(); __y_pending(); }
    else { decltype(auto) r = f(); __y_pending(); return r; }
}
// after `delete x`: references to x (their ref objects die by generation; a variable that took the pointer as an
// alias is pointed at the dead target)
inline void __y_kill_var(const std::shared_ptr<Env>& env, const std::string& name) {
    Var *cur = &__y_lookup(env, name);
    for (int hops = 0; cur && hops < 64; hops++) { // `delete b` with b = @a deletes a: every variable on the way dies
        Value *target = cur->alias ? cur->alias : &cur->value;
        ++__y_var_gen[cur];
        auto scrub = [&](Env *e) { for (auto &kv : e->vars) if (&kv.second != cur && kv.second.alias == target) kv.second.alias = deadRefTarget(); };
        scrub(y_transpile_globals.get());
        for (Env *e : __y_live_envs) scrub(e);
        Var *next = nullptr;
        if (cur->value.type == ValueType::REFERENCE)
            if (auto *vr = dynamic_cast<__YVarRef *>(cur->value.ref.get()))
                if (auto e = vr->env.lock()) { auto it = e->vars.find(vr->name); if (it != e->vars.end()) next = &it->second; }
        cur = next;
    }
}
[[noreturn]] inline void __y_too_many(const char *name, int takes, int given, int line, int col) {
    throw TooManyArgumentsError("Too many arguments: '" + std::string(name) + "' takes " + std::to_string(takes) + " but " + std::to_string(given) + " were given", line, col);
}
// `define function f` at the top level, as the VM does it: a second definition with other parameters makes an overload
// (the VM chooses among them at each call), with the same parameters it is an error
inline void __y_define_function(const char *name, const Value &val) {
    auto &g = y_transpile_globals;
    if (!g->exists(name)) { g->set(name, val, false, false); return; }
    Value existing = g->get(name);
    if (existing.type != ValueType::FUNCTION && existing.type != ValueType::NATIVE_FUNCTION && existing.type != ValueType::OVERLOAD) { g->set(name, val, false, false); return; }
    auto sameSig = [&](const Value &o) {
        if (o.type != ValueType::FUNCTION) return false;
        auto &a = static_cast<FunctionObject *>(o.ref.get())->params;
        auto &b = static_cast<FunctionObject *>(val.ref.get())->params;
        if (a.size() != b.size()) return false;
        for (size_t k = 0; k < a.size(); k++)
            if (a[k].type != b[k].type || a[k].isVariadic != b[k].isVariadic || a[k].isKwargs != b[k].isKwargs ||
                (a[k].spec ? a[k].spec->str() : "") != (b[k].spec ? b[k].spec->str() : "")) return false;
        return true;
    };
    bool dup = sameSig(existing);
    if (existing.type == ValueType::OVERLOAD)
        for (auto &o : static_cast<OverloadObject *>(existing.ref.get())->overloads) dup = dup || sameSig(o);
    if (dup) throw NameError("Function '" + std::string(name) + "' is already defined with the same parameters", 0, 0);
    if (existing.type == ValueType::OVERLOAD) { static_cast<OverloadObject *>(existing.ref.get())->overloads.push_back(val); return; }
    auto ov = std::make_shared<OverloadObject>(existing);
    ov->overloads.push_back(val);
    Value ovVal;
    ovVal.type = ValueType::OVERLOAD;
    ovVal.ref = ov;
    g->set(name, ovVal, false, false);
}
// a nested function defined a second time in the same function, by another `define function` with the same parameters, is an error (as in the VM);
// the same definition running again (a loop) is not. `site` identifies the definition statement.
inline void __y_nested_dup(Env &env, const char *name, Value &val, const void *site) {
    static std::unordered_map<const HeapObject *, const void *> sites;
    auto sameSig = [](const Value &x, const Value &y) {
        auto &a = static_cast<FunctionObject *>(x.ref.get())->params;
        auto &b = static_cast<FunctionObject *>(y.ref.get())->params;
        if (a.size() != b.size()) return false;
        for (size_t k = 0; k < a.size(); k++)
            if (a[k].type != b[k].type || a[k].isVariadic != b[k].isVariadic || a[k].isKwargs != b[k].isKwargs ||
                (a[k].spec ? a[k].spec->str() : "") != (b[k].spec ? b[k].spec->str() : "")) return false;
        return true;
    };
    auto it = env.vars.find(name);
    if (it != env.vars.end() && val.type == ValueType::FUNCTION &&
        (it->second.value.type == ValueType::FUNCTION || it->second.value.type == ValueType::OVERLOAD)) {
        // the members of what the name holds now; the same definition running again (a loop) replaces its member, another one with the
        // same parameters is an error, one with other parameters makes an overload (as in the VM)
        std::vector<Value> members;
        if (it->second.value.type == ValueType::OVERLOAD) members = static_cast<OverloadObject *>(it->second.value.ref.get())->overloads;
        else members.push_back(it->second.value);
        bool replaced = false;
        for (auto &m : members) {
            auto s = sites.find(m.ref.get());
            if (s != sites.end() && s->second == site) { m = val; replaced = true; break; }
        }
        if (!replaced) {
            for (auto &m : members)
                if (m.type == ValueType::FUNCTION && sameSig(m, val)) throw NameError("Function '" + std::string(name) + "' is already defined with the same parameters", 0, 0);
            members.push_back(val);
        }
        if (members.size() > 1) {
            auto ov = std::make_shared<OverloadObject>(members[0]);
            for (size_t k = 1; k < members.size(); k++) ov->overloads.push_back(members[k]);
            Value ovVal;
            ovVal.type = ValueType::OVERLOAD;
            ovVal.ref = ov;
            if (val.ref) sites[val.ref.get()] = site;
            val = ovVal;
            return;
        }
    }
    if (val.ref) sites[val.ref.get()] = site;
}
// `f(a, *xs, **d)`: the argument list with the spread markers expanded (OP_SPREAD_ARG / OP_SPREAD_EXPAND)
struct __YSpread { int kind; Value v; };
// `%name = value` that was not bound at compile time: a named argument, not a pair (`__kwp` in the VM)
inline Value __y_named(const Value &k, const Value &v) { Value p = Value::Paired({{k, v}}); static_cast<PairedObject *>(p.ref.get())->pct = true; return p; }
inline Value __y_spread_marker(int kind, const Value &v) { Value m = Value::Paired({{Value::String("\x01spread"), Value::Int(kind)}, {Value::String("\x01v"), v}}); return m; }
inline std::vector<Value> __y_spread_args(const std::vector<Value> &in, int line, int col) {
    std::vector<Value> out;
    for (const Value &a : in) {
        if (a.type != ValueType::PAIRED || static_cast<PairedObject *>(a.ref.get())->pairs.size() != 2 || static_cast<PairedObject *>(a.ref.get())->pairs[0].first.type != ValueType::STRING || static_cast<PairedObject *>(a.ref.get())->pairs[0].first.asString() != "\x01spread") { out.push_back(a); continue; }
        auto &pr = static_cast<PairedObject *>(a.ref.get())->pairs;
        int kind = (int)pr[0].second.iVal;
        Value v = pr[1].second;
        const Value *src = &v;
        if (v.type == ValueType::REFERENCE && v.get_ptr_safe()) src = v.get_ptr_safe();
        if (kind == 1) {
            if (src->type == ValueType::LIST) for (auto &x : static_cast<ListObject *>(src->ref.get())->elements) out.push_back(x);
            else if (src->type == ValueType::TUPLE) for (auto &x : static_cast<TupleObject *>(src->ref.get())->elements) out.push_back(x);
            else if (src->type == ValueType::VECTOR) for (auto &x : static_cast<VectorObject *>(src->ref.get())->elements) out.push_back(x);
            else if (src->type == ValueType::SET) for (auto &x : static_cast<SetObject *>(src->ref.get())->elements) out.push_back(x);
            else throw TypeError("Cannot unpack a " + std::string(typeName(src->type)) + "() with '*' in a call", line, col).help("'*' takes a list, tuple, set or vector; to pass keyword arguments from a dict write '**d'");
        } else {
            if (src->type != ValueType::DICT) throw TypeError("Cannot unpack a " + std::string(typeName(src->type)) + "() with '**' in a call", line, col).help("'**' takes a dict whose keys are strings");
            for (auto &kv : static_cast<DictObject *>(src->ref.get())->items) {
                if (kv.first.type != ValueType::STRING) throw TypeError("'**' needs a dict with string keys (got a " + std::string(typeName(kv.first.type)) + "() key)", line, col);
                out.push_back(Value::Paired({{kv.first, kv.second}}));
            }
        }
    }
    if (out.size() > 255) throw TooManyArgumentsError("Too many arguments in a call with '*' / '**' (" + std::to_string(out.size()) + "; the limit is 255)", line, col);
    return out;
}
// `for k, v in x` of a comprehension: a dict's entries or a list of pairs (as OP_UNPACK_DICT)
inline std::vector<std::pair<Value, Value>> __y_pair_items(const Value &x0) {
    Value x = x0;
    while (x.type == ValueType::REFERENCE && x.get_ptr_safe()) x = *x.get_ptr_safe();
    std::vector<std::pair<Value, Value>> out;
    if (x.type == ValueType::DICT) {
        for (auto &kv : static_cast<DictObject *>(x.ref.get())->items) out.push_back({dictKeyOut(kv.first), kv.second}); // the result may hold the key
    } else if (x.type == ValueType::LIST) {
        for (auto &el : static_cast<ListObject *>(x.ref.get())->elements) {
            const std::vector<Value> *pr = el.type == ValueType::LIST ? &static_cast<ListObject *>(el.ref.get())->elements : el.type == ValueType::TUPLE ? &static_cast<TupleObject *>(el.ref.get())->elements : nullptr;
            if (!pr) throw TypeError("Cannot unpack " + std::string(typeName(el.type)) + "() into two variables (expected pairs)", 0, 0);
            if (pr->size() != 2) throw TypeError("Cannot unpack a " + std::to_string(pr->size()) + "-element pair into two variables", 0, 0);
            out.push_back({(*pr)[0], (*pr)[1]});
            for (Value *e : {&out.back().first, &out.back().second}) {
                if (e->type == ValueType::INSTANCE) { if (el.type == ValueType::TUPLE) e->isConst = false; if (x.isConst || x.frozen) e->frozen = true; } // `frozen`: the object is const, not only its place in the tuple
                else if (!e->ref || e->type == ValueType::BIGINT) e->isConst = false;
            }
        }
    } else {
        throw TypeError("Cannot unpack a " + std::string(typeName(x.type)) + "() into two variables (needs a dict or a list of pairs)", 0, 0);
    }
    return out;
}
// the message of an assignment to a const variable: a const bound with `@` says "reference"
inline std::string __y_const_msg(const std::shared_ptr<Env> &env, const char *name, const char *plain) {
    for (Env *e = env.get(); e; e = e->parent.get()) {
        auto it = e->vars.find(name);
        if (it != e->vars.end() && (it->second.alias || it->second.value.type == ValueType::REFERENCE))
            return std::string("Cannot assign to const reference") + (strchr(plain, '\'') ? strchr(plain, '\'') - 1 : ""); // (a global names itself)
        if (it != e->vars.end()) return plain;
    }
    return plain;
}
[[noreturn]] inline void __y_bad_kw(const char *fn, const char *kw, int twice, int line, int col) { // 0 unknown, 1 given by position too, 2 repeated keyword
    if (twice == 2) throw TooManyArgumentsError("Argument '" + std::string(kw) + "' given twice", line, col);
    if (twice) throw TooManyArgumentsError("Argument '" + std::string(kw) + "' given twice (by position and by keyword)", line, col);
    throw UnknownArgumentError("Unknown keyword argument '" + std::string(kw) + "' for '" + fn + "'", line, col);
}
// `let a, b = v` / `a, b = v`: one tuple or list unpacked into n variables (OP_UNPACK_N)
inline std::vector<Value> __y_unpack(Value v, size_t n, int line, int col) {
    const bool wasConst = v.isConst || v.frozen;
    while (v.type == ValueType::REFERENCE && v.get_ptr_safe()) v = *v.get_ptr_safe();
    std::vector<Value> *elems = v.type == ValueType::LIST ? &static_cast<ListObject *>(v.ref.get())->elements
                                    : v.type == ValueType::TUPLE ? &static_cast<TupleObject *>(v.ref.get())->elements : nullptr;
    if (!elems) throw TypeError("Cannot unpack " + std::string(typeName(v.type)) + " into " + std::to_string(n) + " variables: expected a tuple or list", line, col);
    if (elems->size() != n) throw ValueError("Cannot unpack " + std::to_string(elems->size()) + " values into " + std::to_string(n) + " variables", line, col);
    std::vector<Value> out = v.ref.use_count() == 1 ? std::move(*elems) : *elems; // (nothing else holds `v`: its elements move out)
    const bool whole = (wasConst || v.isConst || v.frozen) && v.type != ValueType::TUPLE;
    for (auto &e : out) {
        const bool keep = e.type == ValueType::INSTANCE && (whole || e.frozen || (e.isConst && v.type != ValueType::TUPLE));
        e.isConst = false; // a tuple's elements are const; the new variables are not
        if (keep) e.frozen = true; // ... but an object that was const stays so (27 Dec 2026)
        if (e.ref && e.ref.use_count() > 1 && e.type != ValueType::CLASS && e.type != ValueType::REFERENCE) e = __y_shallow_copy(e); // copies like `let a = xs[0]` (30 Dec 2026)
    }
    return out;
}
// `delete x`: the object's __destruct__ runs now and every other reference to it reads NoType. The VM scrubs the
// references it can reach (globals, its stacks); the Envs of running calls and blocks are reached here.
inline void __y_delete(__YOp &del, const Value &ref) {
    Value target = ref;
    while (target.type == ValueType::REFERENCE && target.get_ptr_safe()) target = *target.get_ptr_safe();
    del(ref);
    if (target.type == ValueType::INSTANCE && target.ref.use_count() > 1) {
        g_hot.gcKillTarget = target.ref.get();
        transpiled_vm.markEnv(y_transpile_globals.get());
        for (Env *e : __y_live_envs) transpiled_vm.markEnv(e);
        g_hot.gcKillTarget = nullptr;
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
// Raw: the callee provably never lets the reference escape (see EscWalk in prepass.cpp), so a plain local goes as the raw pointer, as before the reference follow-up
template <bool Raw = false>
inline Value &__y_hooked_ref(const std::shared_ptr<Env> &env, const std::string &name) {
    Value &v = __y_env_val_ref(env, name);
    { // x is itself a `@x` parameter bound to a reference object (it also keeps a raw pointer for reads): hand the reference object on, so what the callee stores dies with the caller's variable
        auto &pv = __y_lookup(env, name);
        auto *own = pv.alias && pv.value.type == ValueType::REFERENCE && pv.value.ref ? dynamic_cast<__YVarRef *>(pv.value.ref.get()) : nullptr;
        const bool constRef = pv.isConst && pv.value.type == ValueType::REFERENCE; // the place itself does not say that it lies in a const
        if (constRef || (own && (!Raw || own->declared))) {
            static std::deque<Value> keepPass;
            keepPass.push_back(pv.value);
            keepPass.back().isConst |= constRef;
            if (keepPass.size() > 64) keepPass.pop_front();
            return keepPass.back();
        }
    }
    if (v.type == ValueType::REFERENCE) { // x is a reference to a place that itself holds a reference: the callee gets x's own reference, so its writes replace that place (the VM)
        auto &var = __y_lookup(env, name);
        if (!var.alias && var.value.type == ValueType::REFERENCE && var.value.ref) {
            static std::deque<Value> keepRef;
            keepRef.push_back(var.value);
            if (keepRef.size() > 64) keepRef.pop_front();
            return keepRef.back();
        }
    }
    Value h;
    if (__y_ref_hook(v, h)) {
        static std::deque<Value> keep; // the callee only needs it during the call
        keep.push_back(h);
        if (keep.size() > 64) keep.pop_front();
        return keep.back();
    }
    if (!Raw) {   // a variable of a scope that can end (not a global, not itself a reference): the callee gets a reference object, so a `@y` it stores dies with the variable
        Env *owner = env.get();
        while (owner && !owner->vars.count(name)) owner = owner->parent.get();
        if (owner && owner != y_transpile_globals.get()) {
            Var &var = owner->vars.at(name);
            if (!var.alias && var.value.type != ValueType::REFERENCE) {
                static std::deque<Value> keepVar;
                keepVar.push_back(__y_make_ref(env, name));
                if (keepVar.size() > 64) keepVar.pop_front();
                return keepVar.back();
            }
        }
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
inline ParamSpec __y_param(const char *name, CopyMode mode, ValueType type, bool isConst, bool isVariadic, bool isKwargs, std::function<Value(const std::vector<Value> &)> dflt = nullptr, const char *spec = "", int prior = 0, unsigned refMask = 0) {
    ParamSpec p{name, mode, type, nullptr, nullptr, isConst, isVariadic, isKwargs};
    if (*spec) p.spec = parseTypeSpecText(spec);
    if (dflt) { // the default is evaluated by the VM at each call that omits it: a chunk that calls the C++ expression
        auto *ch = new Chunk();
        for (int k = 0; k < prior; k++) { ch->write((refMask >> k) & 1 ? OpCode::OP_REF_LOCAL : OpCode::OP_GET_LOCAL, 0, 0); ch->write((uint8_t)k, 0, 0); } // the earlier parameters
        ch->write(OpCode::OP_CONSTANT, 0, 0);
        ch->write((uint8_t)ch->addConstant(Value::Native([dflt](const std::vector<Value> &a, int, int) { return dflt(a); })), 0, 0);
        ch->write(OpCode::OP_CALL, 0, 0);
        ch->write((uint8_t)prior, 0, 0);
        ch->write(OpCode::OP_RETURN, 0, 0);
        p.defaultChunk = ch;
        static VarExpr marker("<default>"); // the VM's overload matching asks only `defaultValue != nullptr` (is the parameter optional)
        p.defaultValue = &marker;
    }
    return p;
}
// a default value sees the parameters before it (the VM's `prior`) as locals of its own scope
inline std::shared_ptr<Env> __y_dflt_env(const std::shared_ptr<Env> &base, std::initializer_list<const char *> names, const std::vector<Value> &prior) {
    auto env = std::make_shared<Env>();
    env->parent = base;
    size_t i = 0;
    for (const char *n : names) { if (i < prior.size()) __y_let(env, n, prior[i], false, false); i++; }
    return env;
}
// the FunctionObject of a top-level function used as a value (typeof, printing, keyword calls through a variable)
inline Value __y_func(const char *name, std::vector<ParamSpec> params, ValueType rt, bool retConst, bool retRef, bool cached, const char *retSpec, NativeFunc body) {
    auto *ch = new Chunk();
    for (size_t i = 0; i < params.size(); i++) {
        ch->write(params[i].mode == CopyMode::REF ? OpCode::OP_REF_LOCAL : OpCode::OP_GET_LOCAL, 0, 0);
        ch->write((uint8_t)i, 0, 0);
    }
    auto cell = std::make_shared<__YCell>();
    cell->body = body;
    cell->direct = true;
    ch->write(OpCode::OP_CONSTANT, 0, 0);
    ch->write((uint8_t)ch->addConstant(__y_trampoline(cell)), 0, 0);
    ch->write(OpCode::OP_CALL, 0, 0);
    ch->write((uint8_t)params.size(), 0, 0);
    ch->write(OpCode::OP_RETURN, 0, 0);
    auto *f = new __YNative(params, rt, {}, retConst, {}, nullptr, cached, ch, retRef);
    f->body = body;
    f->cell = cell;
    cell->fn = f;
    if (*retSpec) {
        cell->strictRet = parseTypeSpecText(retSpec);
        f->returnSpec = parseTypeSpecText((std::string(retSpec) + " | None").c_str());
    }
    f->name = name;
    Value v;
    v.type = ValueType::FUNCTION;
    v.ref = std::shared_ptr<HeapObject>(f);
    return v;
}
// the FunctionObject of a method: parameters (self and obj first), and a chunk that hands the bound parameters to `body`
inline Value __y_method(const char *name, std::vector<ParamSpec> params, ValueType rt, bool retConst, bool retRef, bool cached, const char *retSpec, NativeFunc body, void *direct = nullptr, bool usesSelf = false) {
    std::vector<ParamSpec> all;
    all.push_back({"self", CopyMode::SHALLOW, ValueType::NOTYPE, nullptr, nullptr, false, false, false});
    all.push_back({"obj", CopyMode::SHALLOW, ValueType::NOTYPE, nullptr, nullptr, false, false, false});
    for (auto &p : params) all.push_back(p);
    auto *ch = new Chunk();
    for (size_t i = 0; i < all.size(); i++) {
        ch->write(all[i].mode == CopyMode::REF ? OpCode::OP_REF_LOCAL : OpCode::OP_GET_LOCAL, 0, 0);
        ch->write((uint8_t)i, 0, 0);
    }
    auto cell = std::make_shared<__YCell>();
    cell->body = body;
    cell->direct = true;
    cell->ctor = std::string(name) == "__construct__";
    ch->write(OpCode::OP_CONSTANT, 0, 0);
    ch->write((uint8_t)ch->addConstant(__y_trampoline(cell)), 0, 0);
    ch->write(OpCode::OP_CALL, 0, 0);
    ch->write((uint8_t)all.size(), 0, 0);
    ch->write(OpCode::OP_RETURN, 0, 0);
    auto *f = new __YNative(all, rt, {}, retConst, {}, nullptr, cached, ch, retRef);
    f->body = body;
    f->direct = direct;
    f->usesSelf = usesSelf;
    f->cell = cell;
    cell->fn = f;
    if (*retSpec) {
        cell->strictRet = parseTypeSpecText(retSpec);
        f->returnSpec = parseTypeSpecText((std::string(retSpec) + " | None").c_str());
    }
    f->name = name;
    Value v;
    v.type = ValueType::FUNCTION;
    v.ref = std::shared_ptr<HeapObject>(f);
    return v;
}

// --- Performance helpers (round 2, package perf) ---
// `let x: int` store that overflows: the Env path's error text (a plain `:=` lock uses __y_int_overflow)
[[noreturn]] inline void __y_int_overflow_n(const char *name) {
    if (name[0] == '^') __y_ret_mismatch(name, "int()", "bigint()");
    throw __YCkErr(std::string("Type mismatch for '") + name + "': expected int(), got bigint()"); }
inline long long __y_to_int_n(const Value &v0, const char *n) { // a checked store / return of an ordered int expression: a BigInt result is the store's error
    const Value &v = v0.type == ValueType::REFERENCE && v0.get_ptr_safe() ? *v0.get_ptr_safe() : v0;
    if (v.type == ValueType::BIGINT) __y_int_overflow_n(n);
    return __y_to_int(v0);
}
inline long long __y_ckn_add(long long a, long long b, const char *n) { long long r; if (__builtin_add_overflow(a, b, &r)) __y_int_overflow_n(n); return r; }
inline long long __y_ckn_sub(long long a, long long b, const char *n) { long long r; if (__builtin_sub_overflow(a, b, &r)) __y_int_overflow_n(n); return r; }
inline long long __y_ckn_mul(long long a, long long b, const char *n) { long long r; if (__builtin_mul_overflow(a, b, &r)) __y_int_overflow_n(n); return r; }
// operands of + - * inside a checked int store: exact in 128 bits (the VM's BigInt), narrowed and checked by the outermost operator
inline y_i128 __y_w_add(y_i128 a, y_i128 b, const char *n = nullptr) { y_i128 r; if (__builtin_add_overflow(a, b, &r)) { if (n) __y_int_overflow_n(n); __y_int_overflow(); } return r; }
inline y_i128 __y_w_sub(y_i128 a, y_i128 b, const char *n = nullptr) { y_i128 r; if (__builtin_sub_overflow(a, b, &r)) { if (n) __y_int_overflow_n(n); __y_int_overflow(); } return r; }
inline y_i128 __y_w_mul(y_i128 a, y_i128 b, const char *n = nullptr) { y_i128 r; if (__builtin_mul_overflow(a, b, &r)) { if (n) __y_int_overflow_n(n); __y_int_overflow(); } return r; }
inline long long __y_wf_fit(y_i128 r, const char *n) { if (r > (y_i128)LLONG_MAX || r < (y_i128)LLONG_MIN) { if (n) __y_int_overflow_n(n); __y_int_overflow(); } return (long long)r; }
inline long long __y_wf_add(y_i128 a, y_i128 b, const char *n) { return __y_wf_fit(__y_w_add(a, b, n), n); }
inline long long __y_wf_sub(y_i128 a, y_i128 b, const char *n) { return __y_wf_fit(__y_w_sub(a, b, n), n); }
inline long long __y_wf_mul(y_i128 a, y_i128 b, const char *n) { return __y_wf_fit(__y_w_mul(a, b, n), n); }
// `for i in range(a, b, c)` on native ints: the builtin's argument checks, then step i of the loop (start + step * i, as the VM's range stream computes it)
inline void __y_range_check(long long a, long long b, long long c) {
    checkRangeBounds(Value::Int(a), Value::Int(b), Value::Int(c), 0, 0);
    if (c == 0) throw ValueError("range() step must not be zero", 0, 0);
}
inline long long __y_range_count(long long start, long long step, long long end) { // the number of elements of range(start, end, step) (an upper bound is enough: it only sizes a reservation)
    if (step > 0 ? start >= end : start <= end) return 0;
    y_i128 n = ((y_i128)end - start + (step > 0 ? step - 1 : step + 1)) / step;
    return n > (y_i128)(1LL << 40) ? (1LL << 40) : (long long)n;
}
inline bool __y_range_at(long long start, long long step, long long i, long long end, long long &cur) {
    long long m;
    if (__builtin_mul_overflow(step, i, &m) || __builtin_add_overflow(start, m, &cur)) return false; // far past any bound (limit 2**53)
    return step > 0 ? cur < end : cur > end;
}
// `for i in range(a, b, c)` with bounds of any type: the arguments are values (evaluated once, in order). When every one is a plain int
// and `range` still is the built-in, the loop runs on long long like the native-bound loop; otherwise the loop walks what the call returns.
inline std::shared_ptr<HeapObject> __y_range_builtin; // the built-in `range`, taken when the program starts
struct __YRangeLoop {
    bool nat = false;
    long long s = 0, e = 0, t = 1;
    std::unique_ptr<__YLoop> gen;
    __YRangeLoop(__YSite &site, const std::shared_ptr<Env> &env, const std::vector<Value> &args) {
        bool ints = args.size() >= 1 && args.size() <= 3;
        for (const Value &a : args) ints = ints && a.type == ValueType::INT;
        Value fn = __y_get_site(site, env, "range");
        if (ints && fn.type == ValueType::NATIVE_FUNCTION && fn.ref == __y_range_builtin) {
            if (args.size() == 1) e = args[0].iVal;
            else { s = args[0].iVal; e = args[1].iVal; if (args.size() == 3) t = args[2].iVal; }
            __y_range_check(s, e, t);
            nat = true;
        } else {
            gen = std::make_unique<__YLoop>(std::vector<Value>{__y_call(fn, args)}, 0u, 0u);
        }
    }
    // step i of the loop (the body may move i with `skip`)
    bool next(long long &i, Value &out) {
        if (!nat) {
            if (!gen->next(i)) return false;
            out = gen->v[0];
            return true;
        }
        if (i < 0) i = 0; // `skip -n` past the start begins again
        long long cur;
        if (!__y_range_at(s, t, i, e, cur)) return false;
        out = Value::Int(cur);
        return true;
    }
};
// `length(x)` of the built-in on a plain container: the size; objects, references and every error take the built-in itself
inline long long __y_length_ll(const Value &v) {
    switch (v.type) {
    case ValueType::LIST: return (long long)static_cast<ListObject *>(v.ref.get())->elements.size();
    case ValueType::STRING: return (long long)static_cast<StringObject *>(v.ref.get())->value.size();
    case ValueType::DICT: return (long long)static_cast<DictObject *>(v.ref.get())->items.size();
    case ValueType::TUPLE: return (long long)static_cast<TupleObject *>(v.ref.get())->elements.size();
    case ValueType::SET: return (long long)static_cast<SetObject *>(v.ref.get())->elements.size();
    case ValueType::VECTOR: return (long long)static_cast<VectorObject *>(v.ref.get())->elements.size();
    default: break;
    }
    return __y_call(__y_get(y_transpile_globals, "length"), {v}).iVal; // the built-in always answers with an int (or throws)
}
// `x++;` / `x--;` as a statement on a local kept as a Value: a plain int steps in place
inline void __y_inc_local(Value &var) {
    if (var.type == ValueType::INT && !var.isConst && !var.isAddress && var.iVal != LLONG_MAX) { ++var.iVal; return; }
    Value tmp = __y_inc_stmt(__y_rd(var)); __y_assign_local(var, tmp);
}
inline void __y_dec_local(Value &var) {
    if (var.type == ValueType::INT && !var.isConst && !var.isAddress && var.iVal != LLONG_MIN) { --var.iVal; return; }
    Value tmp = __y_dec(__y_rd(var)); __y_assign_local(var, tmp);
}
// the element `base[index]` of a list read in place (nullptr: not a list, not an int index, out of range)
template <class I> inline const Value *__y_peek_index(const Value &base, const I &index) {
    if constexpr (std::is_same_v<I, Value> || std::is_same_v<I, long long>) {
        if (base.type != ValueType::LIST) return nullptr;
        long long i;
        if constexpr (std::is_same_v<I, Value>) { if (index.type != ValueType::INT) return nullptr; i = index.iVal; } else i = index;
        const auto &el = static_cast<ListObject *>(base.ref.get())->elements;
        if (i < 0) i += (long long)el.size();
        return i >= 0 && i < (long long)el.size() ? &el[i] : nullptr;
    }
    return nullptr;
}
// `if xs[i]:` without copying the element
template <class I> inline bool __y_index_truthy(const Value &base, const I &index, int line, int col) {
    if (const Value *e = __y_peek_index(base, index)) {
        if (e->type == ValueType::BOOL) return e->bVal;
        if (e->type == ValueType::INT) return e->iVal != 0;
    }
    return __y_is_truthy(__y_get_index(base, index, line, col));
}
// `s += xs[i]` without copying the element
template <class I> inline void __y_iadd_to_ix(Value &var, const Value &base, const I &index, int line, int col) {
    if (var.type == ValueType::INT && !var.isConst && !var.isAddress)
        if (const Value *e = __y_peek_index(base, index))
            if (e->type == ValueType::INT) {
                long long r;
                if (!__builtin_add_overflow(var.iVal, e->iVal, &r)) { var.iVal = r; return; }
            }
    __y_iadd_to(var, __y_get_index(base, index, line, col));
}
// `xs.append(v)` on a list local: the resolver's own append without the receiver copy and the argument vector (anything else: the general call)
inline bool __y_append_fast(const Value &recv, Value &arg) {
    const Value &o = __y_rd(recv);
    if (o.type == ValueType::LIST && !o.isConst && !recv.isConst && !static_cast<ListObject *>(o.ref.get())->elemSpec) {
        static_cast<ListObject *>(o.ref.get())->elements.push_back(std::move(arg));
        return true;
    }
    return false;
}
inline void __y_append_stmt(__YOp &op, const Value &recv, Value arg) {
    if (!__y_append_fast(recv, arg)) __y_invoke(op, recv, {std::move(arg)});
}
inline Value __y_append_val(__YOp &op, const Value &recv, Value arg) {
    if (__y_append_fast(recv, arg)) return __y_rd(recv);
    return __y_invoke(op, recv, {std::move(arg)});
}
// `s += x` on a local kept as a Value: a string nobody else holds grows in place, everything else is the plain path
inline void __y_iadd_to(Value &var, const Value &rhs) {
    if (var.type == ValueType::INT && rhs.type == ValueType::INT && !var.isConst && !var.isAddress) { // a plain int grows in place (overflow: the general path makes the BigInt)
        long long r;
        if (!__builtin_add_overflow(var.iVal, rhs.iVal, &r)) { var.iVal = r; return; }
    }
    if (var.type == ValueType::STRING && rhs.type == ValueType::STRING && !var.isConst && var.ref.use_count() == 1 && !static_cast<StringObject *>(var.ref.get())->literal) {
        static_cast<StringObject *>(var.ref.get())->value += static_cast<StringObject *>(rhs.ref.get())->value;
        return;
    }
    __y_assign_local(var, __y_iadd(__y_rd(var), rhs));
}
