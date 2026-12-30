#pragma once
#ifdef _MSC_VER
#include "msvc_compat.hpp" // the GCC builtins used below; libraries do not get the /FI of y---lang's own targets (found next to this header, whatever -I the library uses)
#endif
#ifndef YLANG_STRICT_RT_HPP
#define YLANG_STRICT_RT_HPP
// Run-time header of the native backend for `#mode=strict` files (docs/strict-mode-log-s3.md).
// It includes NO VM header: plain C++ types, inline fast paths, and declarations of out-of-line slow paths that
// libylang_core.so implements (src/strict_rt.cpp). Generated code includes only this file.
#include <atomic>
#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <functional>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <map>
#include <memory>
#include <set>
#include <optional>
#include <string>
#include <tuple>
#include <type_traits>
#include <typeinfo>
#include <variant>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "ylang/ordtable.hpp"
#include "ylang/stable_sort.hpp"
// Per-worker state (docs/concurrency-workers.md): the globals a running program owns (call depth, stack floor, try registrations, ...) are thread_local: with several
// workers every worker thread has its own copy, and the task switch hooks (strict_task_rt.cpp) swap them between the tasks of one worker. A task never changes worker
// once it runs. `initial-exec`: one `%fs:` load, no __tls_get_addr call, although libylang_core is a shared library.
#if defined(__GNUC__) || defined(__clang__)
#define YS_TLS thread_local __attribute__((tls_model("initial-exec")))
#else
#define YS_TLS thread_local
#endif
#include "ylang/lib_typed.hpp"
#include "ylang/fixed_kinds.hpp"
#include <cfloat>

namespace ys {
// Reference counts of objects and list cells. A generated program runs on one thread (it can only import Random, Time, Os), so the counts
// need no atomic operations: libstdc++'s single-threaded policy makes an increment one add and a release a subtract and a test
// (docs/strict-mode-log-s11.md). Other standard libraries keep std::shared_ptr.
#if defined(__GLIBCXX__) && !defined(YS_ATOMIC_RC)
template <class T> using sp = std::__shared_ptr<T, __gnu_cxx::_S_single>;
template <class T, class... A> inline sp<T> mksp(A &&...a) { return std::__make_shared<T, __gnu_cxx::_S_single>(std::forward<A>(a)...); }
template <class T> using ESFT = std::__enable_shared_from_this<T, __gnu_cxx::_S_single>;
#else
template <class T> using sp = std::shared_ptr<T>;
template <class T, class... A> inline sp<T> mksp(A &&...a) { return std::make_shared<T>(std::forward<A>(a)...); }
template <class T> using ESFT = std::enable_shared_from_this<T>;
#endif
// The reference-count policy changes the type of `sp`, so a program and the library must agree on YS_ATOMIC_RC. Each build defines ONE marker symbol (src/strict_rt.cpp) and
// every translation unit that includes this header refers to the one its own policy needs: a mismatch is an undefined reference whose NAME says what is wrong
// (the 48 reference errors about `ys::throw_obj(...)` that follow it are the same fault).
#if defined(__GLIBCXX__) && !defined(YS_ATOMIC_RC)
#define YS_RC_MARKER ys_rc_ERROR_program_built_WITHOUT_YS_ATOMIC_RC_but_libylang_core_built_WITH_it__build_both_the_same_way
#else
#define YS_RC_MARKER ys_rc_ERROR_program_built_WITH_YS_ATOMIC_RC_but_libylang_core_built_WITHOUT_it__build_both_the_same_way
#endif
} // namespace ys
extern "C" const int YS_RC_MARKER;
namespace ys {
namespace detail { __attribute__((used)) static const int *const rc_marker_ref = &YS_RC_MARKER; }
using i64 = std::int64_t;
typedef unsigned char B8; // list[bool] element

// ---------------------------------------------------------------------------------------------------- errors
// An error raised by the program or by the library. The payload is the VM's LangError (opaque here).
struct Obj;
// ---------------------------------------------------------------------------------------------------- object handles
// A handle to an instance of a user class: an intrusive reference count (Obj::rc) in the object itself, so the handle is one pointer and the
// object has no separate control block or weak count (a std::shared_ptr made a list node 64 bytes where the program needs 32). Single-threaded
// like `sp`. The count is changed through op_inc / op_dec, defined once Obj is.
inline void op_inc(Obj *o);
inline void op_dec(Obj *o);
// D190: a class whose handles can carry the const bit (the emitter specialises this for every user class of a program that stores or returns a const value); other handles
// are plain pointers, so a program without const values pays nothing for the bit
template <class T> struct cvt : std::false_type {};
template <class T> class op {
	T *p_ = nullptr; // with cvt<T>: the low bit marks a const view (D190): the reference came from a const source, a write through it raises ConstError; the object itself is not marked
	static T *un(T *p) { if constexpr (cvt<T>::value) return reinterpret_cast<T *>(reinterpret_cast<uintptr_t>(p) & ~uintptr_t(1)); else return p; }
	static T *tg(T *p) { if constexpr (cvt<T>::value) return reinterpret_cast<T *>(reinterpret_cast<uintptr_t>(p) | uintptr_t(1)); else return p; }
	template <class U> static T *mv(op<U> &o) { bool c = o.cv(); T *r = o.release_raw(); return c ? tg(r) : r; }
public:
	typedef T element_type;
	op() = default;
	op(std::nullptr_t) {}
	explicit op(T *p) : p_(p) { if (p_) op_inc(p_); }
	op(const op &o) : p_(o.p_) { if (p_) op_inc(un(p_)); }
	op(op &&o) noexcept : p_(o.p_) { o.p_ = nullptr; }
	template <class U, class = std::enable_if_t<std::is_convertible<U *, T *>::value>> op(const op<U> &o) : p_(o.cv() ? tg(o.get()) : o.get()) { if (p_) op_inc(un(p_)); }
	template <class U, class = std::enable_if_t<std::is_convertible<U *, T *>::value>> op(op<U> &&o) noexcept : p_(mv(o)) {}
	~op() { if (p_) op_dec(un(p_)); }
	op &operator=(const op &o) { T *n = o.p_; if (n) op_inc(un(n)); T *old = p_; p_ = n; if (old) op_dec(un(old)); return *this; }
	op &operator=(op &&o) noexcept { if (this != &o) { T *old = p_; p_ = o.p_; o.p_ = nullptr; if (old) op_dec(un(old)); } return *this; }
	op &operator=(std::nullptr_t) { T *old = p_; p_ = nullptr; if (old) op_dec(un(old)); return *this; }
	T *get() const { return un(p_); }
	T *operator->() const { return un(p_); }
	T &operator*() const { return *un(p_); }
	explicit operator bool() const { return un(p_) != nullptr; }
	void reset() { T *old = p_; p_ = nullptr; if (old) op_dec(un(old)); }
	T *release_raw() { T *r = un(p_); p_ = nullptr; return r; }
	bool cv() const { if constexpr (cvt<T>::value) return (reinterpret_cast<uintptr_t>(p_) & 1) != 0; else return false; }
	op cview() const { op r(*this); if (r.p_) r.p_ = tg(r.p_); return r; } // the same object as a const view
	op plain() const { return op(un(p_)); }
	unsigned long use_count() const;
};
template <class T, class U> inline bool operator==(const op<T> &a, const op<U> &b) { return a.get() == b.get(); }
template <class T, class U> inline bool operator!=(const op<T> &a, const op<U> &b) { return a.get() != b.get(); }
template <class T> inline bool operator==(const op<T> &a, std::nullptr_t) { return a.get() == nullptr; }
template <class T> inline bool operator!=(const op<T> &a, std::nullptr_t) { return a.get() != nullptr; }
template <class T> inline bool operator==(std::nullptr_t, const op<T> &a) { return a.get() == nullptr; }
template <class T> inline bool operator!=(std::nullptr_t, const op<T> &a) { return a.get() != nullptr; }
template <class T, class... A> inline op<T> omk(A &&...a) { return op<T>(new T(std::forward<A>(a)...)); }
template <class T, class U> inline op<T> scast(const op<U> &p) { return op<T>(static_cast<T *>(p.get())); }
template <class T, class U> inline op<T> dcast(const op<U> &p) { return op<T>(dynamic_cast<T *>(p.get())); }
// Storage A (30 Dec 2026): an object held in place, with the interface of `op`. The emitter uses it for a class whose objects never change after the constructor and are never tested for
// identity (src/transpiler/strict_emit_value.cpp): a copy cannot be told from the object, so there is no count and no allocation. `T::ys_opt`: some type of the program is `T | None`, the
// place carries a flag; `T::ys_deep`: a field holds a handle, a deep copy has to follow it.
template <class T> class held {
	std::conditional_t<T::ys_opt, std::optional<T>, T> v_{};
public:
	typedef T element_type;
	held() = default;
	held(std::nullptr_t) {}
	explicit held(const T *p) : v_(*p) {}
	T *operator->() const { if constexpr (T::ys_opt) return const_cast<T *>(&*v_); else return const_cast<T *>(&v_); }
	T *get() const { return *this ? operator->() : nullptr; }
	T &operator*() const { return *operator->(); }
	explicit operator bool() const { if constexpr (T::ys_opt) return v_.has_value(); else return true; }
	void reset() { *this = held(); }
	void make() { if constexpr (T::ys_opt) v_.emplace(); }
	const held &cview() const { return *this; } // (nothing writes to such an object: a const view of it is the object)
	const held &plain() const { return *this; }
	bool cv() const { return false; }
	unsigned long use_count() const { return 1; }
};
template <class T> inline bool operator==(const held<T> &a, std::nullptr_t) { return !a; }
template <class T> inline bool operator!=(const held<T> &a, std::nullptr_t) { return (bool)a; }
template <class T> inline bool operator==(std::nullptr_t, const held<T> &a) { return !a; }
template <class T> inline bool operator!=(std::nullptr_t, const held<T> &a) { return (bool)a; }
template <class T> inline held<T> hmk() { held<T> r; r.make(); return r; }
struct Error {
	sp<void> p;
	op<Obj> obj; // an instance of a user class that inherits Error (docs/strict-mode-log-s6.md); null for a built-in error
	std::shared_ptr<const std::vector<Error>> kids; // an AggregateError: the errors of the failed tasks, in spawn order (N4); null otherwise
	bool is(const char *type) const;	// the error is `type` or a descendant of it (the VM's hierarchy)
	std::string message() const;
	std::string str() const; // how println shows the caught error: the instance's own text, else `Type: message`
	std::string type() const;
	int64_t code() const;
	int line() const;
	int col() const;
};
[[noreturn]] void raise(const char *type, const std::string &msg, int line = 0, int col = 0);
[[noreturn]] void raise_aggregate(const std::vector<Error> &errs); // the VM's AggregateError of several task failures (message "N tasks failed: [Type: msg] ...")
[[noreturn]] void import_syntax_error(const char *file, const char *source, int line, int col); // `import "m.ymm"` of a file that does not parse: the VM's own SyntaxError
template <class T> T raise_as(const char *type, const std::string &msg, int line, int col) { raise(type, msg, line, col); } // an expression that raises
template <class T> T raise_v(const char *type, const std::string &msg, int line = 0, int col = 0) { raise(type, msg, line, col); } // an expression of type T that raises
[[noreturn]] void rethrow(const Error &e);
// D190: const views. A write through a reference that carries the const bit raises the VM's ConstError (the texts are the VM's). Emitted only in a program that stores a const value in a collection or returns one.
template <class T> inline op<T> ctag(const op<T> &p) { return p.cview(); }
template <class H, class T> inline op<T> ctag_as(const op<H> &holder, const op<T> &p) { return holder.cv() ? p.cview() : p; } // what is reached through a handle is as const as the handle
template <class T> inline const op<T> &wo(const op<T> &p, const char *prop, int line, int col) { // `p.prop = v`
	if (__builtin_expect(p.cv(), 0)) raise("ConstError", std::string("Cannot change property '") + prop + "' of a const object", line, col);
	return p;
}
template <class T> inline const op<T> &wm(const op<T> &p, const char *method, int line, int col) { // a method that changes its receiver
	if (__builtin_expect(p.cv(), 0)) raise("ConstError", std::string("Cannot call mutating method '") + method + "' on const object", line, col);
	return p;
}
template <class T> inline const op<T> &wmx(const op<T> &p, const char *msg, int line, int col) { // a method that writes to self: the VM raises where the write is
	if (__builtin_expect(p.cv(), 0)) raise("ConstError", msg, line, col);
	return p;
}
// a call whose method a subclass overrides with one that writes to self: when the handle is a const view, `writers(typeid)` raises the ConstError of the VM if the object is of such a class
template <class T, class F> inline const op<T> &wmo(const op<T> &p, F writers) {
	if (__builtin_expect(p.cv(), 0) && p.get()) writers(typeid(*p.get()));
	return p;
}
template <class T, class F> inline op<T> wmo(op<T> &&p, F writers) { wmo(static_cast<const op<T> &>(p), writers); return std::move(p); } // a temporary: by value
template <class T, class F> inline T *wmo(T *p, F) { return p; }
// the same on a receiver the checker knows to be const (`for const e in xs`): the handle need not carry the bit
template <class T, class F> inline const op<T> &wmos(const op<T> &p, F writers) {
	if (p.get()) writers(typeid(*p.get()));
	return p;
}
template <class T, class F> inline op<T> wmos(op<T> &&p, F writers) { wmos(static_cast<const op<T> &>(p), writers); return std::move(p); }
template <class T, class F> inline T *wmos(T *p, F writers) { if (p) writers(typeid(*p)); return p; }
// a temporary is handed on by value: `auto &&t = wmx(f(), ...)` keeps it alive, a reference to the parameter would dangle
template <class T> inline op<T> wo(op<T> &&p, const char *prop, int line, int col) { wo(static_cast<const op<T> &>(p), prop, line, col); return std::move(p); }
template <class T> inline op<T> wm(op<T> &&p, const char *method, int line, int col) { wm(static_cast<const op<T> &>(p), method, line, col); return std::move(p); }
template <class T> inline op<T> wmx(op<T> &&p, const char *msg, int line, int col) { wmx(static_cast<const op<T> &>(p), msg, line, col); return std::move(p); }
template <class T> inline T *wmx(T *p, const char *, int, int) { return p; }
// a raw pointer is an object that lives on the stack or is borrowed: never a const view
template <class T> inline T *wo(T *p, const char *, int, int) { return p; }
template <class T> inline T *wm(T *p, const char *, int, int) { return p; }
template <class T> inline T *wcv(T *p, int, int) { return p; }
template <class T> inline const op<T> &wcv(const op<T> &p, int line, int col) { // `o.items[i] = v` where o is a const view
	if (__builtin_expect(p.cv(), 0)) raise("ConstError", "Cannot modify a const value", line, col);
	return p;
}
template <class T> inline op<T> wcv(op<T> &&p, int line, int col) { wcv(static_cast<const op<T> &>(p), line, col); return std::move(p); } // a temporary: by value
// LT1: a built-in error made as a value (`ValueError("m")`, `ValueError("m", 42)`)
[[noreturn]] void throw_val(const Error &e, int line, int col); // `throw e`: an error never thrown (line 0) takes the position of the throw, a caught one keeps its own
Error clone_error(const Error &e);
Error make_error(const char *type, const std::string &msg, bool has_code, int64_t code, int line, int col);
// S16: `throw Warning, "m"`: a handler of an active try that takes it gets it, else it is shown on stderr and execution goes on (the VM looks at the try blocks of every frame)
extern thread_local std::vector<const std::vector<const char *> *> try_regs;
struct TryReg {
	explicit TryReg(const std::vector<const char *> *c) { try_regs.push_back(c); }
	~TryReg() { try_regs.pop_back(); }
	TryReg(const TryReg &) = delete;
};
void warn_or_raise(const char *type, const std::string &msg, int line, int col);
// a Warning of a built-in method that no catch of the program can take (the emitter checks): rendered like any warning on stderr, execution goes on
void warn_plain(const char *type, const std::string &msg, int line, int col);
// `l.resize(n)` of a typed list of scalars (the VM's checks in its order; spec is the list's type as the VM words it, `list()[int()]`)
template <class V> void list_resize(V &v, i64 n, const char *spec, int line, int col) {
	if (n < 0) raise("ValueError", "resize() size cannot be negative", line, col);
	if (n > 50000000) raise("MemoryError", "List resize too large", line, col);
	if ((uint64_t)n > v.size()) raise("TypeError", std::string("resize() cannot grow a typed list: the new slots would hold NoType, which ") + spec + " does not allow", line, col);
	bool shrinks = (uint64_t)n < v.size();
	v.resize((size_t)n);
	if (shrinks) warn_plain("DeprecationWarning", "Using a value smaller than the length of the container might cause loss of data...", line, col);
}
// objects.cpp instanceText: more than 100 nested conversions of an object to text raise this RecursionError
inline YS_TLS int disp_depth = 0;
struct DispGuard {
	DispGuard() { if (__builtin_expect(disp_depth > 100, 0)) raise("RecursionError", "__display__ calls itself without end (the object is converted to text inside its own __display__)", 0, 0); ++disp_depth; }
	~DispGuard() { --disp_depth; }
};
void dtor_failed(const char *cls, const Error &e); // an error inside __destruct__: shown as a Warning, execution goes on
inline YS_TLS bool g_pend = false; // a destructor failed under a `catch` that takes a Warning: raised at the end of the try or as a function returns (the VM's raisePendingWarning)
void pend_raise();
inline void pend_check() { if (__builtin_expect(g_pend, 0)) pend_raise(); }
struct PendGuard { // declared first in a function: it dies after the locals, so a destructor that failed as the function returned is raised in the caller's try
	int u = std::uncaught_exceptions();
	PendGuard() = default;
	PendGuard(const PendGuard &) = delete;
	~PendGuard() noexcept(false) { if (__builtin_expect(g_pend, 0) && std::uncaught_exceptions() == u) pend_raise(); }
};
int64_t err_code(const char *type); // the default code of a built-in error type
[[noreturn]] __attribute__((cold)) void raise_recursion();
[[noreturn]] __attribute__((cold)) void raise_index(int line, int col);			// "List index out of range"
[[noreturn]] __attribute__((cold)) void raise_zero_div(int line, int col);			// "Division by zero"
[[noreturn]] __attribute__((cold)) void raise_zero_mod(int line, int col);			// "Modulo by zero"
[[noreturn]] __attribute__((cold)) void raise_str_index(const char *msg, int line, int col);
[[noreturn]] __attribute__((cold)) void raise_assert(const std::string &msg, bool hasMsg, int line, int col);
int run_main(const char *script, void (*body)());
// S23: the words of the command line. The VM runs `ymm script words...`: `main(*args)` gets the script name and the words, `main(args)` one list of the words
inline int g_argc = 1;
inline char **g_argv = nullptr;
inline std::vector<std::string> main_words(size_t from = 1) {
	std::vector<std::string> r;
	for (int i = (int)from; i < g_argc; i++) r.push_back(g_argv[i]);
	return r;
}
inline bool has_words() { return g_argc > 1; }
// a tuple prints as the list does with parentheses and a comma after a single element
inline std::string tuple_fix(std::string s, int64_t n) {
	if (s.size() >= 2) { s.front() = '('; s.back() = ')'; if (n == 1) s.insert(s.size() - 1, ","); }
	return s;
}
 // runs on a big stack; prints an uncaught error like the VM; returns the exit status
void flush();
[[noreturn]] void exit_program(i64 code, int line, int col); // `exit(n)`: output flushed, no finally block runs (the VM's exit)

// ---------------------------------------------------------------------------------------------------- frames
long default_soft_depth(); // min(max_depth, 20000): every worker thread starts with it
extern long max_depth; // 20,000 unless YMM_MAX_DEPTH says otherwise (read at start-up)
inline YS_TLS long depth = 1; // starts at 1: the VM counts the frame of the script itself
inline YS_TLS char *stack_floor = nullptr; // the lowest address the program may use (set when the body starts)
inline YS_TLS long soft_depth = 20000; // min(max_depth, 20000): the one compare of every call; past it the real limit and the stack address are checked
// a limit above the default (`--max-depth`, YMM_MAX_DEPTH) can need more stack than the program has: past 20,000 nested calls the address of the frame is checked too
__attribute__((noinline, cold)) void frame_slow(); // past soft_depth: the real limit and the stack address (its own frame is a little below the caller's: the test fires at most one frame early) (A7)
struct Frame {
	__attribute__((always_inline)) Frame() { // inline in every function: the compare is two instructions, a call to it cost 4% of a call-heavy program
		if (__builtin_expect(depth >= soft_depth, 0)) { // a task checks the stack address on every call (soft_depth 0): the compare is inline, only the raise is out of line
#ifdef __MINGW32__ // out of line as before: since the inline compare, errors raised in native tasks were lost on Windows (suspected: the frame address in every function upsets the unwinder)
			frame_slow();
#else
			if (depth >= max_depth || (char *)__builtin_frame_address(0) < stack_floor) raise_recursion();
#endif
		}
		++depth;
	}
	~Frame() { --depth; }
};
// the file whose code is running when it is not the main program (an imported strict module): errors raised there name it, as the VM does
inline YS_TLS const char *gCurFile = nullptr;
struct FileScope {
	const char *saved;
	explicit FileScope(const char *f) : saved(gCurFile) { gCurFile = f; }
	~FileScope() { gCurFile = saved; }
};
// B4: a recursion that passes `p - k` (k >= 1) and calls only while p >= lo has at most p0 - lo + 1 frames below an entry with p = p0: true when they all fit under the
// limit the checked frames use (with spare), so the frame-free clone can run it
inline bool rec_ok(int64_t p0, int64_t lo) {
	int64_t d;
	if (__builtin_expect(__builtin_sub_overflow(p0, lo, &d), 0)) return false;
	int64_t room = soft_depth - depth;
	return d < room - 4;
}
inline bool leaf_ok() { return depth < max_depth; }
inline void leaf_check() { if (__builtin_expect(depth >= max_depth, 0)) raise_recursion(); }

// ---------------------------------------------------------------------------------------------------- ints with growth
// Every int expression that can leave 64 bits is evaluated as an I: v is the value, b (non-null) a boxed BigInt that
// does not fit 64 bits. A store into a typed int calls to_int, which raises the VM's TypeError for a boxed value.
struct Big;
struct I {
	i64 v;
	Big *b;
};
inline I mk(i64 v) { return I{v, nullptr}; }
i64 exit_code(I x, int line, int col); // the status of `exit(<checked int>)`: a value beyond 64 bits is the VM's ValueError
inline double fneg(double x) { return -x; } // IEEE negation: -(0.0) is -0.0, as in the VM
I slow_clone(I a);
I big_lit(const char *dec); // an integer literal that does not fit 64 bits
I to_bg(I x); // a value entering a `bigint` parameter or result: a small int becomes a (small) BigInt, as the VM's coercion does
inline I clone(I a) { return a.b ? slow_clone(a) : a; }
enum Op { ADD, SUB, MUL, FDIV, MOD, SHL, SHR, POW, BAND, BOR, BXOR, DIV };
I slow_bin(int op, I a, I b, int line, int col);	// the VM's operator on boxed values; consumes the Big of a and b
I slow_neg(I a);
I slow_abs(I a);
I slow_bnot(I a);
bool slow_cmp(int op /*0 < 1 <= 2 > 3 >= 4 == 5 !=*/, I a, I b);
double slow_tof(I a);
std::string slow_str(I a);
bool slow_truthy(I a);
void big_free(Big *b);
inline bool is_big(I x) { if (__builtin_expect(x.b == nullptr, 1)) return false; big_free(x.b); return true; } // `x is bigint`
// a temporary that holds an I while the rest of an expression is evaluated: freed if that raises; converting it to an I (the argument of the operation that
// consumes it) hands the box over
struct IT {
	I i;
	IT(I x) : i(x) {}
	IT(const IT &) = delete;
	IT &operator=(const IT &) = delete;
	operator I() { I r = i; i.b = nullptr; return r; }
	~IT() { if (i.b) big_free(i.b); }
};
inline void drop(I x) { if (x.b) big_free(x.b); } // evaluated and thrown away
// where an int is stored: decides the TypeError text
enum Sink { S_LOCKED, S_TYPED, S_PARAM, S_RETURN, S_ELEM, S_INDEX, S_RANGE, S_FIELD, S_OTYPED, S_OPARAM, S_ORETURN, S_OFIELD, S_DVALS, S_DVALI, S_LOCKREF, S_SKIP, S_COMP, S_DEOPT }; // S_DVAL*: a value stored in a dict with str / int keys; S_O*: the target is `int | None`
[[noreturn]] __attribute__((cold)) void raise_big(Big *box, int sink, const char *name, int line, int col);
[[noreturn]] __attribute__((cold)) void ovf_bin(int op, i64 a, i64 b, int sink, const char *name, int line, int col); // `a op b` overflowed 64 bits into a typed int: the VM's TypeError
struct Deopt {}; // thrown at sink S_DEOPT: the fast copy of a function that only reads (sp13) met a BigInt where it holds an int; the checked copy runs the call from the start
struct CompOvf {}; // thrown by an overflow at sink S_COMP: an int comprehension's typed pass gives up and the BigInt pass runs (Perf 1)
inline size_t range_len(i64 a, i64 b) { return b > a ? (size_t)std::min<uint64_t>((uint64_t)b - (uint64_t)a, 1ULL << 24) : 0; } // size hint for reserve(), capped
struct OvfSite { int sink; const char *name; int line, col; }; // where an overflow into a typed place is reported: one static record per site, so the cold call takes three arguments
[[noreturn]] __attribute__((cold)) void ovf_bin2(int op, i64 a, i64 b, const OvfSite *s);
// an inferred (`:=`) int variable that holds an I: the VM refuses a BigInt only while the variable holds a small int
inline void assign_locked(I &var, I nv, int line, int col) {
	if (var.b == nullptr) {
		if (__builtin_expect(nv.b != nullptr, 0)) raise_big(nv.b, S_LOCKED, "", line, col);
	} else
		big_free(var.b);
	var = nv;
}
// the owner of the I a variable holds: frees its BigInt box at the end of the scope
struct IOwn : I {
	IOwn() : I{0, nullptr} {}
	IOwn(I x) : I{x.v, x.b} {}
	IOwn(const IOwn &) = delete;
	IOwn &operator=(const IOwn &) = delete;
	IOwn &operator=(I x) { if (b) big_free(b); v = x.v; b = x.b; return *this; }
	~IOwn() { if (b) big_free(b); }
};
inline i64 to_int(I x, int sink, const char *name, int line, int col) {
	if (__builtin_expect(x.b != nullptr, 0)) raise_big(x.b, sink, name, line, col);
	return x.v;
}
inline I add(I a, I b) {
	i64 r;
	if (__builtin_expect(((uintptr_t)a.b | (uintptr_t)b.b) == 0 && !__builtin_add_overflow(a.v, b.v, &r), 1)) return I{r, nullptr};
	return slow_bin(ADD, a, b, 0, 0);
}
inline I sub(I a, I b) {
	i64 r;
	if (__builtin_expect(((uintptr_t)a.b | (uintptr_t)b.b) == 0 && !__builtin_sub_overflow(a.v, b.v, &r), 1)) return I{r, nullptr};
	return slow_bin(SUB, a, b, 0, 0);
}
inline I mul(I a, I b) {
	i64 r;
	if (__builtin_expect(((uintptr_t)a.b | (uintptr_t)b.b) == 0 && !__builtin_mul_overflow(a.v, b.v, &r), 1)) return I{r, nullptr};
	return slow_bin(MUL, a, b, 0, 0);
}
// native-int fast path of an int expression of native operands (docs/longtail.md, native speed 2): the result in 64 bits; `o` is set when the exact result is not one
// (an overflow, a zero or -1 divisor), and the caller then evaluates the expression with the generic I operators instead
// A5: floor `%` and `//` by a positive literal C: a power of two is a mask / shift (both floor for every sign), another C gets the one-instruction sign fix-up
constexpr int log2c(i64 c) { int k = 0; while ((c >> k) > 1) ++k; return k; }
template <i64 C> inline i64 modc(i64 a) {
	if constexpr ((C & (C - 1)) == 0) return a & (C - 1);
	else { i64 r = a % C; return r < 0 ? r + C : r; }
}
template <i64 C> inline i64 fdivc(i64 a) {
	if constexpr ((C & (C - 1)) == 0) { return a >> log2c(C); }
	else { i64 q = a / C; return q - ((a % C) >> 63 & 1); }
}
// A6: `C * x` cannot overflow exactly when x is in [-K, K], K = INT64_MAX / C: one unsigned range compare; outside it the flag sends the expression to the generic path
template <i64 C> inline i64 mulc(i64 x, bool &o) {
	constexpr i64 K = INT64_MAX / C;
	if (__builtin_expect((uint64_t)x + (uint64_t)K > 2ull * (uint64_t)K, 0)) { o = true; return 0; }
	return x * C;
}
// `a op b` stored into a typed int: the result, or the TypeError of the BigInt it overflows into. Where it is stored (sink, line, column) is in the template
// arguments, so the cold call has three arguments (a seventh would go on the stack of every caller)
template <int Op, int S, int L, int C> [[noreturn]] __attribute__((cold, noinline)) void ovf_at(i64 a, i64 b, const char *name) { ovf_bin(Op, a, b, S, name, L, C); }
// (for + and - the cold call gets the first operand back from the wrapped result, so the check does not keep a copy of it; with a constant second operand
// (`x + 1`) the operands go as they are: measured, GCC keeps a loop counter in fewer instructions that way)
template <int S, int L, int C> inline i64 addk(i64 a, i64 b, const char *name) { i64 r; if (__builtin_expect(__builtin_add_overflow(a, b, &r), 0)) ovf_at<ADD, S, L, C>((i64)((uint64_t)r - (uint64_t)b), b, name); return r; }
template <int S, int L, int C> inline i64 subk(i64 a, i64 b, const char *name) { i64 r; if (__builtin_expect(__builtin_sub_overflow(a, b, &r), 0)) ovf_at<SUB, S, L, C>((i64)((uint64_t)r + (uint64_t)b), b, name); return r; }
template <int S, int L, int C> inline i64 addk_c(i64 a, i64 b, const char *name) { i64 r; if (__builtin_expect(__builtin_add_overflow(a, b, &r), 0)) ovf_at<ADD, S, L, C>(a, b, name); return r; }
template <int S, int L, int C> inline i64 subk_c(i64 a, i64 b, const char *name) { i64 r; if (__builtin_expect(__builtin_sub_overflow(a, b, &r), 0)) ovf_at<SUB, S, L, C>(a, b, name); return r; }
template <int S, int L, int C> inline i64 mulk(i64 a, i64 b, const char *name) { i64 r; if (__builtin_expect(__builtin_mul_overflow(a, b, &r), 0)) ovf_at<MUL, S, L, C>(a, b, name); return r; }
inline i64 addo(i64 a, i64 b, bool &o) { i64 r; if (__builtin_expect(__builtin_add_overflow(a, b, &r), 0)) o = true; return r; }
inline i64 subo(i64 a, i64 b, bool &o) { i64 r; if (__builtin_expect(__builtin_sub_overflow(a, b, &r), 0)) o = true; return r; }
inline i64 mulo(i64 a, i64 b, bool &o) { i64 r; if (__builtin_expect(__builtin_mul_overflow(a, b, &r), 0)) o = true; return r; }
inline i64 modo(i64 a, i64 b, bool &o) {
	if (__builtin_expect(b == 0 || b == -1, 0)) { o = true; return 0; }
	i64 r = a % b;
	return (r != 0 && ((r ^ b) < 0)) ? r + b : r;
}
inline i64 fdivo(i64 a, i64 b, bool &o) {
	if (__builtin_expect(b == 0 || b == -1, 0)) { o = true; return 0; }
	i64 q = a / b, r = a - q * b;
	return (r != 0 && ((r ^ b) < 0)) ? q - 1 : q;
}
inline I neg(I a) {
	if (__builtin_expect(a.b == nullptr && a.v != INT64_MIN, 1)) return I{-a.v, nullptr};
	return slow_neg(a);
}
inline I fdiv(I a, I b, int line, int col) { // `//` floors
	if (__builtin_expect(((uintptr_t)a.b | (uintptr_t)b.b) == 0 && b.v != 0 && b.v != -1, 1)) {
		i64 q = a.v / b.v, r = a.v - q * b.v;
		return I{(r != 0 && ((r ^ b.v) < 0)) ? q - 1 : q, nullptr};
	}
	return slow_bin(FDIV, a, b, line, col);
}
inline I mod(I a, I b, int line, int col) {
	if (__builtin_expect(((uintptr_t)a.b | (uintptr_t)b.b) == 0 && b.v != 0 && b.v != -1, 1)) {
		i64 r = a.v % b.v;
		return I{(r != 0 && ((r ^ b.v) < 0)) ? r + b.v : r, nullptr};
	}
	return slow_bin(MOD, a, b, line, col);
}
// --int-overflow=raise|wrap (docs/longtail.md "Native speed 3b proofs"): plain ints in native 64-bit arithmetic, no BigInt. raise: OverflowError, wrap: two's complement.
[[noreturn]] __attribute__((cold, noinline)) void raise_int_ovf(const char *op, i64 a, i64 b, int line, int col);
inline i64 radd(i64 a, i64 b, int l, int c) { i64 r; if (__builtin_expect(__builtin_add_overflow(a, b, &r), 0)) raise_int_ovf("+", a, b, l, c); return r; }
inline i64 rsub(i64 a, i64 b, int l, int c) { i64 r; if (__builtin_expect(__builtin_sub_overflow(a, b, &r), 0)) raise_int_ovf("-", a, b, l, c); return r; }
inline i64 rmul(i64 a, i64 b, int l, int c) { i64 r; if (__builtin_expect(__builtin_mul_overflow(a, b, &r), 0)) raise_int_ovf("*", a, b, l, c); return r; }
inline i64 rneg(i64 a, int l, int c) { if (__builtin_expect(a == INT64_MIN, 0)) raise_int_ovf("neg", a, 0, l, c); return -a; }
inline i64 rfdiv(i64 a, i64 b, int l, int c) {
	if (__builtin_expect(b == 0, 0)) raise_zero_div(l, c);
	if (__builtin_expect(b == -1, 0)) { if (a == INT64_MIN) raise_int_ovf("//", a, b, l, c); return -a; }
	i64 q = a / b, r = a - q * b;
	return (r != 0 && ((r ^ b) < 0)) ? q - 1 : q;
}
inline i64 rmod(i64 a, i64 b, int l, int c) {
	if (__builtin_expect(b == 0, 0)) raise_zero_mod(l, c);
	if (__builtin_expect(b == -1, 0)) return 0;
	i64 r = a % b;
	return (r != 0 && ((r ^ b) < 0)) ? r + b : r;
}
inline i64 wadd(i64 a, i64 b) { return (i64)((uint64_t)a + (uint64_t)b); }
inline i64 wsub(i64 a, i64 b) { return (i64)((uint64_t)a - (uint64_t)b); }
inline i64 wmul(i64 a, i64 b) { return (i64)((uint64_t)a * (uint64_t)b); }
inline i64 wneg(i64 a) { return (i64)(0 - (uint64_t)a); }
inline i64 wfdiv(i64 a, i64 b, int l, int c) {
	if (__builtin_expect(b == 0, 0)) raise_zero_div(l, c);
	if (__builtin_expect(b == -1, 0)) return wneg(a);
	i64 q = a / b, r = a - q * b;
	return (r != 0 && ((r ^ b) < 0)) ? q - 1 : q;
}
inline i64 wmod(i64 a, i64 b, int l, int c) {
	if (__builtin_expect(b == 0, 0)) raise_zero_mod(l, c);
	if (__builtin_expect(b == -1, 0)) return 0;
	i64 r = a % b;
	return (r != 0 && ((r ^ b) < 0)) ? r + b : r;
}
// B7: room for the `append`s of a counted loop (capped: a huge bound must not turn into an early MemoryError)
template <class V> inline void reserve_for(V &v, int64_t n) { if (n > 0) v.reserve(v.size() + (size_t)(n < (1LL << 24) ? n : (1LL << 24))); }
inline I shl(I a, I b, int line, int col) {
	i64 r;
	if (__builtin_expect(((uintptr_t)a.b | (uintptr_t)b.b) == 0 && b.v >= 0 && b.v < 63 && !__builtin_mul_overflow(a.v, (i64)1 << b.v, &r), 1)) return I{r, nullptr};
	return slow_bin(SHL, a, b, line, col);
}
inline I shr(I a, I b, int line, int col) {
	if (__builtin_expect(((uintptr_t)a.b | (uintptr_t)b.b) == 0 && b.v >= 0, 1)) return I{b.v >= 63 ? (a.v < 0 ? -1 : 0) : a.v >> b.v, nullptr};
	return slow_bin(SHR, a, b, line, col);
}
inline I bit_and(I a, I b) { if (__builtin_expect(((uintptr_t)a.b | (uintptr_t)b.b) == 0, 1)) return I{a.v & b.v, nullptr}; return slow_bin(BAND, a, b, 0, 0); }
inline I bit_or(I a, I b) { if (__builtin_expect(((uintptr_t)a.b | (uintptr_t)b.b) == 0, 1)) return I{a.v | b.v, nullptr}; return slow_bin(BOR, a, b, 0, 0); }
inline I bit_xor(I a, I b) { if (__builtin_expect(((uintptr_t)a.b | (uintptr_t)b.b) == 0, 1)) return I{a.v ^ b.v, nullptr}; return slow_bin(BXOR, a, b, 0, 0); }
inline I bit_not(I a) { if (__builtin_expect(a.b == nullptr, 1)) return I{~a.v, nullptr}; return slow_bnot(a); }
inline I iabs(I a) { if (__builtin_expect(a.b == nullptr && a.v != INT64_MIN, 1)) return I{a.v < 0 ? -a.v : a.v, nullptr}; return slow_abs(a); }
I ipow(I a, i64 e, int line, int col); // `a ** e`, e a literal >= 0
inline bool lt(I a, I b) { return __builtin_expect(((uintptr_t)a.b | (uintptr_t)b.b) == 0, 1) ? a.v < b.v : slow_cmp(0, a, b); }
inline bool le(I a, I b) { return __builtin_expect(((uintptr_t)a.b | (uintptr_t)b.b) == 0, 1) ? a.v <= b.v : slow_cmp(1, a, b); }
inline bool gt(I a, I b) { return __builtin_expect(((uintptr_t)a.b | (uintptr_t)b.b) == 0, 1) ? a.v > b.v : slow_cmp(2, a, b); }
inline bool ge(I a, I b) { return __builtin_expect(((uintptr_t)a.b | (uintptr_t)b.b) == 0, 1) ? a.v >= b.v : slow_cmp(3, a, b); }
// max(a, b, ..) / min(a, b, ..) of ints, floats or strings: the VM's rule: the first of equals stays, a value replaces the best only when it is greater (less) than it, so a
// `nan` wins only in first place. Braces at the call (`ys::Ext<true, double, 2>{{a, b}}.get()`) evaluate the arguments left to right
template <bool Max, class T, size_t N> struct Ext {
	T v[N];
	T get() const { size_t b = 0; for (size_t i = 1; i < N; ++i) if (Max ? v[b] < v[i] : v[i] < v[b]) b = i; return v[b]; }
};
template <bool Max, size_t N> struct Ext<Max, i64, N> { // by value, so that GCC makes a conditional move or a vector maximum of it
	i64 v[N];
	i64 get() const { i64 b = v[0]; for (size_t i = 1; i < N; ++i) b = Max ? (b < v[i] ? v[i] : b) : (v[i] < b ? v[i] : b); return b; }
};
template <bool Max, size_t N> struct Ext<Max, double, N> {
	double v[N];
	double get() const { double b = v[0]; for (size_t i = 1; i < N; ++i) b = Max ? (b < v[i] ? v[i] : b) : (v[i] < b ? v[i] : b); return b; }
};
template <bool Max, size_t N> struct Ext<Max, I, N> { // ints that can be a BigInt
	IT v[N];
	I get() {
		I b = v[0];
		for (size_t i = 1; i < N; ++i) {
			I x = v[i];
			const bool take = __builtin_expect(((uintptr_t)b.b | (uintptr_t)x.b) == 0, 1) ? (Max ? b.v < x.v : x.v < b.v) : (Max ? slow_cmp(0, clone(b), clone(x)) : slow_cmp(0, clone(x), clone(b)));
			if (take) std::swap(b, x);
			if (__builtin_expect(x.b != nullptr, 0)) big_free(x.b);
		}
		return b;
	}
};
inline bool ieq(I a, I b) { return __builtin_expect(((uintptr_t)a.b | (uintptr_t)b.b) == 0, 1) ? a.v == b.v : slow_cmp(4, a, b); }
inline bool ine(I a, I b) { return !ieq(a, b); }
inline bool itruthy(I a) { return a.b ? slow_truthy(a) : a.v != 0; }
inline double tof(I a) { return __builtin_expect(a.b == nullptr, 1) ? (double)a.v : slow_tof(a); }
// int against float: beyond 2**53 the VM compares exactly
bool cmp_if_slow(int op, I a, double b);
inline bool cmp_if(int op, I a, double b) {
	if (__builtin_expect(a.b == nullptr && a.v <= ((i64)1 << 53) && a.v >= -((i64)1 << 53), 1)) {
		double x = (double)a.v;
		switch (op) { case 0: return x < b; case 1: return x <= b; case 2: return x > b; case 3: return x >= b; case 4: return x == b; default: return x != b; }
	}
	return cmp_if_slow(op, a, b);
}
inline bool cmp_fi(int op, double a, I b) {
	static const int flip[6] = {2, 3, 0, 1, 4, 5};
	return cmp_if(flip[op], b, a);
}
// `/`
inline double divf(double a, double b, int line, int col) { if (__builtin_expect(b == 0.0, 0)) raise_zero_div(line, col); return a / b; } // inline (A11)
double divi_slow(I a, I b, int line, int col);
inline double divi(I a, I b, int line, int col) { // the VM divides ints through doubles
	if (__builtin_expect(((uintptr_t)a.b | (uintptr_t)b.b) == 0, 1)) { if (__builtin_expect(b.v == 0, 0)) raise_zero_div(line, col); return (double)a.v / (double)b.v; }
	return divi_slow(a, b, line, col);
}
inline double fmodf_(double a, double b, int line, int col) {
	if (__builtin_expect(b == 0.0, 0)) raise_zero_mod(line, col);
	double r = std::fmod(a, b);
	return (r != 0 && ((r < 0) != (b < 0))) ? r + b : r;
}
I ffloor(double a, double b, int line, int col);	// float `//`
I int_of(I x, int line, int col); // int(bigint): an int when it fits 64 bits, else OverflowError (the VM's int())
I from_double(double d, int line, int col);			// int(float)
inline I d2i(double d, int line, int col) {
	if (d > -9.0e18 && d < 9.0e18) return I{(i64)d, nullptr};
	return from_double(d, line, col);
}
inline double fadd_i(double a, I b) { return a + tof(b); }
double powf_(double a, double b, int line, int col);
// an int expression that may hold a BigInt, combined with a float: the VM's own operator when it does (its BigInt-float rules are not a plain
// double conversion), plain double arithmetic otherwise
double mix_slow(int op, I a, double b, bool flip, int line, int col);
I mix_floordiv_slow(I a, double b, bool flip, int line, int col);
inline double mixd(int op, I a, double b, bool flip, int line, int col) {
	if (__builtin_expect(a.b != nullptr, 0)) return mix_slow(op, a, b, flip, line, col);
	double x = (double)a.v, l = flip ? b : x, r = flip ? x : b;
	switch (op) {
	case ADD: return l + r;
	case SUB: return l - r;
	case MUL: return l * r;
	case DIV: return divf(l, r, line, col);
	case MOD: return fmodf_(l, r, line, col);
	default: return powf_(l, r, line, col);
	}
}
inline I mixfloor(I a, double b, bool flip, int line, int col) {
	if (__builtin_expect(a.b != nullptr, 0)) return mix_floordiv_slow(a, b, flip, line, col);
	double x = (double)a.v;
	return flip ? ffloor(b, x, line, col) : ffloor(x, b, line, col);
}
double pow_if(I a, double b, int line, int col);

// ---------------------------------------------------------------------------------------------------- output
std::string fmt_f(double d);
std::string fmt_i(I x);
inline std::string fmt_i(i64 v) { return std::to_string(v); }
inline std::string fmt_b(bool b) { return b ? "true" : "false"; }
std::string fmt_li(const std::vector<i64> &v);
std::string fmt_lf(const std::vector<double> &v);
std::string fmt_lb(const std::vector<B8> &v);
void out(const std::string &s);
void out(const char *s, size_t n);
void eout(const std::string &s); // stderr: what stdout holds is written first; one call is one write
void eout(const char *s, size_t n);
inline void out_nl() { out("\n", 1); }
// the items of one print / println line collected in a stack buffer and written with one call (A10). An item that can run user code flushes it first, so the order is unchanged.
template <bool Err> struct LBT {
	char b[1024];
	size_t n = 0;
	void flush() { if (n) { if (Err) eout(b, n); else out(b, n); n = 0; } }
	void raw(const char *p, size_t k) {
		if (__builtin_expect(k > sizeof b - n, 0)) { flush(); if (k > sizeof b) { if (Err) eout(p, k); else out(p, k); return; } }
		memcpy(b + n, p, k);
		n += k;
	}
	void s(const std::string &x) { raw(x.data(), x.size()); }
	void i(i64 v) {
		if (sizeof b - n < 24) flush();
		char t[24];
		int k = 0;
		uint64_t u = v < 0 ? 0ull - (uint64_t)v : (uint64_t)v;
		do { t[k++] = (char)('0' + u % 10); u /= 10; } while (u);
		if (v < 0) b[n++] = '-';
		while (k) b[n++] = t[--k];
	}
	void sp() { raw(" ", 1); }
	void nl() { raw("\n", 1); flush(); }
};
using LB = LBT<false>;
using LBE = LBT<true>;
// the arguments of one print call, evaluated left to right (the braces fix the order). A number is held by value (a reference would keep the variable it names in
// memory); a string or a temporary is held by reference, the emitter writes a copy of a variable that a later argument could change. A temporary lives to the end of the
// statement; nothing is written when an argument raises.
template <class T> using line_arg = std::conditional_t<std::is_arithmetic_v<std::decay_t<T>>, std::decay_t<T>, T &&>;
template <class... T> struct Line {
	std::tuple<line_arg<T>...> v;
	Line(line_arg<T>... a) : v(std::forward<line_arg<T>>(a)...) {}
	template <bool Err> void write(bool nl) {
		LBT<Err> lb;
		std::apply([&](auto &...a) { bool more = false; ((more ? lb.sp() : (void)(more = true), put(lb, a)), ...); }, v);
		if (nl) lb.nl(); else lb.flush();
	}
	template <bool Err, class A> static void put(LBT<Err> &lb, A &a) {
		if constexpr (std::is_integral_v<A>) lb.i((i64)a);
		else if constexpr (std::is_same_v<A, IT>) lb.s(fmt_i(a));
		else lb.s(a);
	}
	void print() { write<false>(false); }
	void println() { write<false>(true); }
	void eprint() { write<true>(false); }
	void eprintln() { write<true>(true); }
};
template <class... T> Line(T &&...) -> Line<T...>;
inline void out_sp() { out(" ", 1); }

// ---------------------------------------------------------------------------------------------------- strings
std::string str_mul(const std::string &s, I n);
inline std::string str_cat(const std::string &a, const std::string &b) { return a + b; }
std::string str_at(const std::string &s, I i, int line, int col);
// the one byte `s[i]` is (a negative index counts from the end), the VM's errors when it is out of range (A13)
// `s[i]` as a one-byte string: the bounds check and the byte inline, the raise out of line
inline std::string str_at1(const std::string &s, I i, int line, int col) {
	if (__builtin_expect(i.b == nullptr, 1)) {
		i64 k = i.v;
		if (k < 0) k += (i64)s.size();
		if (__builtin_expect((uint64_t)k < s.size(), 1)) { std::string r; r.push_back(s[(size_t)k]); return r; }
	}
	return str_at(s, i, line, col); // raises
}
// sp16: libstdc++'s append / construct of a literal of a few bytes is a call into the library; up to 8 bytes the bytes are pushed one by one (push_back checks the room inline); a string that is not a literal keeps `+=` (a memcpy is fewer instructions than 5 pushes)
inline void sapp(std::string &d, const char *p, size_t n) { if (n <= 8) { for (size_t i = 0; i < n; i++) d.push_back(p[i]); } else d.append(p, n); }
inline std::string slit(const char *p, size_t n) { std::string r; if (n <= 8) { for (size_t i = 0; i < n; i++) r.push_back(p[i]); } else r.assign(p, n); return r; }
inline char str_ch(const std::string &s, I i, int line, int col) {
	if (__builtin_expect(i.b == nullptr, 1)) {
		i64 k = i.v;
		if (k < 0) k += (i64)s.size();
		if (__builtin_expect((uint64_t)k < s.size(), 1)) return s[(size_t)k];
	}
	return str_at(s, i, line, col)[0]; // raises
}
// `a + "lit"` and `"lit" + b` with one allocation (A12)
inline std::string cat(const std::string &a, const char *p, size_t n) { std::string r; r.reserve(a.size() + n); r.append(a); r.append(p, n); return r; }
inline std::string cat(const char *p, size_t n, const std::string &b) { std::string r; r.reserve(n + b.size()); r.append(p, n); r.append(b); return r; }
// One piece of a text that is put together in one go (`f"{a}: {n}"`, `a + ", " + b`): a string (held by address: it stays as it is until the text is made) or an int.
// w, a, z: the width, the alignment (`<`, `>`, `^`, `=`: fill after the sign, `0`: the zero flag of a format spec) and the fill character
struct Tx {
	const char *p; // null: an int
	union { size_t n; i64 v; };
	unsigned w = 0;
	char a = 0, z = 0;
	Tx(const std::string &s) : p(s.data()), n(s.size()) {}
	template <size_t N> Tx(const char (&s)[N]) : p(s), n(N - 1) {}
	Tx(i64 x) : p(nullptr), v(x) {}
	Tx(const std::string &s, unsigned width, char align, char fill) : p(s.data()), n(s.size()), w(width), a(align), z(fill) {}
	Tx(i64 x, unsigned width, char align, char fill) : p(nullptr), v(x), w(width), a(align), z(fill) {}
};
std::string text(std::initializer_list<Tx> t);				  // the pieces one after the other, with one allocation
void text_add(std::string &d, std::initializer_list<Tx> t);	  // `d += text(t)`; a piece may lie in d
std::string fmt_fix(double x, int prec);					  // `{x:.3f}`
std::string str_slice(const std::string &s, I start, I end, bool inclusive, I step, int line, int col); // s[start..end..step] as the VM's range index
bool slice_bounds(I a, I b, bool inclusive, I c, size_t n, int64_t &lo, int64_t &hi, int64_t &step, int line, int col);
template <class T> inline std::vector<T> list_slice(const std::vector<T> &v, I a, I b, bool inclusive, I c, int line, int col) { // elements are copied (shared cells stay shared)
	int64_t lo, hi, step;
	std::vector<T> r;
	if (!slice_bounds(a, b, inclusive, c, v.size(), lo, hi, step, line, col)) return r;
	for (int64_t i = lo; i < hi; i += step) r.push_back(v[(size_t)i]);
	return r;
}
// `x[a:b:c]` (docs/strict-mode-log-s9.md): the VM's slice indices, `count` positions from `at` on. A missing bound takes the default of the step's direction, a BigInt bound is clamped.
struct SliceRun { int64_t at, step; size_t count; };
SliceRun slice_idx(size_t n, bool ha, I a, bool hb, I b, bool hc, I c, int line, int col);
template <class T> inline std::vector<T> list_pslice(const std::vector<T> &v, bool ha, I a, bool hb, I b, bool hc, I c, int line, int col) {
	const SliceRun s = slice_idx(v.size(), ha, a, hb, b, hc, c, line, col);
	if (s.step == 1) return s.count ? std::vector<T>(v.begin() + s.at, v.begin() + s.at + (int64_t)s.count) : std::vector<T>();
	std::vector<T> r;
	r.reserve(s.count);
	for (size_t k = 0; k < s.count; k++) r.push_back(v[(size_t)(s.at + (int64_t)k * s.step)]);
	return r;
}
inline std::string str_pslice(const std::string &s, bool ha, I a, bool hb, I b, bool hc, I c, int line, int col) {
	const SliceRun p = slice_idx(s.size(), ha, a, hb, b, hc, c, line, col);
	if (p.step == 1) return p.count ? s.substr((size_t)p.at, p.count) : std::string();
	std::string r;
	r.reserve(p.count);
	for (size_t k = 0; k < p.count; k++) r += s[(size_t)(p.at + (int64_t)k * p.step)];
	return r;
}
inline int str_cmp(const std::string &a, const std::string &b) { return a.compare(b); }
bool str_has(const std::string &needle, const std::string &s);
inline bool truthy(const std::string &s) { return !s.empty(); }
inline bool truthy(i64 v) { return v != 0; }
inline bool truthy(double v) { return v != 0.0; }
inline bool truthy(bool v) { return v; }
template <class T> inline bool truthy(const std::vector<T> &v) { return !v.empty(); }
inline bool truthy(I a) { return itruthy(a); }

// ---------------------------------------------------------------------------------------------------- lists
inline size_t at_idx(i64 i, size_t n, int line, int col) { // list index (negative counts from the end)
	if (__builtin_expect((uint64_t)i >= (uint64_t)n, 0)) { // the one compare of an index in range; a negative index counts from the end
		if (i < 0) i += (i64)n;
		if ((uint64_t)i >= (uint64_t)n) raise_index(line, col);
	}
	return (size_t)i;
}
size_t at_idx_big(I i, size_t n, int line, int col);
inline size_t at_ix(I i, size_t n, int line, int col) { return __builtin_expect(i.b == nullptr, 1) ? at_idx(i.v, n, line, col) : at_idx_big(i, n, line, col); } // the call to the library only for a BigInt
inline i64 ix_of(I i) { if (i.b) { big_free(i.b); return INT64_MAX; } return i.v; } // a BigInt index is outside every list
// `xs[i]++`: the VM's text for a bad index is "List index out of bounds"
inline void inc_check(size_t n, i64 i, int line, int col) { if (i < 0) i += (i64)n; if ((uint64_t)i >= (uint64_t)n) raise("IndexError", "List index out of bounds", line, col); }
inline void inc_check(size_t n, I i, int line, int col) { if (i.b) { big_free(i.b); raise("TypeError", "List indices must be integers", line, col); } inc_check(n, i.v, line, col); }
// `f(*xs)`: the VM refuses more than 255 spread arguments
template <class V> inline V &&spread_check(V &&v, int line, int col) {
	if (__builtin_expect(v.size() > 255, 0)) raise("TooManyArgumentsError", "Too many arguments in a call with '*' / '**' (" + std::to_string(v.size()) + "; the limit is 255)", line, col);
	return std::forward<V>(v);
}
// `let q = @l[i]` of a local list that the function shrinks or reorders (S20): the VM's reference dies when the list's generation changes
// (every in-place method but append / extend / fill, `delete l[i]`, a slice store); a dead reference reads NoType and drops a write.
// A reference that outlives `l = new list` keeps the old list: the statement detaches it first (LDetach) and the variable gets a new core.
template <class T> inline void ldel(std::vector<T> &v, i64 i, int line, int col) { // `delete l[i]`
	i64 n = (i64)v.size(), j = i < 0 ? i + n : i;
	if (j < 0 || j >= n) raise("IndexError", "Cannot delete index " + std::to_string(i) + ": the list has " + std::to_string(n) + " elements", line, col);
	v.erase(v.begin() + j);
}
template <class V> struct LCore {
	V *v;
	std::shared_ptr<V> own; // set when the variable was rebound: the old list lives on here
	unsigned g = 0;
	explicit LCore(V *p) : v(p) {}
};
template <class V> using LG = std::shared_ptr<LCore<V>>;
template <class V> struct LDetach {
	std::shared_ptr<V> held;
	explicit LDetach(const V &l) : held(std::make_shared<V>(l)) {}
	void commit(LG<V> &c, V &l) { c->own = held; c->v = held.get(); ++c->g; /* ruling 4: the references into the old list are dead */ c = std::make_shared<LCore<V>>(&l); }
};
// ruling 4 (2026-12-14): a dead reference raises ReferenceError when it is read, written or printed (it read NoType and dropped a write)
[[noreturn]] inline void dead_ref_at(int line, int col) { raise("ReferenceError", "the reference is dead: the element, field, key or variable it pointed to no longer exists", line, col); }
struct GoneFlag { unsigned g = 0; }; // 8D: set when a delete in a reference loop over a dict kills the loop's references
[[noreturn]] inline void dead_ref() { raise("ReferenceError", "the reference is dead: the element, field, key or variable it pointed to no longer exists", 0, 0); }
template <class V> struct ERef {
	using T = typename V::value_type;
	LG<V> c;
	size_t i;
	unsigned g;
	bool ok() const { return c->g == g && i < c->v->size(); }
	T val() const { if (!ok()) dead_ref(); return (*c->v)[i]; }
	ERef &operator=(const T &x) { if (!ok()) dead_ref(); (*c->v)[i] = x; return *this; }
};
template <class T> inline T &cell_ref(T &x) { return x; }
template <class V> struct DRef { // `let q = @d["k"]` (S20): dead when a key was removed from the dict (generation) or this key is gone
	using T = typename V::mapped_type;
	LG<V> c;
	typename V::key_type key;
	unsigned g;
	bool ok() const { return c->g == g && c->v->find(key) != c->v->end(); }
	T val() const { if (!ok()) dead_ref(); return c->v->find(key)->second; }
	DRef &operator=(const T &x) { if (!ok()) dead_ref(); c->v->find(key)->second = x; return *this; }
	auto &ref() { if (!ok()) dead_ref(); return cell_ref(c->v->find(key)->second); } // 8F: a list entry is used in place
};
template <class V, class K> inline DRef<V> dref_new(const LG<V> &c, const K &k, int line, int col) {
	if (c->v->find(k) == c->v->end()) raise("KeyError", "Cannot take a reference to a missing dictionary key", line, col);
	return DRef<V>{c, k, c->g};
}
// 8F: `r = @y` / `r = @b.f` of a plain scalar variable r: r holds its own value until it is bound; a bound r names y (dead when y's scope has ended: AliveG)
// or a field (the object is kept alive by r, as in the VM), and a read or write of a dead one raises ReferenceError
struct AliveG { std::shared_ptr<bool> a = std::make_shared<bool>(true); ~AliveG() { *a = false; } };
template <class T> struct VRef {
	T own;
	T *p = nullptr;
	std::shared_ptr<bool> alive;
	op<Obj> keep;
	explicit VRef(T v) : own(std::move(v)) {}
	bool ok() const { return !alive || *alive; }
	T val() const { if (!ok()) dead_ref(); return p ? *p : own; }
	VRef &operator=(const T &x) { if (!ok()) dead_ref(); (p ? *p : own) = x; return *this; }
	void bind_var(T *q, const std::shared_ptr<bool> &al) { p = q; alive = al; keep = nullptr; }
	void bind_obj(T *q, op<Obj> k) { p = q; alive = nullptr; keep = std::move(k); }
};
template <class T> inline T &at(std::vector<T> &v, i64 i, int line, int col) { return v[at_idx(i, v.size(), line, col)]; }
template <class T> inline const T &at(const std::vector<T> &v, i64 i, int line, int col) { return v[at_idx(i, v.size(), line, col)]; }
// an access the compiler proved is inside the list (src/transpiler/strict_range.hpp): no check
template <class T> inline T &atu(std::vector<T> &v, i64 i) { return v[(size_t)i]; }
template <class T> inline const T &atu(const std::vector<T> &v, i64 i) { return v[(size_t)i]; }
template <class T> inline T &atu(std::vector<T> &v, I i) { return v[(size_t)i.v]; } // (an index inside a list is never a BigInt)
template <class T> inline const T &atu(const std::vector<T> &v, I i) { return v[(size_t)i.v]; }
// `[a, b, c][i]`: the elements of a literal list on the stack (the emitter writes std::array for an indexed literal)
template <class T, size_t N> inline T at(const std::array<T, N> &v, i64 i, int line, int col) { return v[at_idx(i, N, line, col)]; }
template <class T, size_t N> inline T at(const std::array<T, N> &v, I i, int line, int col) { return v[at_ix(i, N, line, col)]; }
template <class T, size_t N> inline T atu(const std::array<T, N> &v, i64 i) { return v[(size_t)i]; }
template <class T, size_t N> inline T atu(const std::array<T, N> &v, I i) { return v[(size_t)i.v]; }
template <class T> inline T &at(std::vector<T> &v, I i, int line, int col) { return v[at_ix(i, v.size(), line, col)]; }
[[noreturn]] __attribute__((cold)) void raise_index_w(int line, int col); // "List assignment index out of range"
inline void str_set(std::string &s, i64 i, const std::string &c, int line, int col) { // `s[i] = c`: a negative index counts from the end, c is one byte
	if (i < 0) i += (i64)s.size();
	if (i < 0 || i >= (i64)s.size()) raise("IndexError", "String assignment index out of range", line, col);
	if (c.size() != 1) raise("ValueError", "String element assignment needs a one-character string (strings keep their length)", line, col);
	s[(size_t)i] = c[0];
}
template <class A, class B> inline bool same_addr(const A &a, const B &b) { return static_cast<const void *>(&a) == static_cast<const void *>(&b); } // `a is b` of two list variables
template <class A, class B> inline bool same_obj(const op<A> &a, const op<B> &b) { return static_cast<const Obj *>(a.get()) == static_cast<const Obj *>(b.get()); } // `a is b` of two objects
// S25: an int comprehension whose elements can outgrow 64 bits (D81 b). The VM's list is untyped: a typed place takes it only when no element is a BigInt, else the type mismatch names the element
// types in order of first appearance; println shows the numbers.
inline std::vector<i64> comp_li(std::vector<I> &&v, const char *pre, int line, int col) {
	bool anyBig = false, sawBig = false, sawInt = false;
	std::string types;
	for (const I &x : v) {
		bool b = x.b != nullptr;
		anyBig = anyBig || b;
		if (b && !sawBig) { sawBig = true; types += (types.empty() ? "" : ", ") + std::string("bigint()"); }
		if (!b && !sawInt) { sawInt = true; types += (types.empty() ? "" : ", ") + std::string("int()"); }
	}
	if (anyBig) {
		for (I &x : v) drop(x);
		raise("TypeError", std::string(pre) + "expected list()[int()], got list()[" + types + "]", line, col);
	}
	std::vector<i64> r;
	r.reserve(v.size());
	for (const I &x : v) r.push_back(x.v);
	return r;
}
inline I sum_vi(std::vector<I> &v) { I r{0, nullptr}; for (I &x : v) { r = add(r, x); x.b = nullptr; } v.clear(); return r; } // 8L: sum() of a list of ints that may be BigInts
inline std::string fmt_vi(std::vector<I> &v) {
	std::string r = "[";
	for (size_t i = 0; i < v.size(); i++) { if (i) r += ", "; r += fmt_i(v[i]); }
	return r + "]";
}
template <class T> inline T &at_w(std::vector<T> &v, i64 i, int line, int col) {
	if (__builtin_expect((uint64_t)i >= (uint64_t)v.size(), 0)) {
		if (i < 0) i += (i64)v.size();
		if ((uint64_t)i >= (uint64_t)v.size()) raise_index_w(line, col);
	}
	return v[(size_t)i];
}
template <class T> inline T &at_w(std::vector<T> &v, I i, int line, int col) { if (i.b) { big_free(i.b); raise_index_w(line, col); } return at_w(v, i.v, line, col); }
template <class T> inline const T &at(const std::vector<T> &v, I i, int line, int col) { return v[at_ix(i, v.size(), line, col)]; }
// an element of a temporary list is read by value: a reference would dangle
template <class T> inline T at(std::vector<T> &&v, i64 i, int line, int col) { return v[at_idx(i, v.size(), line, col)]; }
template <class T> inline T at(std::vector<T> &&v, I i, int line, int col) { return v[at_ix(i, v.size(), line, col)]; }
template <class L, class N> struct AtSeq { L &&v; N i; decltype(auto) at(int line, int col) { return ys::at(std::forward<L>(v), i, line, col); } }; // `f()[g()]`: AtSeq{f(), g()} evaluates left to right
template <class L, class N> AtSeq(L &&, N) -> AtSeq<L, N>;
// an index evaluated after the list it is used on (indexExpr): `at(q[i], later(p[j]))`
template <class F> struct Later { F f; };
template <class F> inline Later<F> later(F f) { return {f}; }
template <class T, class F> inline decltype(auto) at(std::vector<T> &v, const Later<F> &i, int line, int col) { return at(v, i.f(), line, col); }
template <class T, class F> inline decltype(auto) at(const std::vector<T> &v, const Later<F> &i, int line, int col) { return at(v, i.f(), line, col); }
template <class V, class F> inline decltype(auto) atu(V &v, const Later<F> &i) { return atu(v, i.f()); }
template <class T, class F> inline T at(std::vector<T> &&v, const Later<F> &i, int line, int col) { return at(std::move(v), i.f(), line, col); }
// `[x] * n` of a one-element list literal: one allocation (no temporary list); the same check and the same result as list_mul
template <class T> inline std::vector<T> list_rep1(const T &x, I n) {
	extern void check_rep(size_t, I);
	if (__builtin_expect(n.b != nullptr || n.v > 50000000, 0)) check_rep(1, n); // (the library's own limit: 50 million elements)
	return std::vector<T>(n.v > 0 ? (size_t)n.v : 0, x);
}
template <class T> inline std::vector<T> list_mul(const std::vector<T> &v, I n) {
	extern void check_rep(size_t, I);
	check_rep(v.size(), n);
	std::vector<T> r;
	i64 k = n.v;
	if (k > 0 && !v.empty()) {
		size_t total = v.size() * (size_t)k;
		if (v.size() == 1) return std::vector<T>(total, v[0]); // `[x] * n`: one fill (elements that are cells share the cell, as a copy of the list does)
		r.reserve(total);
		r.insert(r.end(), v.begin(), v.end());
		while (r.size() < total) r.insert(r.end(), r.begin(), r.begin() + std::min(r.size(), total - r.size())); // doubling: each copy takes elements already in r
	}
	return r;
}
bool big_small(I x, i64 &out); // a boxed BigInt that fits 64 bits: its value (`===` to that int); frees the box
inline bool list_has_big(I x, const std::vector<i64> &v) { if (x.b && !big_small(x, x.v)) return false; return std::find(v.begin(), v.end(), x.v) != v.end(); }
template <class T> inline std::vector<T> list_cat(const std::vector<T> &a, const std::vector<T> &b) { std::vector<T> r; r.reserve(a.size() + b.size()); r.insert(r.end(), a.begin(), a.end()); r.insert(r.end(), b.begin(), b.end()); return r; }
// `x is in (a, b, c)`: an element of the same type that is equal
template <class T, class E> inline bool tup_eq(const T &x, const E &e) { if constexpr (std::is_same_v<T, E>) return x == e; else return false; }
template <class T, class... E> inline bool tup_has(const T &x, const std::tuple<E...> &t) { bool r = false; std::apply([&](const auto &...e) { ((r = r || tup_eq(x, e)), ...); }, t); return r; }
template <class T> inline bool list_has(const T &x, const std::vector<T> &v) { return std::find(v.begin(), v.end(), x) != v.end(); }
// `range(a, b, step)` bounds as the VM checks them
inline i64 range_count(i64 a, i64 b, i64 s, bool inclusive) { // the number of values of a..b..s (bounds already checked: |x| <= 2**53, s != 0)
	if (s > 0) return b < a || (!inclusive && b == a) ? 0 : inclusive ? (b - a) / s + 1 : (b - a + s - 1) / s;
	return b > a || (!inclusive && b == a) ? 0 : inclusive ? (a - b) / (-s) + 1 : (a - b + (-s) - 1) / (-s);
}
[[noreturn]] __attribute__((cold)) void range_fail(i64 a, i64 b, i64 s, int line, int col, bool call);
// call: from range(...), not from a..b. Inline (A15): with literal bounds the test is folded away; otherwise it is a few compares
inline void range_check(i64 a, i64 b, i64 s, int line, int col, bool call = false) {
	const uint64_t lim = 1ull << 53, w = 2 * lim;
	if (__builtin_expect((uint64_t)a + lim > w || (uint64_t)b + lim > w || (uint64_t)s + lim > w || s == 0, 0)) range_fail(a, b, s, line, col, call);
}
std::vector<i64> range_list(I a, I b, I s, bool inclusive, int line, int col, bool call = false); // call: from range(...) (its own step message)


// Size-class pool for objects (docs/native-optimisation-hunt.md A1): 8-byte classes up to 256 bytes, each with a free list carved from 64 KiB blocks; no malloc header, no
// rounding to 16. Memory a class gave back stays in its list (never returned to the OS). Every field of an emitted class is aligned to at most 8. A sanitizer build
// (ASan sees nothing inside a block) and -DYS_NO_SLAB go back to the plain `new`.
#if defined(YS_NO_SLAB) || defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define YS_SLAB 0
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
#define YS_SLAB 0
#endif
#endif
#ifndef YS_SLAB
#define YS_SLAB 1
#endif
namespace slab {
constexpr size_t kMax = 256;
inline YS_TLS void *heads[kMax / 8 + 1]; // per worker: a block freed on another worker joins that worker's list
__attribute__((noinline, cold)) void *refill(size_t cls); // carves a new block into the list of `cls`, returns the first chunk
inline void *alloc(size_t n) {
	size_t c = (n + 7) >> 3;
	if (__builtin_expect(n > kMax, 0)) return ::operator new(n);
	void *p = heads[c];
	if (__builtin_expect(p != nullptr, 1)) { heads[c] = *(void **)p; return p; }
	return refill(c);
}
inline void release(void *p, size_t n) {
	if (__builtin_expect(n > kMax, 0)) { ::operator delete(p); return; }
	size_t c = (n + 7) >> 3;
	*(void **)p = heads[c];
	heads[c] = p;
}
}
// A shared cell (a string or a list that is an element of a list, a dict value, a boxed variable): an intrusive 64-bit count in front of the value, taken from the slab
// pool like objects (a string cell is 40 bytes, a std::shared_ptr one was 48 plus the malloc header). Single-threaded like `op`; `==` compares identity.
template <class T> struct CellBox {
	uint64_t rc = 0;
	T v;
	template <class... A> explicit CellBox(A &&...a) : v(std::forward<A>(a)...) {}
#if YS_SLAB
	static void *operator new(size_t n) { return slab::alloc(n); }
	static void operator delete(void *p, size_t n) { slab::release(p, n); }
#endif
};
template <class T> class Cp {
	CellBox<T> *b_ = nullptr; // the low bit marks a const view (D190), see op
	template <class U> friend class Cp;
	template <class U, class... A> friend Cp<U> mkcell(A &&...);
	static CellBox<T> *un(CellBox<T> *p) { return reinterpret_cast<CellBox<T> *>(reinterpret_cast<uintptr_t>(p) & ~uintptr_t(1)); }
	explicit Cp(CellBox<T> *b) : b_(b) { ++b_->rc; }
	void drop() { CellBox<T> *b = un(b_); if (b && --b->rc == 0) delete b; }
public:
	typedef T element_type;
	Cp() = default;
	Cp(std::nullptr_t) {}
	Cp(const Cp &o) : b_(o.b_) { if (b_) ++un(b_)->rc; }
	Cp(Cp &&o) noexcept : b_(o.b_) { o.b_ = nullptr; }
	~Cp() { drop(); }
	Cp &operator=(const Cp &o) { CellBox<T> *n = o.b_; if (n) ++un(n)->rc; CellBox<T> *old = b_; b_ = n; if (old && --un(old)->rc == 0) delete un(old); return *this; }
	Cp &operator=(Cp &&o) noexcept { if (this != &o) { CellBox<T> *old = b_; b_ = o.b_; o.b_ = nullptr; if (old && --un(old)->rc == 0) delete un(old); } return *this; }
	T *get() const { CellBox<T> *b = un(b_); return b ? &b->v : nullptr; }
	T *operator->() const { return &un(b_)->v; }
	T &operator*() const { return un(b_)->v; }
	explicit operator bool() const { return b_ != nullptr; }
	unsigned long use_count() const { return b_ ? (unsigned long)un(b_)->rc : 0; }
	const void *id() const { return un(b_); }
	CellBox<T> *raw() const { return un(b_); }
	static Cp from_raw(CellBox<T> *b) { return Cp(b); }
	bool cv() const { return (reinterpret_cast<uintptr_t>(b_) & 1) != 0; }
	Cp cview() const { Cp r(*this); if (r.b_) r.b_ = reinterpret_cast<CellBox<T> *>(reinterpret_cast<uintptr_t>(r.b_) | 1); return r; }
};
template <class T> inline T &cell_ref(Cp<T> &x) { return *x; }
// 8F: `let r = @l[i][j]` of a local list of lists: r names element j of the row that l[i] held. The row is a shared cell (Cp) that r keeps; r is dead when the slot
// l[i] holds another cell (`l[i] = [..]`; the emitter allows no other change of l or its rows)
template <class R> struct NRef {
	using T = typename R::value_type;
	const std::vector<Cp<R>> *outer;
	size_t i;
	Cp<R> cell;
	size_t j;
	bool ok() const { return i < outer->size() && (*outer)[i].id() == cell.id(); }
	T val() const { if (!ok()) dead_ref(); return (*cell)[j]; }
	NRef &operator=(const T &x) { if (!ok()) dead_ref(); (*cell)[j] = x; return *this; }
};
template <class O> inline auto nref_new(O &o, i64 i, i64 j, int l1, int c1, int l2, int c2) {
	using R = std::decay_t<decltype(*std::declval<typename O::value_type &>())>;
	size_t a = at_idx(i, o.size(), l1, c1);
	Cp<R> cell = o[a];
	size_t b = at_idx(j, cell->size(), l2, c2);
	return NRef<R>{&o, a, cell, b};
}
template <class T, class U> inline bool operator==(const Cp<T> &a, const Cp<U> &b) { return a.id() == b.id(); }
template <class T, class U> inline bool operator!=(const Cp<T> &a, const Cp<U> &b) { return a.id() != b.id(); }
template <class T, class... A> inline Cp<T> mkcell(A &&...a) { return Cp<T>(new CellBox<T>(std::forward<A>(a)...)); }
inline std::vector<Cp<Error>> err_kids(const Error &e) { std::vector<Cp<Error>> r; if (e.kids) for (auto &k : *e.kids) r.push_back(mkcell<Error>(k)); return r; } // `e.errors` of an AggregateError
// N1 (D196): a list / dict field that a method hands out as a shared cell (`return self.items` put in a list element, a dict value, `?:`, `and`/`or`):
// the field owns a cell. `r()` is the value (every ordinary access), `cell()` the cell the VM would share. The copy of an object (omk, `$x`) makes a new
// cell with a copy of the value; storing a whole value into the field keeps the cell when nobody else holds it and makes a fresh one when somebody does
// (the VM gives the field a new list and the old holders keep the old one).
template <class V> struct FCell {
	Cp<V> c_ = mkcell<V>();
	FCell() = default;
	FCell(const FCell &o) : c_(mkcell<V>(*o.c_)) {}
	FCell &operator=(const FCell &o) { if (this != &o) c_ = mkcell<V>(*o.c_); return *this; }
	FCell &operator=(V v) { if (c_.use_count() == 1) *c_ = std::move(v); else c_ = mkcell<V>(std::move(v)); return *this; }
	FCell &operator=(const Cp<V> &c) { c_ = c; return *this; }
	V &r() const { return *c_; }
	const Cp<V> &cell() const { return c_; }
};
// A list, dict or set that an expression or a loop reads while calls inside it may give its variable or field a new value (`xs[f()]` where f runs `xs = []`): the VM stays on the
// old object. The reader pins the place; a whole store looks whether it is pinned and, if so, hands the old value to the pins. (A list for all threads: a task can move to another one.)
struct PinBase {
	const void *at;
	PinBase *prev = nullptr, *next = nullptr;
	static inline std::atomic<PinBase *> head{nullptr};
	static inline std::atomic_flag busy = ATOMIC_FLAG_INIT;
	struct Lock { Lock() { while (busy.test_and_set(std::memory_order_acquire)) {} } ~Lock() { busy.clear(std::memory_order_release); } };
	explicit PinBase(const void *p) : at(p) { Lock l; next = head.load(std::memory_order_relaxed); if (next) next->prev = this; head.store(this, std::memory_order_relaxed); }
	~PinBase() { Lock l; if (prev) prev->next = next; else head.store(next, std::memory_order_relaxed); if (next) next->prev = prev; }
	PinBase(const PinBase &) = delete;
	PinBase &operator=(const PinBase &) = delete;
};
template <class T> struct Pin : PinBase {
	T &x;
	std::shared_ptr<T> old;
	explicit Pin(T &v) : PinBase(&v), x(v) {}
	T &r() { return old ? *old : x; }
};
template <class T, class U> inline void rebind(T &x, U &&v) {
	if (__builtin_expect(!PinBase::head.load(std::memory_order_relaxed), 1)) { x = std::forward<U>(v); return; }
	T nv(std::forward<U>(v)); // (`v` may be x itself)
	std::shared_ptr<T> old;
	{
		PinBase::Lock l;
		for (PinBase *p = PinBase::head.load(std::memory_order_relaxed); p; p = p->next)
			if (p->at == &x) {
				if (!old) old = std::make_shared<T>(std::move(x));
				static_cast<Pin<T> *>(p)->old = old;
				p->at = nullptr;
			}
	}
	x = std::move(nv);
}
// ---------------------------------------------------------------------------------------------------- shared cells (docs/strict-mode-log-s4.md)
// A list element that is a string or a list is a shared cell: `[t]`, `append(t)`, `l[i] = t`, a slice, `sorted()` and `copy()` share the object
// (an in-place method through one name shows through the other); `let b := a`, a parameter and a loop variable copy the container (shallow).
template <class T> inline ys::Cp<T> mkc(T v) { return ys::mkcell<T>(std::move(v)); }
template <class T> inline Cp<T> ctag(const Cp<T> &p) { return p.cview(); }
// D217: the copy of a const container (returned, given to a non-const parameter, bound by `let`) holds const views of its elements, like the VM's copy of a const value
template <class T> struct is_handle : std::false_type {};
template <class T> struct is_handle<op<T>> : std::true_type {};
template <class T> struct is_handle<Cp<T>> : std::true_type {};
template <class T> inline T *ctag(T *p) { return p; } // a raw pointer is an object on the stack or a borrowed one: never a const view
template <class S, class = std::enable_if_t<is_handle<S>::value>> inline std::vector<S> ctag(const std::vector<S> &v) { std::vector<S> r; r.reserve(v.size()); for (const S &e : v) r.push_back(ctag(e)); return r; }
template <class T> inline const Cp<T> &wcm(const Cp<T> &c, const char *method, int line, int col) { // `l.append(v)` on a list held by a cell
	if (__builtin_expect(c.cv(), 0)) raise("ConstError", std::string("Cannot call mutating method '") + method + "' on const object", line, col);
	return c;
}
template <class T> inline Cp<T> wcm(Cp<T> &&p, const char *method, int line, int col) { wcm(static_cast<const Cp<T> &>(p), method, line, col); return std::move(p); } // a temporary: by value
template <class T> inline const Cp<T> &wci(const Cp<T> &c, int line, int col) { // `l[i] = v` on a list held by a cell
	if (__builtin_expect(c.cv(), 0)) raise("ConstError", "Cannot modify a const value", line, col);
	return c;
}
template <class T> inline Cp<T> wci(Cp<T> &&p, int line, int col) { wci(static_cast<const Cp<T> &>(p), line, col); return std::move(p); } // a temporary: by value
// A list whose elements can run a destructor (objects, cells holding them): they die first to last on every platform, like the VM (libc++'s std::vector destroys back to front)
template <class S> struct Lst : std::vector<S> {
	using B = std::vector<S>;
	using B::B;
	Lst() = default;
	Lst(const B &o) : B(o) {}
	Lst(B &&o) : B(std::move(o)) {}
	Lst(const Lst &) = default;
	Lst(Lst &&) = default;
	void ord() noexcept { if constexpr (!std::is_trivially_destructible<S>::value) for (auto &e : *this) e = S(); }
	void clear() noexcept { ord(); B::clear(); }
#ifndef __GLIBCXX__
	~Lst() { ord(); } // (the vector of libstdc++ destroys its elements first to last by itself)
#endif
	Lst &operator=(const Lst &) = default;
	Lst &operator=(Lst &&o) noexcept { if (this != &o) { ord(); B::operator=(std::move(static_cast<B &>(o))); } return *this; }
	Lst &operator=(std::initializer_list<S> il) { return *this = B(il); }
	Lst &operator=(B &&o) { ord(); B::operator=(std::move(o)); return *this; }
	Lst &operator=(const B &o) { B t(o); return *this = std::move(t); }
};
template <class S, class = std::enable_if_t<is_handle<S>::value>> inline Lst<S> ctag(const Lst<S> &v) { Lst<S> r; r.reserve(v.size()); for (const S &e : v) r.push_back(ctag(e)); return r; }
// 8J: a tuple that holds objects: its members die first to last on every platform (libc++'s std::tuple destroys back to front)
template <class... T> struct OT : std::tuple<T...> {
	using B = std::tuple<T...>;
	using B::B;
	OT() = default;
	OT(const OT &) = default;
	OT(OT &&) = default;
	void ord() noexcept { std::apply([](auto &...e) { ((e = std::decay_t<decltype(e)>()), ...); }, static_cast<B &>(*this)); }
	~OT() { ord(); }
	OT &operator=(const OT &o) { if (this != &o) { OT t(o); ord(); B::operator=(std::move(static_cast<B &>(t))); } return *this; }
	OT &operator=(OT &&o) noexcept { if (this != &o) { ord(); B::operator=(std::move(static_cast<B &>(o))); } return *this; }
};
} // namespace ys
namespace std {
#ifdef __GLIBCXX__
template <class T> struct __is_bitwise_relocatable<ys::held<T>, enable_if_t<is_trivially_copyable<ys::held<T>>::value>> : true_type {}; // a list of objects held in place grows by one block move
#endif
template <class... T> struct tuple_size<ys::OT<T...>> : std::integral_constant<std::size_t, sizeof...(T)> {};
template <std::size_t I, class... T> struct tuple_element<I, ys::OT<T...>> : std::tuple_element<I, std::tuple<T...>> {};
}
namespace ys {
template <class T> inline T &dr(const ys::Cp<T> &p) { return *p; }
template <class T> inline T dr(ys::Cp<T> &&p) { return *p; } // a pointer that is a temporary: read the value now
template <class T> inline T cp(const ys::Cp<T> &p) { return *p; } // an immutable element, by value
// Nest versioning (docs/native-optimisation-hunt.md B8, report D226): before a loop nest the emitter asks once whether every index the nest uses is inside its list; if so the
// innermost loops run with `atu`, else they run as written. These only answer yes or no: they never raise, and they read nothing a loop could have changed.
// D235: an index is an interval worked out at run time from the bounds of the loops around it. Every interval holds all values the expression can take in the nest (it may hold more).
struct Rg { i64 lo, hi; int st; }; // the values lo .. hi (both included); st 1: the expression is never evaluated (a loop with no turn, a condition that cannot hold); 2: nothing is known
constexpr Rg rg_bad{0, 0, 2}, rg_none{0, -1, 1};
inline Rg rg_at(i64 v) { return {v, v, 0}; }
inline Rg rg_mk(i64 lo, i64 hi) { return lo > hi ? rg_none : Rg{lo, hi, 0}; }
inline Rg rg2(Rg a, Rg b) { return a.st == 1 || b.st == 1 ? rg_none : rg_bad; } // the answer when one operand is not a plain interval
inline Rg rg_add(Rg a, Rg b) { i64 l, h; if (a.st | b.st) return rg2(a, b); if (__builtin_add_overflow(a.lo, b.lo, &l) || __builtin_add_overflow(a.hi, b.hi, &h)) return rg_bad; return {l, h, 0}; }
inline Rg rg_sub(Rg a, Rg b) { i64 l, h; if (a.st | b.st) return rg2(a, b); if (__builtin_sub_overflow(a.lo, b.hi, &l) || __builtin_sub_overflow(a.hi, b.lo, &h)) return rg_bad; return {l, h, 0}; }
inline Rg rg_mul(Rg a, Rg b) {
	i64 p, q, r, s;
	if (a.st | b.st) return rg2(a, b);
	if (__builtin_mul_overflow(a.lo, b.lo, &p) || __builtin_mul_overflow(a.lo, b.hi, &q) || __builtin_mul_overflow(a.hi, b.lo, &r) || __builtin_mul_overflow(a.hi, b.hi, &s)) return rg_bad;
	return {std::min(std::min(p, q), std::min(r, s)), std::max(std::max(p, q), std::max(r, s)), 0};
}
inline i64 fdivp(i64 a, i64 b) { i64 q = a / b; return q - (a % b < 0); } // floor `//` and `%` by a positive divisor
inline i64 modp(i64 a, i64 b) { i64 r = a % b; return r < 0 ? r + b : r; }
inline Rg rg_mod(Rg a, Rg b) { if (a.st | b.st) return rg2(a, b); if (b.lo <= 0) return rg_bad; return a.lo >= 0 && a.hi < b.lo ? a : Rg{0, b.hi - 1, 0}; }
inline Rg rg_div(Rg a, Rg b) { if (a.st | b.st) return rg2(a, b); if (b.lo <= 0) return rg_bad; return {std::min(fdivp(a.lo, b.lo), fdivp(a.lo, b.hi)), std::max(fdivp(a.hi, b.lo), fdivp(a.hi, b.hi)), 0}; }
inline Rg rg_min(Rg a, Rg b) { return a.st | b.st ? rg2(a, b) : Rg{std::min(a.lo, b.lo), std::min(a.hi, b.hi), 0}; }
inline Rg rg_max(Rg a, Rg b) { return a.st | b.st ? rg2(a, b) : Rg{std::max(a.lo, b.lo), std::max(a.hi, b.hi), 0}; }
inline Rg rg_or(Rg a, Rg b) { return a.st == 1 ? b : b.st == 1 ? a : a.st | b.st ? rg_bad : Rg{std::min(a.lo, b.lo), std::max(a.hi, b.hi), 0}; } // one of the two
// a loop variable: from a up to (not) b in positive steps / down to (not) b in negative steps
inline Rg rg_up(Rg a, Rg b, bool incl) { if (a.st | b.st) return rg2(a, b); if (!incl) { if (b.hi == INT64_MIN) return rg_none; b.hi--; } return rg_mk(a.lo, b.hi); }
inline Rg rg_down(Rg a, Rg b, bool incl) { if (a.st | b.st) return rg2(a, b); if (!incl) { if (b.lo == INT64_MAX) return rg_none; b.lo++; } return rg_mk(b.lo, a.hi); }
// what is left of a where `a < b` (`<=`, `>`, `>=`, `===`) holds
inline Rg rg_lt(Rg a, Rg b, bool incl) { if (a.st || b.st == 2) return a; if (b.st == 1) return rg_none; if (!incl) { if (b.hi == INT64_MIN) return rg_none; b.hi--; } return rg_mk(a.lo, std::min(a.hi, b.hi)); }
inline Rg rg_gt(Rg a, Rg b, bool incl) { if (a.st || b.st == 2) return a; if (b.st == 1) return rg_none; if (!incl) { if (b.lo == INT64_MAX) return rg_none; b.lo++; } return rg_mk(std::max(a.lo, b.lo), a.hi); }
inline Rg rg_eq(Rg a, Rg b) { return rg_gt(rg_lt(a, b, true), b, true); }
inline bool rg_ok(Rg a) { return a.st != 2; }
template <class T> inline bool rg_ty(Rg a) { return a.st == 1 || (a.st == 0 && a.lo >= (i64)std::numeric_limits<T>::min() && a.hi <= (i64)std::numeric_limits<T>::max()); } // a fixed-width result fits
inline Rg rg_once(Rg v, Rg n, Rg turns) { return v.st == 0 && n.st == 0 && n.lo == n.hi && v.lo >= 0 && v.hi < n.lo ? Rg{0, 0, 0} : turns; } // `u * n + v`: another element for every (u, v) when v is in 0 .. n - 1
inline Rg rg_once(Rg c, Rg turns) { return c.st == 0 && c.lo == c.hi ? Rg{0, 0, 0} : turns; }
inline bool rg_pos(Rg a, Rg b) { return a.st == 1 || b.st == 1 || (a.st == 0 && b.st == 0 && a.lo >= 0 && b.lo > 0); } // `a % b`, `a // b` as C++ has them
inline Rg rg_modb(Rg b) { return b.st ? b : b.lo <= 0 ? rg_bad : Rg{0, b.hi - 1, 0}; } // what `x % b` can be, whatever x is
// what `v += g` adds up to at most, when it runs in every turn of loops over these intervals
template <class... S> inline Rg rg_steps(Rg g, S... loops) {
	if (g.st == 1 || ((loops.st == 1) || ...)) return {0, 0, 0};
	if (g.st || ((loops.st != 0) || ...)) return rg_bad;
	i64 n = 1, lo, hi;
	bool big = false;
	((big = big || __builtin_sub_overflow(loops.hi, loops.lo, &lo) || __builtin_add_overflow(lo, 1, &lo) || __builtin_mul_overflow(n, lo, &n)), ...);
	if (big || __builtin_mul_overflow(std::min<i64>(g.lo, 0), n, &lo) || __builtin_mul_overflow(std::max<i64>(g.hi, 0), n, &hi)) return rg_bad;
	return {lo, hi, 0};
}
inline bool rg_in(Rg a, size_t n) { return a.st == 0 && a.lo >= 0 && (uint64_t)a.hi < n; }
// the turns of the loops around an access, at most: a question that has to look at more rows or elements than that is not worth asking and gets the answer no
inline i64 rg_turns(Rg a) { return a.st == 1 ? 0 : a.st == 2 ? 64 : (uint64_t)a.hi - (uint64_t)a.lo >= (1ull << 40) ? 1ll << 40 : a.hi - a.lo + 1; }
template <class... S> inline i64 rg_work(S... r) { i64 w = 1; ((w = std::min<i64>(w * std::min<i64>(rg_turns(r), 1 << 20), 1ll << 40)), ...); return w; }
template <class T> inline bool rg_fit(i64, const std::vector<T> &v, Rg a) { return a.st == 1 || rg_in(a, v.size()); }
template <class R, class... S> inline bool rg_fit(i64 work, const std::vector<Cp<R>> &v, Rg a, Rg b, S... rest) { // v[a][b].. for every a, b, .. of the intervals
	if (a.st == 1) return true;
	if (!rg_in(a, v.size()) || (a.hi != a.lo && a.hi - a.lo >= work)) return false;
	work /= a.hi - a.lo + 1;
	for (i64 r = a.lo; r <= a.hi; ++r) if (!rg_fit(work, *v[(size_t)r], b, rest...)) return false;
	return true;
}
// the row `v[i]`, or null when there is none (then the access that names it is never run: rg_fit was true)
template <class R> inline R *rowq(const std::vector<Cp<R>> &v, i64 i) { return (uint64_t)i < v.size() ? &*v[(size_t)i] : nullptr; }
template <class R> inline R *rowq(const std::vector<Cp<R>> *v, i64 i) { return v ? rowq(*v, i) : nullptr; }
// the interval of the elements v[a] (read once: only lists that no store of the nest can reach)
template <class T> inline Rg rg_el(i64 work, const std::vector<T> &v, Rg a) {
	if (a.st == 1) return rg_none;
	if (!rg_in(a, v.size()) || (a.hi != a.lo && a.hi - a.lo >= work)) return rg_bad;
	i64 lo = (i64)v[(size_t)a.lo], hi = lo;
	for (i64 k = a.lo + 1; k <= a.hi; ++k) { const i64 x = (i64)v[(size_t)k]; lo = std::min(lo, x); hi = std::max(hi, x); }
	return {lo, hi, 0};
}
// the interval of the elements v[a][b].. / of all elements; `work`: how many elements may be looked at
template <class T> inline Rg rg_els(i64 work, const std::vector<T> &v, Rg a) { return rg_el(work, v, a); }
template <class R, class... S> inline Rg rg_els(i64 work, const std::vector<Cp<R>> &v, Rg a, Rg b, S... rest) {
	if (a.st == 1) return rg_none;
	if (!rg_in(a, v.size()) || (a.hi != a.lo && a.hi - a.lo >= work)) return rg_bad;
	work /= a.hi - a.lo + 1;
	Rg r = rg_none;
	for (i64 k = a.lo; k <= a.hi && r.st != 2; ++k) r = rg_or(r, rg_els(work, *v[(size_t)k], b, rest...));
	return r;
}
template <class T> inline Rg rg_all(i64 work, const std::vector<T> &v) { return v.empty() ? rg_none : rg_el(work, v, {0, (i64)v.size() - 1, 0}); }
template <class R> inline Rg rg_all(i64 work, const std::vector<Cp<R>> &v) {
	if (v.empty()) return rg_none;
	if ((i64)v.size() > work) return rg_bad;
	work /= (i64)v.size();
	Rg r = rg_none;
	for (const auto &x : v) if ((r = rg_or(r, rg_all(work, *x))).st == 2) break;
	return r;
}
template <class R> inline Rg rg_len(i64 work, const std::vector<Cp<R>> &v, Rg a) { // the interval of `length(v[a])`
	if (a.st == 1) return rg_none;
	if (!rg_in(a, v.size()) || (a.hi != a.lo && a.hi - a.lo >= work)) return rg_bad;
	i64 lo = (i64)v[(size_t)a.lo]->size(), hi = lo;
	for (i64 r = a.lo + 1; r <= a.hi; ++r) { const i64 n = (i64)v[(size_t)r]->size(); lo = std::min(lo, n); hi = std::max(hi, n); }
	return {lo, hi, 0};
}
// the same indexes, and every element they name is in [lo, hi]
inline bool ix_vals(i64 lo, i64 hi, i64 work, const std::vector<i64> &v, Rg a) { const Rg e = rg_el(work, v, a); return e.st == 1 || (e.st == 0 && e.lo >= lo && e.hi <= hi); }
template <class R, class... S> inline bool ix_vals(i64 lo, i64 hi, i64 work, const std::vector<Cp<R>> &v, Rg a, Rg b, S... rest) {
	if (a.st == 1) return true;
	if (!rg_in(a, v.size()) || (a.hi != a.lo && a.hi - a.lo >= work)) return false;
	work /= a.hi - a.lo + 1;
	for (i64 r = a.lo; r <= a.hi; ++r) if (!ix_vals(lo, hi, work, *v[(size_t)r], b, rest...)) return false;
	return true;
}
// no row of t is a row of x (lists of rows share cells): a store into t cannot change what a scan of x found
template <class R> inline bool ix_apart(const std::vector<Cp<R>> &t, const std::vector<Cp<R>> &x) {
	std::vector<const void *> ids;
	ids.reserve(t.size());
	for (const Cp<R> &c : t) ids.push_back(c.id());
	std::sort(ids.begin(), ids.end());
	for (const Cp<R> &c : x) if (std::binary_search(ids.begin(), ids.end(), c.id())) return false;
	return true;
}
// flat lists: not the same list, not a row of it
template <class T> inline bool ix_apart(const std::vector<T> &t, const std::vector<T> &x) { return &t != &x; }
template <class T> inline bool ix_apart(const std::vector<T> &t, const std::vector<Cp<std::vector<T>>> &x) {
	for (const Cp<std::vector<T>> &c : x) if (&*c == &t) return false;
	return true;
}
template <class T> inline bool ix_apart(const std::vector<Cp<std::vector<T>>> &t, const std::vector<T> &x) { return ix_apart(x, t); }
template <class A, class B> inline bool ix_apart(const std::vector<A> &, const std::vector<B> &) { return true; } // lists of different element types
// `$x`: a deep copy
template <class T> inline const T &cv(const T &x) { return x; }
// the VM's deep copy keeps the sharing inside the copy: `$[x, x]` holds ONE new list twice (a memo of the cells met), and goes down to any depth
struct DMemo {
	struct E { void *np; void (*rel)(void *); };
	std::unordered_map<const void *, E> m;
	bool objs = true; // false: copy the cells only, share the objects (`list * n`)
	bool xf = false; // N7: a copy that crosses a task boundary (the VM's transferOut): objects go through ys_xfer, a `__copy__` hook runs instead of the copy (never `__clone__`)
	bool silent = false; // N7: the copies are a closure's captures: the VM never runs a destructor on them (they are kept to the end of the program and dropped silently)
	const void *nohook = nullptr; // the root object whose hook must not run (nothing else holds it: moved, not copied)
	void *om = nullptr; // the object memo (ys::Memo) of this copy, made when a list of objects is met
	void (*omdel)(void *) = nullptr;
	DMemo() = default;
	DMemo(const DMemo &) = delete;
	~DMemo() { for (auto &kv : m) kv.second.rel(kv.second.np); if (om) omdel(om); }
};
template <class T> inline T deep(const T &x, DMemo &) { return x; }
template <class S> inline std::vector<S> deep(const std::vector<S> &v, DMemo &m);
template <class T> inline ys::Cp<T> deep(const ys::Cp<T> &p, DMemo &m) {
	if (p.raw()->rc == 1) return ys::mkcell<T>(deep(*p, m)); // one owner, the one this copy came through: it cannot be met again, no need to remember it
	auto it = m.m.find(p.raw());
	if (it != m.m.end()) return ys::Cp<T>::from_raw(static_cast<CellBox<T> *>(it->second.np));
	auto np = ys::mkcell<T>();
	m.m[p.raw()] = {np.raw(), [](void *q) { auto *b = static_cast<CellBox<T> *>(q); if (--b->rc == 0) delete b; }};
	++np.raw()->rc;
	*np = deep(*p, m);
	return np;
}
template <class S> inline std::vector<S> deep(const std::vector<S> &v, DMemo &m) { std::vector<S> r; r.reserve(v.size()); for (const S &e : v) r.push_back(deep(e, m)); return r; }
template <class... T> inline std::variant<T...> deep(const std::variant<T...> &u, DMemo &m) { return std::visit([&](const auto &x) { return std::variant<T...>(std::in_place_type<std::decay_t<decltype(x)>>, deep(x, m)); }, u); } // a union with a list member: the list is copied (LT8B)
template <class T> inline T deep(const T &x) { DMemo m; return deep(x, m); }
// the VM's `*` copies the elements; `extend`, `+` and slices share them
template <class T> inline T cellcopy(const T &x) { return x; }
template <class T> inline ys::Cp<T> cellcopy(const ys::Cp<T> &p) { DMemo m; m.objs = false; return ys::mkcell<T>(deep(*p, m)); }
template <class S> inline std::vector<S> list_rep_c(const std::vector<S> &v, I n) {
	extern void check_rep(size_t, I);
	check_rep(v.size(), n);
	std::vector<S> r;
	if (n.v > 0 && !v.empty()) { r.reserve(v.size() * (size_t)n.v); for (i64 j = 0; j < n.v; j++) for (const S &e : v) r.push_back(cellcopy(e)); }
	return r;
}
template <class S> inline void list_extend_c(std::vector<S> &v, const std::vector<S> &o) { std::vector<S> t(o); v.insert(v.end(), t.begin(), t.end()); } // the elements are shared with `o` (the VM); the snapshot keeps `q.extend(q)` safe
template <class Sig> struct Fn;
template <class T> inline bool deq(const T &a, const T &b) { return a == b; }
template <class R, class... A> inline bool deq(const Fn<R(A...)> &a, const Fn<R(A...)> &b) { return a.id == b.id; } // a function value is equal to itself only (its identity)
template <class T> inline bool deq(const ys::Cp<T> &a, const ys::Cp<T> &b) { return deq(*a, *b); }
template <class S> inline bool leq(const std::vector<S> &a, const std::vector<S> &b) { return &a == &b || a == b; } // lists of floats: a list with a nan is equal to itself only (the VM looks at the identity first)
template <class S> inline bool deq(const std::vector<S> &a, const std::vector<S> &b) { if (&a == &b) return true; if (a.size() != b.size()) return false; for (size_t i = 0; i < a.size(); i++) if (!deq(a[i], b[i])) return false; return true; }
template <class T> inline bool dhas(const T &x, const std::vector<ys::Cp<T>> &v) { for (auto &e : v) if (deq(x, *e)) return true; return false; }
template <class S> inline void list_insert(std::vector<S> &v, i64 i, S x, int line, int col) { // list.insert(i, x): the VM does NOT clamp (probed): -len..len is valid, else IndexError
	i64 n = (i64)v.size();
	if (i < 0) i += n;
	if (i < 0 || i > n) raise_str_index("Index out of bounds", line, col);
	v.insert(v.begin() + i, std::move(x));
}
template <class S> inline std::vector<S> list_reversed(const std::vector<S> &v) { return std::vector<S>(v.rbegin(), v.rend()); }
template <class S> inline void list_reverse(std::vector<S> &v) { std::reverse(v.begin(), v.end()); }
template <class F, class T> inline T pick_max(F lt, std::initializer_list<T> xs) { T best = *xs.begin(); for (const T &x : xs) if (lt(best, x)) best = x; return best; } // the first of equals wins
template <class F, class T> inline T pick_min(F lt, std::initializer_list<T> xs) { T best = *xs.begin(); for (const T &x : xs) if (lt(x, best)) best = x; return best; }
template <class S> inline void list_sort_str(std::vector<S> &v) { std::stable_sort(v.begin(), v.end(), [](const S &a, const S &b) { return *a < *b; }); }
template <class V> inline bool lseq(const V &a, const V &b);
// `rows.sort(reverse, modify, cmp)` of a list of lists: the VM sorts a copy with stableSort and the comparator (the arguments are copies of the rows), reverses it for `reverse`, and replaces the list only when the sort finished
template <class S, class F> inline void list_sort_cells_cmp(std::vector<S> &v, const F &fn, bool rev, bool mod) {
	std::vector<S> e = v;
	if (e.size() > 1) {
		if (rev) stableSort(e, [&](const S &a, const S &b) { return fn(*b, *a); }); // descending and stable: equal elements keep their order
		else stableSort(e, [&](const S &a, const S &b) { return fn(*a, *b); });
	}
	if (mod) v = std::move(e);
}
template <class S, class F> inline void list_sort_less(std::vector<S> &v, const F &less) { std::vector<S> e = v; stableSort(e, less); v = std::move(e); } // by a __less__ hook: an error in it leaves the list as it was
template <class S> inline void list_sort_cells(std::vector<S> &v) { stableSort(v, [](const S &a, const S &b) { return lseq(*a, *b); }); }
template <class S> inline std::vector<S> list_sorted_str(const std::vector<S> &v) { std::vector<S> r(v); list_sort_str(r); return r; }

// ---------------------------------------------------------------------------------------------------- the bridge lock (N2, D197)
// A native program that runs several threads reaches the VM (library objects, `call_func`, `call_mod`, bigints are not VM code any more: they are plain private values) through ONE lock: every
// entry that can run interpreter or library code (and every free of a heap value, which may run a library object's __destruct__) holds it. Values, the collector list and the recursion guards are
// per thread (include/ylang/objects.hpp: g_hot, g_taskCtx); what the lock protects is what the interpreter keeps between calls: its environment, the module and class tables, the inline caches of
// shared code objects, library state. It is recursive per OS thread (a depth counter), and `Release` gives it back around anything that parks or runs y-- code of the program (the library's wait
// hook, a callback), so a task that waits in a library call never holds up the others, and a callback never holds the lock while it ticks or blocks. `g_on` is set by the task runtime before
// it starts a second thread (workers > 1 or Thread.start): until then every guard is one test of a plain bool.
#if !defined(_MSC_VER) && !defined(YLANG_BRIDGE_MT)
#define YLANG_BRIDGE_MT 1 // as include/ylang/objects.hpp: where the VM's per-task state is thread_local
#endif
namespace bridge {
extern bool g_on;
void enable(); // before a second thread runs: g_on, and the VM's counters and collector go to their several-thread mode
bool lock_slow();
void unlock_slow();
struct Guard {
	bool h = false;
	explicit Guard(bool need = true) { if (__builtin_expect(g_on, 0) && need) h = lock_slow(); }
	~Guard() { if (h) unlock_slow(); }
	Guard(const Guard &) = delete;
	Guard &operator=(const Guard &) = delete;
};
struct Release {
	int d = 0;
	Release() { if (__builtin_expect(g_on, 0)) d = unlock_all(); }
	~Release() { if (d) relock(d); }
	static int unlock_all();
	static void relock(int d);
};
} // namespace bridge
#define YS_BRIDGE ::ys::bridge::Guard ys_bridge_guard_
// ---------------------------------------------------------------------------------------------------- boxed values (the VM's own library, for everything that is not worth a native version)
class V {
public:
	void *p = nullptr;
	V();
	V(const V &o);
	V(V &&o) noexcept : p(o.p) { o.p = nullptr; }
	V &operator=(const V &o);
	~V();
	static V i(i64 x);
	static V I_(I x);
	static V f(double x);
	static V b(bool x);
	static V s(const std::string &x);
	static V li(const std::vector<i64> &x);
	static V lf(const std::vector<double> &x);
	static V lb(const std::vector<B8> &x);
	static V none();
	static V slice(const V &lo, const V &hi, const V &step); // the VM's slice object (a missing part is None)
	static V of(i64 x) { return i(x); }
	static V of(int x) { return i(x); } // a literal without a suffix
	static V of(std::conditional_t<std::is_same_v<i64, long>, long long, long> x) { return i(x); } // the other 64-bit type: a big literal is a `long` on macOS, where i64 is `long long`
	static V of(I x) { return I_(x); }
	static V of(double x) { return f(x); }
	static V of(bool x) { return b(x); }
	static V of(const B8 &x) { return b((bool)x); }
	static V of(const std::string &x) { return s(x); }
	static V of(const char *x) { return s(x); }
	static V of(const std::vector<i64> &x) { return li(x); }
	static V of(const std::vector<double> &x) { return lf(x); }
	static V of(const std::vector<B8> &x) { return lb(x); }
	static V newlist();
	static V native(std::function<V(const std::vector<V> &)> f); // a callable the VM's methods (map, sort_by...) can call
	static bool is_float(const V &v);
	static bool is_none(const V &v);
	static int tag(const V &v); // 0 None, 1 int, 2 BigInt, 3 float, 4 bool, 5 string, -1 anything else
	static V tup(const std::vector<V> &e); // a tuple value
	template <class... Ts> static V of(const std::tuple<Ts...> &t) { std::vector<V> e; std::apply([&](const auto &...x) { (e.push_back(of(x)), ...); }, t); return tup(e); } // a native tuple as the VM's
	static size_t tlen(const V &t);
	static V tat(const V &t, size_t i);
	static void push(V &list, const V &e);
	static size_t len(const V &list);
	static V at(const V &list, size_t i);
	static V dict_keys(const V &d);
	static V dict_vals(const V &d);
	static V newdict(); // an empty dict
	static void dict_put(V &d, const V &k, const V &v); // d[k] = v (insertion order)
	static std::string str(const V &v); // the VM's own printing of a value
};
I as_I(const V &v);
inline i64 as_int(const V &v, int sink, const char *name, int line, int col) { return to_int(as_I(v), sink, name, line, col); }
double as_f(const V &v);
bool as_b(const V &v);
std::string as_s(const V &v);
std::vector<i64> as_li(const V &v);
std::vector<double> as_lf(const V &v);
std::vector<B8> as_lb(const V &v);
// the VM's methods and functions, by name
V call_method(V &recv, const char *name, std::initializer_list<V> args, int line, int col);
V call_func(const char *name, std::initializer_list<V> args, int line, int col);
// N9 (report D206): int(str), float(str), f-string format specs, round: the VM's own rules on plain values, no bridge lock (src/strict_rt.cpp)
I bi_int_str(const std::string &s, int line, int col);
double bi_float_str(const std::string &s, int line, int col);
std::string bi_fmt_i(i64 n, const std::string &spec, int line, int col);
std::string bi_fmt_f(double d, const std::string &spec, int line, int col);
std::string bi_fmt_s(const std::string &s, const std::string &spec, int line, int col);
std::string bi_fmt_b(bool b, const std::string &spec, int line, int col);
I bi_round_i(double d, int line, int col);
double bi_round_f(double d, i64 digits, int line, int col);
I bi_floor(double d, int mode, const char *name, int line, int col);
V get_field(V &recv, const char *name, int line, int col); // a field of a library object (the kit's `properties`)
void set_field(V &recv, const char *name, const V &val, int line, int col); // `obj.name = val` of a library object: the VM's store (ConstError for a const object)
V reflect_ref(const V &v); // a const reference to a private copy of v: what the VM's __variable_pairs__ holds for a field
V make_ref(V &target); // a reference value to `target`, for a library's @x out-parameter; read the result back from `target`
V call_mod(const char *mod, const char *fn, std::initializer_list<V> args, int line, int col);
inline std::vector<ys::Cp<std::string>> strvec(const std::vector<std::string> &v) { // list[str] from a library result
	std::vector<ys::Cp<std::string>> r;
	r.reserve(v.size());
	for (const auto &s : v) r.push_back(ys::mkcell<std::string>(s));
	return r;
}
inline V tup_el(const ys::Cp<std::string> &x) { return V::s(*x); }
template <class T> inline V tup_el(const T &x) { return V::of(x); }
template <class T> inline V tup_from(const std::vector<T> &v) { std::vector<V> e; e.reserve(v.size()); for (const auto &x : v) e.push_back(tup_el(x)); return V::tup(e); } // a list as the VM's tuple
int json_kind(const V &v); // 0 None, 1 bool, 2 int, 3 bigint, 4 float, 5 str, 6 list, 7 dict (-1: not a JSON value)
bool in_range(const V &item, const V &range); // `x is in r` for a range value
struct RngInfo { double s, e, st; bool incl, isF; };
RngInfo range_info(const V &range); // the fields of the VM's RangeObject (a loop over a range value, LT2)
V get_mod(const char *mod, const char *name);
V range_v(std::initializer_list<V> startEndStep, bool startInclusive, bool endInclusive, int line, int col); // `a..b` as a value: the VM's OP_BUILD_RANGE
// ---------------------------------------------------------------------------------------------------- fixed-width numbers (docs/strict-mode-log-fixed.md)
// int8_t .. uint64_t (`int64_t` / `uint64_t` for the 64-bit kinds), float, double. Every operation is the VM's (src/fixed.cpp): a result that does not fit raises OverflowError
// with the VM's text. Overflow is detected with the compiler builtins (never by letting a signed value wrap). `YS_FX_RELEASE` (a `--release` build): the same operations wrap, as the VM's do.
namespace fx {
// `ptr` (docs/ffi.md): an address held as a number nobody may do arithmetic on; only === / !== and printing
struct Ptr {
	uintptr_t v = 0;
	Ptr() = default;
	constexpr explicit Ptr(uintptr_t x) : v(x) {}
	bool operator==(const Ptr &o) const { return v == o.v; }
	bool operator!=(const Ptr &o) const { return v != o.v; }
};
inline std::string fmt_ptr(Ptr p) {
	char b[40];
	std::snprintf(b, sizeof b, "ptr(0x%llx)", (unsigned long long)p.v);
	return b;
}
template <class T> struct kd;
template <> struct kd<Ptr> { static constexpr uint8_t v = FW_PTR; };
template <> struct kd<int8_t> { static constexpr uint8_t v = FW_I8; };
template <> struct kd<int16_t> { static constexpr uint8_t v = FW_I16; };
template <> struct kd<int32_t> { static constexpr uint8_t v = FW_I32; };
template <> struct kd<int64_t> { static constexpr uint8_t v = FW_I64; };
template <> struct kd<uint8_t> { static constexpr uint8_t v = FW_U8; };
template <> struct kd<uint16_t> { static constexpr uint8_t v = FW_U16; };
template <> struct kd<uint32_t> { static constexpr uint8_t v = FW_U32; };
template <> struct kd<uint64_t> { static constexpr uint8_t v = FW_U64; };
template <> struct kd<float> { static constexpr uint8_t v = FW_F32; };
template <> struct kd<double> { static constexpr uint8_t v = FW_F64; };
template <class T> constexpr bool isf = std::is_floating_point<T>::value;
std::string fmt_f32(float x);
inline std::string fmt_f64(double x) { return fmt_f(x); }
template <class T> inline std::string sh(T v) { if constexpr (isf<T>) return fmt_f((double)v); else return fwI128ToString((y_i128)v); }
template <class T> inline std::string fmt(T v) { if constexpr (std::is_same_v<T, Ptr>) return fmt_ptr(v); else if constexpr (std::is_same_v<T, float>) return fmt_f32(v); else if constexpr (std::is_same_v<T, double>) return fmt_f64(v); else return sh(v); }
template <class T> [[noreturn]] inline void ovf(const char *op, T a, T b, int l, int c) { raise("OverflowError", fwArithOverflowMsg(kd<T>::v, op, sh(a), sh(b)), l, c); }
template <class T> [[noreturn]] inline void ovf128(uint8_t k, const char *op, T a, T b, int l, int c) { raise("OverflowError", fwArithOverflowMsg(k, op, sh(a), sh(b)), l, c); }
template <class T> inline T wrap128(y_i128 r) { return (T)(typename std::make_unsigned<T>::type)(y_u128)r; }
#ifdef YS_FX_RELEASE
#define YS_FX_OVF(...) ((void)0)
#else
#define YS_FX_OVF(...) __VA_ARGS__
#endif
template <class T> inline T add(T a, T b, int l, int c) {
	if constexpr (isf<T>) return a + b;
	else { T r; if (__builtin_expect(__builtin_add_overflow(a, b, &r), 0)) YS_FX_OVF(ovf("+", a, b, l, c)); return r; }
}
template <class T> inline T sub(T a, T b, int l, int c) {
	if constexpr (isf<T>) return a - b;
	else { T r; if (__builtin_expect(__builtin_sub_overflow(a, b, &r), 0)) YS_FX_OVF(ovf("-", a, b, l, c)); return r; }
}
template <class T> inline T mul(T a, T b, int l, int c) {
	if constexpr (isf<T>) return a * b;
	else { T r; if (__builtin_expect(__builtin_mul_overflow(a, b, &r), 0)) YS_FX_OVF(ovf("*", a, b, l, c)); return r; }
}
template <class T> inline T neg(T a, int l, int c) { // signed kinds and floats (the checker refuses an unsigned one)
	if constexpr (isf<T>) return -a;
	else { T r; if (__builtin_expect(__builtin_sub_overflow((T)0, a, &r), 0)) YS_FX_OVF(raise("OverflowError", fwNegOverflowMsg(kd<T>::v, sh(a)), l, c)); return r; }
}
template <class T> inline double divf(T a, T b, int l, int c) { // `/` is a float64
	if ((double)b == 0.0) raise_zero_div(l, c);
	return (double)a / (double)b;
}
template <class T> inline int64_t fdiv(T a, T b, int l, int c) { // `//` of two ints is an int64
	if (b == 0) raise_zero_div(l, c);
	if constexpr (std::is_unsigned_v<T>) {
		const uint64_t r = (uint64_t)a / b;
		if (r > (uint64_t)INT64_MAX) YS_FX_OVF(ovf128(FW_I64, "//", a, b, l, c));
		return (int64_t)r;
	} else {
		const int64_t p = a, q = b;
		if (q == -1) {
			if (p == INT64_MIN) { YS_FX_OVF(ovf128(FW_I64, "//", a, b, l, c)); return p; }
			return -p;
		}
		return p / q - (p % q != 0 && (p < 0) != (q < 0));
	}
}
template <class T> inline T mod(T a, T b, int l, int c) {
	if constexpr (isf<T>) {
		if ((double)b == 0.0) raise_zero_mod(l, c);
		double p = (double)a, q = (double)b, r = std::fmod(p, q);
		return (T)((r != 0 && ((r < 0) != (q < 0))) ? r + q : r);
	} else {
		if (b == 0) raise_zero_mod(l, c);
		if constexpr (std::is_unsigned_v<T>) return (T)(a % b);
		else {
			if (b == -1) return 0; // the smallest value % -1 traps in C++
			const T r = (T)(a % b);
			return r != 0 && (r < 0) != (b < 0) ? (T)(r + b) : r;
		}
	}
}
template <class T> inline T pw(T a, T b, int l, int c) { // floats, unsigned ints (and signed ints whose exponent the emitter knows is not negative)
	if constexpr (isf<T>) {
		if ((double)a == 0.0 && (double)b < 0) raise("DivisionByZeroError", "Division by zero: 0 cannot be raised to a negative power", l, c);
		return (T)std::pow((double)a, (double)b);
	} else {
		y_i128 base = a, e = b, r = 1;
		bool bad = false;
		while (e) {
			if ((e & 1) && y128_mul_overflow(r, base, &r)) { bad = true; break; }
			e >>= 1;
			if (e && y128_mul_overflow(base, base, &base)) { bad = true; break; }
		}
		if (bad) {
			r = (y_i128)1 << 126;
#ifdef YS_FX_RELEASE
			y_u128 acc = 1, bs = (y_u128)(y_i128)a; // the low bits of the true power
			for (y_i128 ee = b; ee; ee >>= 1) { if (ee & 1) acc *= bs; bs *= bs; }
			r = (y_i128)acc;
#endif
		}
		if (!fwFits(kd<T>::v, r)) { YS_FX_OVF(ovf("**", a, b, l, c)); return wrap128<T>(r); }
		return (T)r;
	}
}
template <class T> inline T shl(T a, T b, int l, int c) {
	if (b < 0) raise("ValueError", "Negative shift count", l, c);
	const bool in = (uint64_t)b < sizeof(T) * 8;
	const T r = in ? (T)((uint64_t)a << b) : (T)0; // the low bits
	if (in ? (T)(r >> b) != a : a != 0) YS_FX_OVF(ovf("<<", a, b, l, c));
	return r;
}
template <class T> inline T shr(T a, T b, int l, int c) {
	if (b < 0) raise("ValueError", "Negative shift count", l, c);
	return (T)((uint64_t)b < sizeof(T) * 8 ? a >> b : a < 0 ? -1 : 0);
}
template <class T> inline T band(T a, T b) { return (T)(a & b); }
template <class T> inline T bor(T a, T b) { return (T)(a | b); }
template <class T> inline T bxor(T a, T b) { return (T)(a ^ b); }
template <class T> inline T bnot(T a) { return (T)~a; }
// ordering across kinds: exact (two ints of any kinds compare as 128-bit integers)
template <class A, class B> inline bool lt(A a, B b) { if constexpr (isf<A> || isf<B>) return (double)a < (double)b; else return (y_i128)a < (y_i128)b; }
template <class A, class B> inline bool le(A a, B b) { if constexpr (isf<A> || isf<B>) return (double)a <= (double)b; else return (y_i128)a <= (y_i128)b; }
// the explicit conversion `uint8(x)` / `float32(x)` from a fixed-width number, an int or a bool; a float or a float kind source is `S` = double / float
template <class T, class S> inline T ctor(S v, int l, int c) {
	if constexpr (isf<T>) {
		double d = (double)v;
		if constexpr (std::is_same_v<T, float>) if (std::isfinite(d) && std::fabs(d) > (double)FLT_MAX) raise("OverflowError", fwCtorOverflowMsg(FW_F32, fmt_f(d)), l, c);
		return (T)d;
	} else if constexpr (isf<S>) {
		double d = (double)v;
		if (std::isnan(d)) raise("ValueError", std::string("Cannot convert nan to ") + fwName(kd<T>::v), l, c);
		if (std::isinf(d) || std::fabs(d) >= 1.7e38) raise("OverflowError", fwCtorOverflowMsg(kd<T>::v, fmt_f(d)), l, c);
		y_i128 i = (y_i128)d;
		if (!fwFits(kd<T>::v, i)) raise("OverflowError", fwCtorOverflowMsg(kd<T>::v, fmt_f(d)), l, c);
		return (T)i;
	} else {
		y_i128 i = v;
		if (!fwFits(kd<T>::v, i)) raise("OverflowError", fwCtorOverflowMsg(kd<T>::v, fwI128ToString(i)), l, c);
		return (T)i;
	}
}
inline I u64_to_I(uint64_t v) { return v <= (uint64_t)INT64_MAX ? mk((i64)v) : big_lit(std::to_string(v).c_str()); }
// the Rust-style methods: a op b in exact arithmetic, then wrapped / clamped / flagged
template <class T> struct Arith { T wrap, sat; bool over; };
template <class T> inline Arith<T> arith(char op, T a, T b) {
	y_i128 x = a, y = b, r = 0, wr = 0;
	bool haveWrap = false;
	switch (op) {
	case '+': r = x + y; break;
	case '-': r = x - y; break;
	case '*': if (y128_mul_overflow(x, y, &r)) { r = (y_i128)1 << 126; wr = (y_i128)((y_u128)x * (y_u128)y); haveWrap = true; } break; // the low bits of the true product
	case 'n': r = -x; break;
	default: break;
	}
	Arith<T> o;
	o.over = !fwFits(kd<T>::v, r);
	o.wrap = wrap128<T>(haveWrap ? wr : r);
	o.sat = (T)(r < fwMin(kd<T>::v) ? fwMin(kd<T>::v) : r > fwMax(kd<T>::v) ? fwMax(kd<T>::v) : r);
	return o;
}
template <class T, class C> inline Arith<T> arith_shl(T a, C n, int l, int c) { // the count is any non-negative int: reduced modulo the width
	y_i128 cnt = n;
	if (cnt < 0) raise("ValueError", "Negative shift count", l, c);
	if (cnt > 4096) cnt = 4096;
	int bits = fwBits(kd<T>::v);
	unsigned sh2 = (unsigned)(cnt % bits);
	Arith<T> o;
	o.wrap = wrap128<T>((y_i128)((y_u128)(y_i128)a << sh2));
	o.sat = o.wrap;
	o.over = cnt >= bits;
	return o;
}
// a fixed-width number as the VM's Value (a library call), and back
V vfx(uint8_t kind, int64_t bits);
V vfxf(uint8_t kind, double d);
int64_t as_fx_bits(const V &v);
double as_fx_d(const V &v);
template <class T> inline V to_v(T x) { if constexpr (std::is_same_v<T, Ptr>) return vfx(FW_PTR, (int64_t)x.v); else if constexpr (isf<T>) return vfxf(kd<T>::v, (double)x); else return vfx(kd<T>::v, (int64_t)(uint64_t)(y_u128)(y_i128)x); }
template <class T> inline T from_v(const V &v) { if constexpr (std::is_same_v<T, Ptr>) return Ptr((uintptr_t)as_fx_bits(v)); else if constexpr (isf<T>) return (T)as_fx_d(v); else return (T)as_fx_bits(v); }
} // namespace fx
#define YS_FX_PRINT(T) inline std::string fmt_x(T v) { return fx::fmt<T>(v); } inline std::string dfmt(T v) { return fx::fmt<T>(v); } inline bool tv(T v) { return v != 0; }
inline std::string fmt_x(fx::Ptr v) { return fx::fmt_ptr(v); }
inline std::string dfmt(fx::Ptr v) { return fx::fmt_ptr(v); }
inline bool tv(fx::Ptr v) { return v.v != 0; }
YS_FX_PRINT(int8_t) YS_FX_PRINT(int16_t) YS_FX_PRINT(int32_t) YS_FX_PRINT(uint8_t) YS_FX_PRINT(uint16_t) YS_FX_PRINT(uint32_t) YS_FX_PRINT(uint64_t) YS_FX_PRINT(float)
#undef YS_FX_PRINT
// a list of fixed-width numbers: std::vector of the C++ type (uint8_t lists hold U8: a vector<unsigned char> is the list[bool] type); int64 / float64 lists are not native
namespace fx {
struct U8 { uint8_t v; U8() = default; constexpr U8(uint8_t x) : v(x) {} constexpr operator uint8_t() const { return v; } };
struct I64 { int64_t v; I64() = default; constexpr I64(int64_t x) : v(x) {} constexpr operator int64_t() const { return v; } }; // list[int64]: its own element type, so it is not the plain int list
struct F64 { double v; F64() = default; constexpr F64(double x) : v(x) {} constexpr operator double() const { return v; } }; // list[float64]: not the plain float list
template <class T> struct elem { using type = T; };
template <> struct elem<uint8_t> { using type = U8; };
template <> struct elem<int64_t> { using type = I64; };
template <> struct elem<double> { using type = F64; };
template <class T> using Elem = typename elem<T>::type;
template <class T> struct base_of { using type = T; };
template <> struct base_of<U8> { using type = uint8_t; };
template <> struct base_of<I64> { using type = int64_t; };
template <> struct base_of<F64> { using type = double; };
template <class T> using base_t = typename base_of<T>::type;
template <class T> constexpr bool is_lx = std::is_same_v<T, int8_t> || std::is_same_v<T, int16_t> || std::is_same_v<T, int32_t> || std::is_same_v<T, U8> || std::is_same_v<T, I64> || std::is_same_v<T, F64> || std::is_same_v<T, uint16_t> || std::is_same_v<T, uint32_t> || std::is_same_v<T, uint64_t> || std::is_same_v<T, float>;
template <class T> inline std::string fmt_list(const std::vector<T> &v) {
	using B = base_t<T>;
	std::string r = "[";
	for (size_t i = 0; i < v.size(); i++) { if (i) r += ", "; r += fmt<B>((B)v[i]); }
	return r + "]";
}
} // namespace fx
template <class T, class = std::enable_if_t<fx::is_lx<T>>> inline V vof(const std::vector<T> &x) { V r = V::newlist(); for (auto &e : x) V::push(r, fx::to_v<fx::base_t<T>>((fx::base_t<T>)e)); return r; }
template <class T, class = std::enable_if_t<fx::is_lx<T>>> inline void read_back(const V &v, std::vector<T> &dst) {
	size_t n = V::len(v);
	std::vector<T> r;
	r.reserve(n);
	for (size_t i = 0; i < n; i++) r.push_back((T)fx::from_v<fx::base_t<T>>(V::at(v, i)));
	dst = std::move(r);
}
V binop(int tok, const V &a, const V &b, int line, int col);
// `bytes` (docs/bytes-type.md): the VM's own BytesObject held as a ys::V; only operations that never change it are emitted (a program that changes one is refused)
V vm_index(const V &base, const V &idx, int line, int col);									 // base[i]: a uint8 (as a V)
V vm_slice(const V &base, const V &lo, const V &hi, const V &step, int line, int col); // base[lo:hi:step]; None for a missing part
bool vm_ord(int mode, const V &a, const V &b);													 // < <= > >= on two bytes (0 1 2 3)
bool vm_streq(const V &a, const V &b);																 // ===
// a typed `bytes` value: the VM's BytesObject in a ys::V whose C++ copy is a new object (a bind copies, `@` is a C++ reference), as ys::Vec does for vectors
V enforce_spec(const V &v, const char *spec, int line, int col); // a value stored into a place of a union type written as `spec`: the VM's enforceType
V wide_store(const V &v, std::initializer_list<int> alts); // a value stored into a `T | bigint` place (alts: the fixed kinds in order, -1 = bigint)
V bytes_dup(const V &v);
struct Bytes {
	V v;
	Bytes() {}
	Bytes(V x) : v(std::move(x)) {}
	Bytes(const Bytes &o) : v(bytes_dup(o.v)) {}
	Bytes(Bytes &&o) noexcept : v(std::move(o.v)) {}
	Bytes &operator=(const Bytes &o) { if (this != &o) v = bytes_dup(o.v); return *this; }
	Bytes &operator=(Bytes &&o) noexcept { if (this != &o) v = o.v; return *this; }
	operator const V &() const { return v; }
};
void bytes_store(V &b, const V &idx, const V &val, int line, int col);					  // `b[i] = v` (the VM's checks and errors)
void bytes_slice_store(V &b, const V &lo, const V &hi, const V &step, const V &val, int line, int col); // `b[a:b] = x`
bool bytes_has(const V &x, const V &b);																			  // `x is in b`
int64_t bytes_len(const V &b);
V bytes_at(const V &b, int64_t i); // element i (in range) as a uint8 V
bool bytes_truthy(const V &b);
// LT3: a vector value (the VM's own VectorObject, held as a ys::V). A bind copies the object, as the VM's `let` / parameter / assignment do: the C++ copy of a Vec is a new VectorObject
V vec_dup(const V &v);
struct Vec {
	V v;
	Vec() {}
	explicit Vec(V x) : v(std::move(x)) {}
	Vec(const Vec &o) : v(vec_dup(o.v)) {}
	Vec(Vec &&o) noexcept : v(std::move(o.v)) {}
	Vec &operator=(const Vec &o) { if (this != &o) v = vec_dup(o.v); return *this; }
	Vec &operator=(Vec &&o) noexcept { if (this != &o) v = o.v; return *this; }
};
Vec vec_new(const std::vector<V> &elems);
V xfer_v(const V &x); // N10: a VM value leaves its task: the VM's transferOut (a copy; TransferError for what cannot cross, e.g. a FileStream), src/strict_rt.cpp
inline V deep(const V &x, DMemo &m) { return m.xf ? xfer_v(x) : x; }
inline Bytes deep(const Bytes &x, DMemo &m) { return m.xf ? Bytes(xfer_v(x.v)) : x; }
inline Vec deep(const Vec &x, DMemo &m) { return m.xf ? Vec(xfer_v(x.v)) : x; }

int64_t vec_len(const Vec &v);
V vec_at(const Vec &v, int64_t i, int line, int col);	// `v[i]`: the VM's checks and errors
void vec_set(Vec &v, int64_t i, const V &x, int line, int col); // `v[i] = x`
bool vec_has(const V &x, const Vec &v); // `x is in v`
// LT3: a tuple that holds lists (the VM's TupleObject in a ys::V; the elements are the VM's lists, const unless the tuple came from `$`)
V tl_new(const std::vector<V> &elems, bool isConst);
V tl_deep(const V &t); // `$t`
void tl_sync(const V &t, int64_t i, const V &list); // 8H: the list at index i of t takes the contents of `list` (the variable that the VM shares with the tuple)
V tl_copy(const V &t); // `let u := t`
V tl_at(const V &t, int64_t i, int line, int col); // `t[i]`: an element of a const tuple is const
V tl_call(const V &t, int64_t i, const char *name, std::initializer_list<V> args, int line, int col); // an in-place method of a list element
bool tl_has(const V &x, const V &t); // `x is in t`
bool vec_ord(int mode /*0 < 1 <= 2 > 3 >=*/, const V &a, const V &b, int line, int col); // OP_LT / OP_LTE / OP_GT / OP_GTE on two vectors (the VM orders them by length of the vector)
int64_t vec_geti(const Vec &v, int64_t i, int line, int col); // `v[i]` of an int vector (an element that is not a small int: internal error)
double vec_getf(const Vec &v, int64_t i, int line, int col);
int64_t vec_small(I x, int line, int col); // an int that is stored into a vector must fit 64 bits (vector elements are held as the VM holds them, but read as int64_t)
V vec_vcall(int tok, const V &a, const V &b, int line, int col); // an operator on a vector and a vector / number
void read_back(const V &v, std::string &dst);
void read_back(const V &v, std::vector<i64> &dst);
void read_back(const V &v, std::vector<double> &dst);
void read_back(const V &v, std::vector<B8> &dst);
inline void read_back(const V &v, V &dst) { dst = v; } // D210: a parameter or result of a library class (an Http.Request handed to a handler) stays the VM's own object
// lists of cells (strings and lists as elements) cross the boundary element by element
// ---------------------------------------------------------------------------------------------------- `int | float` (docs/strict-mode-log-s8.md)
// A number that is an int (possibly a BigInt, held as an I) or a float; every operator picks the VM's rule for the pair of kinds that meet.
struct Num {
	bool isF = false;
	I i{0, nullptr};
	double f = 0;
	Num() {}
	Num(int64_t v) : i{v, nullptr} {}
	Num(double d) : isF(true), f(d) {}
	Num(I x) : i(x) {} // takes the box
	Num(const Num &o) : isF(o.isF), i(clone(o.i)), f(o.f) {}
	Num(Num &&o) noexcept : isF(o.isF), i(o.i), f(o.f) { o.i = I{0, nullptr}; }
	Num &operator=(const Num &o) { if (this != &o) { Num t(o); std::swap(isF, t.isF); std::swap(i, t.i); std::swap(f, t.f); } return *this; }
	Num &operator=(Num &&o) noexcept { if (this != &o) { if (i.b) big_free(i.b); isF = o.isF; i = o.i; f = o.f; o.i = I{0, nullptr}; } return *this; }
	~Num() { if (i.b) big_free(i.b); }
};
// 8M: the int of a Num cell as an owning int (IOwn adds no member to I): a typed bigint reference into a list[bigint | int]
inline IOwn &num_iown(Num &n) { if (n.isF) raise("TypeError", "internal: a float where an int was expected", 0, 0); return static_cast<IOwn &>(n.i); }
template <class L> struct BigWB { // 8D: `for @x in <list[bigint]>`: x is a copy; the slot takes it back when the round ends
	L &l; size_t i; const IOwn &v;
	BigWB(L &l_, size_t i_, const IOwn &v_) : l(l_), i(i_), v(v_) {}
	~BigWB() { if (i < l.size()) l[i] = mkc<Num>(Num(clone(v))); }
};
Num nbin(int op, const Num &a, const Num &b, int line, int col); // the VM's operator for these two kinds
bool ncmp(int op /*0 < 1 <= 2 > 3 >=*/, const Num &a, const Num &b);
bool nstrict(const Num &a, const Num &b); // `===`: the same kind and the same value
inline bool operator==(const Num &a, const Num &b) { return nstrict(a, b); }
bool ntruthy(const Num &a);
Num nneg(const Num &a);
std::string fmt_num(const Num &a);
inline Num num_store(const Num &a) { if (a.isF || !a.i.b) return a; return Num(slow_tof(clone(a.i))); }
inline Num num_store(I a) { if (!a.b) return Num(a); return Num(slow_tof(a)); }
inline double num_f(const Num &a) { if (__builtin_expect(!a.isF, 0)) raise("TypeError", "internal: an int where a float was expected", 0, 0); return a.f; }
inline double num_tof(const Num &a) { return a.isF ? a.f : tof(clone(a.i)); } // an `int | float` stored into a float place
inline I num_I(const Num &a) { if (__builtin_expect(a.isF, 0)) raise("TypeError", "internal: a float where an int was expected", 0, 0); return clone(a.i); }
inline int64_t num_ll(const Num &a) { if (__builtin_expect(a.isF || a.i.b, 0)) raise("TypeError", "internal: not a small int", 0, 0); return a.i.v; }
template <class T> inline V vof(const T &x) { return V::of(x); }
template <class... T> inline V vof(const std::tuple<T...> &t) { std::vector<V> e; std::apply([&](const auto &...x) { (e.push_back(vof(x)), ...); }, t); return V::tup(e); }
inline V vof(const Num &n) { return n.isF ? V::f(n.f) : V::I_(clone(n.i)); }
// a union of scalars that has no cheaper kind (`int | str`, `int | bool`, `int | float | str`, `int | str | None`): one std::variant per union type, the alternatives in the checker's
// fixed order (None = std::monostate), so `int | str` and `str | int` are one C++ type. Every operation is the VM's (through V for the rare pairs, direct for the same-kind pairs).
inline V vof(std::monostate) { return V::none(); }
template <class T> inline V vof(const ys::Cp<T> &p); // (defined below; a list member of a union is a Cp)
template <class T> inline V vof(const std::optional<T> &x) { return x ? vof(*x) : V::none(); }
template <class... T> inline V vof(const std::variant<T...> &u) { return std::visit([](const auto &x) { return vof(x); }, u); }
inline bool utruthy_x(std::monostate) { return false; }
inline bool utruthy_x(const std::string &x) { return !x.empty(); }
inline bool utruthy_x(i64 x) { return x != 0; }
inline bool utruthy_x(const Num &x) { return ntruthy(x); }
inline bool utruthy_x(double x) { return x != 0.0; }
inline bool utruthy_x(bool x) { return x; }
template <class T> inline bool utruthy_x(const ys::Cp<T> &x) { return !x->empty(); } // LT8B: a list, dict or set member of a union
template <class... T> inline bool utruthy_x(const std::tuple<T...> &) { return sizeof...(T) != 0; }
template <class... T> inline bool utruthy(const std::variant<T...> &u) { return std::visit([](const auto &x) { return utruthy_x(x); }, u); }
inline std::string fmt_ux(std::monostate) { return "None"; }
inline std::string fmt_ux(const std::string &x) { return x; }
inline std::string fmt_ux(i64 x) { return std::to_string(x); }
inline std::string fmt_ux(const Num &x) { return fmt_num(x); }
inline std::string fmt_ux(double x) { return fmt_f(x); }
inline std::string fmt_ux(bool x) { return x ? "true" : "false"; }
template <class T> struct CellFmt; // the text of a list / dict / set member of a union (specialised after fmt_set and fmt_d)
template <class T> inline std::string fmt_ux(const ys::Cp<T> &x) { return CellFmt<T>::f(*x); }
template <class... T> inline std::string fmt_ux(const std::tuple<T...> &x) { return V::str(vof(x)); } // LT8E: a tuple member of a union
template <class T> inline std::string fmt_o(const op<T> &p); // defined below
template <class T> inline std::string fmt_ux(const op<T> &x) { return fmt_o(x); } // LT8K: an object member of a union (a null handle is None)
template <class... T> inline std::string fmt_un(const std::variant<T...> &u) { return std::visit([](const auto &x) { return fmt_ux(x); }, u); }
bool ucmp_v(int tok, const V &a, const V &b, int line, int col); // the VM's comparison operator (a TokenType value) as a bool
template <class T> inline V uv(const T &x) { return vof(x); }
template <class A, class B> inline bool ucmp(int tok, const A &a, const B &b, int line, int col) { return ucmp_v(tok, uv(a), uv(b), line, col); }
// the operators of two union operands (or a union and a scalar of one of its alternatives) without the boxed value: `===` is the same alternative and the same value,
// `==` is the truthiness of both (the VM's rule). Every other operator goes through the VM's own (ucmp).
template <class T> struct is_var : std::false_type {};
template <class... T> struct is_var<std::variant<T...>> : std::true_type {};
template <class T> inline bool ueq_val(const T &a, const T &b) { return a == b; }
template <class T> inline bool ueq_val(const ys::Cp<std::vector<T>> &a, const ys::Cp<std::vector<T>> &b) { return *a == *b; } // a list member: by value
inline bool ueq_cross(const Num &n, i64 v) { return !n.isF && !n.i.b && n.i.v == v; } // 8L: a bigint member holding a small value is `===` to the int of the same value (the VM's BigInt and Int compare by value)
template <class X, class B> inline bool ueq_one(const X &x, const B &b) {
	if constexpr (is_var<B>::value) return std::visit([&](const auto &y) { return ueq_one(x, y); }, b);
	else if constexpr (std::is_same_v<X, B>) return ueq_val(x, b);
	else if constexpr (std::is_same_v<X, Num> && std::is_same_v<B, i64>) return ueq_cross(x, b);
	else if constexpr (std::is_same_v<X, i64> && std::is_same_v<B, Num>) return ueq_cross(b, x);
	else return false;
}
template <class A, class B> inline bool ueq(const A &a, const B &b) {
	if constexpr (is_var<A>::value) return std::visit([&](const auto &x) { return ueq_one(x, b); }, a);
	else return ueq_one(a, b);
}
inline bool ut(std::monostate) { return false; }
template <class T> inline std::enable_if_t<!is_var<T>::value, bool> ut(const T &x) { return utruthy_x(x); }
template <class... T> inline bool ut(const std::variant<T...> &u) { return utruthy(u); }
template <class A, class B> inline bool utreq(const A &a, const B &b) { return ut(a) == ut(b); }
// `===`: the same alternative and the same value (std::variant's own ==)
template <class... T> inline bool ustrict(const std::variant<T...> &a, const std::variant<T...> &b) { return ueq(a, b); }
// the value of a union read back from the VM's own value
template <class... T> inline void read_back(const V &v, std::variant<T...> &dst) {
	switch (V::tag(v)) {
	case 0: if constexpr ((std::is_same_v<T, std::monostate> || ...)) dst = std::monostate{}; break;
	case 1: if constexpr ((std::is_same_v<T, i64> || ...)) dst = as_int(v, S_ELEM, "", 0, 0); else if constexpr ((std::is_same_v<T, Num> || ...)) dst = Num(as_I(v)); break; // (a small int in a union with a bigint member and no int member is that bigint)
	case 2: if constexpr ((std::is_same_v<T, Num> || ...)) dst = Num(as_I(v)); break;
	case 3: if constexpr ((std::is_same_v<T, double> || ...)) dst = as_f(v); break;
	case 4: if constexpr ((std::is_same_v<T, bool> || ...)) dst = as_b(v); break;
	case 5: if constexpr ((std::is_same_v<T, std::string> || ...)) dst = as_s(v); break;
	default: raise("TypeError", "internal: a value of another kind in a union", 0, 0);
	}
}
// a value of another union (or a scalar, None, an optional) as a union of this type: every alternative of the source exists in the target
template <class Dst, class X> inline Dst to_un(const X &x) { return Dst(std::in_place_type<X>, x); }
template <class Dst, class T> inline Dst to_un(const std::optional<T> &o) { if (o) return Dst(std::in_place_type<T>, *o); return Dst(std::in_place_type<std::monostate>); }
template <class Dst, class... T> inline Dst to_un(const std::variant<T...> &u) { return std::visit([](const auto &x) { return Dst(std::in_place_type<std::decay_t<decltype(x)>>, x); }, u); }
template <class Dst, class... T> inline Dst un_narrow(const std::variant<T...> &u) { return std::visit([](const auto &x) -> Dst { using X = std::decay_t<decltype(x)>; if constexpr (std::is_constructible_v<Dst, std::in_place_type_t<X>, const X &>) return Dst(std::in_place_type<X>, x); else raise("TypeError", "internal: a narrowed union holds another kind", 0, 0); }, u); }
template <class P, class... T> inline P un_opt_obj(const std::variant<T...> &u) { if (auto *p = std::get_if<P>(&u)) return *p; return P(); } // a union of objects narrowed to one class and None: the handle, or null
// a number stored into a union that has a float member: a BigInt turned into a float already (num_store), a small int stays an int (or becomes the float member when there is no int member)
template <class Dst> inline Dst to_un_num(const Num &n) {
	if (n.isF) return Dst(std::in_place_type<double>, n.f);
	if constexpr (std::is_constructible_v<Dst, std::in_place_type_t<int64_t>, int64_t>) return Dst(std::in_place_type<int64_t>, n.i.v);
	else return Dst(std::in_place_type<double>, (double)n.i.v);
}
// an int expression that may hold a BigInt stored into a union with a bigint member: a boxed value is the bigint member; a small one the int member, else the bigint member
template <class Dst> inline Dst to_un_int(I x) {
	if (!x.b && std::is_constructible_v<Dst, std::in_place_type_t<int64_t>, int64_t>) { if constexpr (std::is_constructible_v<Dst, std::in_place_type_t<int64_t>, int64_t>) return Dst(std::in_place_type<int64_t>, x.v); }
	return Dst(std::in_place_type<Num>, Num(x));
}
template <class Dst> inline Dst to_un_none() { return Dst(std::in_place_type<std::monostate>); }
template <class Dst, class P, class H> inline Dst to_un_obj(const H &p) { return p ? Dst(std::in_place_type<P>, p) : Dst(std::in_place_type<std::monostate>); } // a nullable handle into a union of objects
template <class T> inline V vof(const ys::Cp<T> &p) { return vof(*p); }
template <class... T> inline V tl_of(const std::tuple<T...> &t) { std::vector<V> e; std::apply([&](const auto &...x) { (e.push_back(vof(x)), ...); }, t); return tl_new(e, true); } // a function's tuple of lists as the VM's own
template <class S> inline V vof(const std::vector<ys::Cp<S>> &x) { V r = V::newlist(); for (auto &e : x) V::push(r, vof(*e)); return r; }
template <class K, class T, class H> inline V vof(const OrdMap<K, T, H> &m) { V d = V::newdict(); for (auto &kv : m) V::dict_put(d, vof(kv.first), vof(kv.second)); return d; } // a dict[K, scalar or list] for the library, entries in order
template <class K, class T, class H> inline void read_back(const V &v, OrdMap<K, T, H> &dst) { // a dict[K, scalar] from the library: same entries
	V ks = V::dict_keys(v), vs = V::dict_vals(v);
	dst.clear();
	for (size_t i = 0; i < V::len(ks); i++) { K k; T x; read_back(V::at(ks, i), k); read_back(V::at(vs, i), x); dst[k] = x; }
}
template <class K, class S, class H> inline void read_back(const V &v, OrdMap<K, Cp<S>, H> &dst) { // a dict[K, list[scalar]] from the library: every list is a new cell
	V ks = V::dict_keys(v), vs = V::dict_vals(v);
	dst.clear();
	for (size_t i = 0; i < V::len(ks); i++) { K k; read_back(V::at(ks, i), k); auto c = mkcell<S>(); read_back(V::at(vs, i), *c); dst[k] = c; }
}
template <class... T> inline void read_back(const V &v, std::tuple<T...> &dst) { size_t i = 0; std::apply([&](auto &...x) { (read_back(V::tat(v, i++), x), ...); }, dst); }
inline void read_back(const V &v, Num &dst) { dst = V::is_float(v) ? Num(as_f(v)) : Num(as_I(v)); }
inline void read_back(const V &v, i64 &dst) { dst = as_int(v, S_ELEM, "", 0, 0); }
inline void read_back(const V &v, double &dst) { dst = as_f(v); }
inline void read_back(const V &v, bool &dst) { dst = as_b(v); }
template <class T> inline void read_back(const V &v, std::optional<T> &dst) { if (V::is_none(v)) dst.reset(); else { T t{}; read_back(v, t); dst = std::move(t); } } // 8L: a `T | None` list element
template <class S> inline void read_back(const V &v, std::vector<ys::Cp<S>> &dst) {
	size_t n = V::len(v);
	std::vector<ys::Cp<S>> r;
	r.reserve(n);
	for (size_t i = 0; i < n; i++) { auto e = ys::mkcell<S>(); read_back(V::at(v, i), *e); r.push_back(std::move(e)); }
	dst = std::move(r);
}
template <class S> inline void list_sort_vm(std::vector<ys::Cp<S>> &v, int line, int col) { V l = vof(v); call_method(l, "sort", {}, line, col); read_back(l, v); } // LT8I: a list of scalar unions sorted by the VM
template <class T> inline T from(const V &v) { T r; read_back(v, r); return r; }
template <class T> inline std::optional<T> from_opt(const V &v) { if (V::is_none(v)) return std::nullopt; return from<T>(v); } // `T | None` from the library
// ---------------------------------------------------------------------------------------------------- cached functions (docs/strict-mode-log-s9.md)
// The VM's memo table of a `cached` function: the key is the tuple of the coerced arguments, equal by type and value (a float key compares with ==, so 0.0 and -0.0 are one key, NaN never matches).
template <class T> inline size_t khash(const T &x) { return std::hash<T>{}(x); }
template <class T> inline size_t khash(const std::vector<T> &v) { size_t h = v.size(); for (auto &e : v) h ^= khash(e) + 0x9e3779b9 + (h << 6) + (h >> 2); return h; } // a list as a key (LT8B)
template <class... T> inline size_t khash(const std::variant<T...> &u) { return std::visit([&](const auto &x) { return khash(x) * 31 + u.index(); }, u); } // a union as a key: the alternative counts
template <class V, class... A> struct CallMemo {
	struct H {
		size_t operator()(const std::tuple<A...> &t) const {
			size_t h = 0;
			std::apply([&](const auto &...x) { ((h ^= khash(x) + 0x9e3779b9 + (h << 6) + (h >> 2)), ...); }, t);
			return h;
		}
	};
	std::unordered_map<std::tuple<A...>, V, H> m;
	// integer arguments: the last results sit in a small table in front of the map (it points at the map's nodes, which never move and are never erased)
	static constexpr bool quick = (std::is_integral<A>::value && ...);
	struct Slot { std::tuple<A...> k{}; const V *v = nullptr; };
	mutable Slot slot[quick ? 256 : 1];
	const V *find(const std::tuple<A...> &k) const {
		if constexpr (quick) {
			uint64_t h = 0;
			std::apply([&](auto... x) { ((h = (h ^ (uint64_t)x) * 0x9e3779b97f4a7c15ull), ...); }, k);
			Slot &s = slot[h >> 56];
			if (__builtin_expect(s.v != nullptr && s.k == k, 1)) return s.v;
			auto it = m.find(k);
			if (it == m.end()) return nullptr;
			s.k = k;
			return s.v = &it->second;
		} else {
			auto it = m.find(k);
			return it == m.end() ? nullptr : &it->second;
		}
	}
	template <class X> void put(const std::tuple<A...> &k, X &&v) { m.insert_or_assign(k, V(std::forward<X>(v))); }
};
// The results of a `cached` function of ints and bools that gives an int, a float or a bool. The last ones are in a table where a hit is one index and one compare, so the
// function that asks is small enough to be inlined; every result stays in the map. Constant-initialised: no guard at each call.
template <class V, class... A> struct FastMemo {
	struct Slot { std::tuple<A...> k; V v; };
	Slot slot[256] = {};
	std::unordered_map<std::tuple<A...>, V, typename CallMemo<V, A...>::H> *all = nullptr;
	static constexpr size_t at(A... a) { uint64_t h = 0; ((h = (h ^ (uint64_t)a) * 0x9e3779b97f4a7c15ull), ...); return h >> 56; }
	template <size_t... I> static constexpr size_t firstOne(std::index_sequence<I...>) { return at(A(I == 0)...); }
	constexpr FastMemo() { // an empty slot holds zeros, and zeros belong to slot 0: give that one a key of another slot
		static_assert(firstOne(std::index_sequence_for<A...>{}) != 0, "this key must not belong to slot 0");
		std::get<0>(slot[0].k) = 1;
	}
	const V *find(A... a) {
		Slot &s = slot[at(a...)];
		return __builtin_expect(s.k == std::tuple<A...>(a...), 1) ? &s.v : look(s, a...);
	}
	__attribute__((noinline)) const V *look(Slot &s, A... a) {
		if (!all) return nullptr;
		auto it = all->find(std::tuple<A...>(a...));
		if (it == all->end()) return nullptr;
		s = Slot{it->first, it->second};
		return &s.v;
	}
	__attribute__((noinline)) V put(V v, A... a) {
		if (!all) all = new std::decay_t<decltype(*all)>;
		const std::tuple<A...> k(a...);
		all->insert_or_assign(k, v);
		slot[at(a...)] = Slot{k, v};
		return v;
	}
};

// ---------------------------------------------------------------------------------------------------- function values (docs/strict-mode-log-s8.md)
// A strict lambda sees only its parameters and the globals (the checker refuses a captured local), so a function value is a plain callable plus the
// name the VM prints: `<function name>` for a named function, `<function>` for a lambda.
template <class Sig> struct Fn;
template <class R, class... A> struct Fn<R(A...)> {
	std::function<R(A...)> f;
	const char *name;
	std::shared_ptr<int> id; // the identity of the function object (`===` on functions): a lambda gets a new one each time it is evaluated, a named function has one for good
	const char *refcap = nullptr; // the first variable the closure captures by reference (`@x`) that is not a handle (null: none): such a closure cannot cross into a task (TransferError)
	std::function<R(std::decay_t<A> *...)> fp; // set when a parameter is an `@` parameter: the same function taking a pointer to every argument (`f(@v)` calls this one, `f(v)` calls `f`)
	R operator()(A... a) const { return f(std::forward<A>(a)...); }
};
// a function value whose body takes `@` parameters as C++ references: `by value` copies the arguments, `fp` binds the caller's variables
template <class Sig> struct FnRefMaker;
template <class R, class... A> struct FnRefMaker<R(A...)> {
	template <class L> static Fn<R(A...)> make(L lam, const char *name, std::shared_ptr<int> id) {
		Fn<R(A...)> r;
		r.f = [lam](A... a) -> R { std::tuple<std::decay_t<A>...> t(a...); return std::apply(lam, t); };
		r.fp = [lam](std::decay_t<A> *... p) -> R { return lam(*p...); };
		r.name = name;
		r.id = std::move(id);
		return r;
	}
};
template <class R, class... A> inline bool feq(const Fn<R(A...)> &a, const Fn<R(A...)> &b) { return a.id == b.id; }
template <class F> inline F fn_refcap(F f, const char *name) { f.refcap = name; return f; }
// `spawn held()`: the function value the task gets (the VM's transferFunction)
template <class F> inline F fn_xfer(const F &f, int line, int col) {
	if (f.refcap) raise("TransferError", std::string("closure captures '") + f.refcap + "' by reference (@" + f.refcap + "); a closure that leaves its task must capture by value or '@const' of a frozen value", line, col);
	return f;
}
inline std::shared_ptr<int> fn_id(const char *key) { // one identity per named function
	static std::map<std::string, std::shared_ptr<int>> ids;
	auto &p = ids[key];
	if (!p) p = std::make_shared<int>(0);
	return p;
}
inline std::shared_ptr<int> fn_id_native(const char *key) { auto p = fn_id(key); *p = 1; return p; } // a built-in / library function used as a value: the VM calls it a "native function"
template <class F> inline F mark_bound(F f, const char *name) { f.name = name; f.id = std::make_shared<int>(2); return f; } // `t.get` as a value: the VM's "bound method"
template <class F> inline F mark_named(F f, const char *name) { f.name = name; return f; }
template <class R, class... A> inline std::string typeof_fn(const Fn<R(A...)> &x) { return x.id && *x.id == 1 ? "native function" : x.id && *x.id == 2 ? "bound method" : "function"; }
template <class R, class... A> inline std::string fmt_fn(const Fn<R(A...)> &x) { if (x.id && *x.id == 1) return "<native function>"; if (x.id && *x.id == 2) return std::string("<bound method ") + x.name + ">"; return *x.name ? std::string("<function ") + x.name + ">" : std::string("<function>"); }
template <class R, class... A, size_t... Ix> inline V vfn_call(const Fn<R(A...)> &fn, const std::vector<V> &a, std::index_sequence<Ix...>) {
	if constexpr (std::is_void<R>::value) { fn.f(from<std::decay_t<A>>(a[Ix])...); return V::none(); }
	else return vof(fn.f(from<std::decay_t<A>>(a[Ix])...));
}
template <class R, class... A> inline V vfn(const Fn<R(A...)> &fn) { return V::native([fn](const std::vector<V> &a) -> V { return vfn_call(fn, a, std::index_sequence_for<A...>{}); }); }
template <class T> inline std::string fmt_g(const T &x) { return V::str(vof(x)); }
// `xs[s..e] = r` (LT2): the elements [s, e) clamped to the length, an empty or reversed span inserts at s, are replaced by those of r
template <class T> inline void splice(std::vector<T> &v, size_t s, size_t e, std::vector<T> r) {
	s = std::min(s, v.size());
	e = std::min(e, v.size());
	if (e < s) e = s;
	v.erase(v.begin() + s, v.begin() + e);
	v.insert(v.begin() + s, r.begin(), r.end());
}
// `xs[a:b] = r` (N6): the VM's own rule (vm.cpp OP_SET_INDEX on a list): a missing start is 0, a missing end the length, a negative bound counts from the back, both are clamped, the end is at least the start
template <class T, class R> inline void slice_assign(std::vector<T> &v, bool ha, int64_t a, bool hb, int64_t b, const R &r) {
	int64_t len = (int64_t)v.size();
	if (!ha) a = 0;
	if (!hb) b = len;
	if (a < 0) a += len;
	if (b < 0) b += len;
	a = std::max(int64_t(0), std::min(a, len));
	b = std::max(a, std::min(b, len));
	std::vector<T> rep;
	if constexpr (std::is_same_v<R, std::vector<T>>) rep = r;
	else std::apply([&](const auto &...x) { (rep.push_back(T(x)), ...); }, r);
	v.erase(v.begin() + a, v.begin() + b);
	v.insert(v.begin() + a, rep.begin(), rep.end());
}
template <class T> inline T list_pop(std::vector<T> &v, int line, int col) {
	if (__builtin_expect(v.empty(), 0)) {
		V r = V::newlist();
		call_method(r, "pop", {}, line, col); // raises the VM's error for an empty list
	}
	T x = v.back();
	v.pop_back();
	return x;
}
template <class T> inline T list_pop_at(std::vector<T> &v, i64 i, int line, int col) { // xs.pop(i): the VM's errors come from the VM's own pop
	i64 n = (i64)v.size(), j = i < 0 ? i + n : i;
	if (__builtin_expect(j < 0 || j >= n, 0)) {
		V r = vof(v);
		call_method(r, "pop", {V::i(i)}, line, col);
		raise_index(line, col);
	}
	T x = std::move(v[(size_t)j]);
	v.erase(v.begin() + j);
	return x;
}
template <class T> inline T list_pop_at_o(std::vector<T> &v, i64 i, int line, int col) { // 8F: xs.pop(i) of a list of objects; a bad index gets the VM's text from a list of as many ints
	i64 n = (i64)v.size(), j = i < 0 ? i + n : i;
	if (__builtin_expect(j < 0 || j >= n, 0)) {
		V r = V::newlist();
		for (i64 k = 0; k < n; k++) V::push(r, V::i(0));
		call_method(r, "pop", {V::i(i)}, line, col);
		raise_index(line, col);
	}
	T x = std::move(v[(size_t)j]);
	v.erase(v.begin() + j);
	return x;
}
template <class T> inline V mcall(T &recv, const char *name, std::initializer_list<V> args, int line, int col) {
	V r = vof(recv);
	V res = call_method(r, name, args, line, col);
	read_back(r, recv);
	return res;
}
template <class T> inline V mcall(const T &recv, const char *name, std::initializer_list<V> args, int line, int col) {
	V r = vof(recv);
	return call_method(r, name, args, line, col);
}

// ---------------------------------------------------------------------------------------------------- enum helpers (docs/strict-mode-log-s6.md)
inline std::string enum_str(int64_t v) { return std::to_string(v); }
inline std::string enum_str(const std::string &s) { return s; }
template <class V> inline std::string enum_name(const std::vector<std::pair<V, const char *>> &t, const V &v, const char *en, int line, int col) {
	for (auto &p : t) if (p.first == v) return p.second;
	raise("KeyError", std::string(en) + " has no member with value " + enum_str(v), line, col);
}
template <class V> inline bool enum_has(const std::vector<V> &t, const V &v) { return std::find(t.begin(), t.end(), v) != t.end(); }
template <class V> inline V enum_value(const std::vector<std::pair<std::string, V>> &t, const std::string &n, const char *en, int line, int col) {
	for (auto &p : t) if (p.first == n) return p.second;
	raise("KeyError", std::string(en) + " has no member named '" + n + "'", line, col);
}

// ---------------------------------------------------------------------------------------------------- `T | None` (docs/strict-mode-log-s6.md)
template <class T> inline T unopt(const std::optional<T> &o) { if (__builtin_expect(!o, 0)) raise("TypeError", "internal: an optional that was narrowed holds None", 0, 0); return *o; }
template <class T> inline T &unopt(std::optional<T> &o) { if (__builtin_expect(!o, 0)) raise("TypeError", "internal: an optional that was narrowed holds None", 0, 0); return *o; } // the value in its place: `u.append(..)`, `u[0] = ..` change the variable
inline bool tv(i64 x) { return x != 0; }
inline bool tv(double x) { return x != 0.0; }
inline bool tv(bool x) { return x; }
inline bool tv(const std::string &x) { return !x.empty(); }
template <class T> inline bool opt_truthy(const std::optional<T> &o) { return o && tv(*o); }
// a tuple literal with an int element that outgrew 64 bits, stored through a typed name or returned (the VM's wording; the boxes are freed)
[[noreturn]] void raise_tuple_big_(const std::string &pre, const std::string &expected, const std::vector<std::string> &names, const std::vector<I> &vals, int line, int col);
inline void raise_tuple_big(const char *pre, const char *expected, std::initializer_list<const char *> names, std::initializer_list<I> vals, int line, int col) {
	bool bad = false;
	for (const I &v : vals) bad = bad || v.b != nullptr;
	if (__builtin_expect(bad, 0)) raise_tuple_big_(pre, expected, std::vector<std::string>(names.begin(), names.end()), std::vector<I>(vals), line, col);
}
inline std::string fmt_x(i64 v) { return fmt_i(v); }
inline std::string fmt_x(double v) { return fmt_f(v); }
inline std::string fmt_x(bool v) { return fmt_b(v); }
inline std::string fmt_x(const std::string &v) { return v; }
template <class T> inline std::string fmt_opt(const std::optional<T> &o) { return o ? fmt_x(*o) : std::string("None"); }

// ---------------------------------------------------------------------------------------------------- objects (docs/strict-mode-log-s5.md)
// A class instance is shared everywhere the VM shares it (`let b := a`, parameters, fields, list elements...): every object is held through a
// std::shared_ptr to a struct that derives from Obj; None is the null handle. `$x` deep-copies through ys_clone.
struct Obj;
struct FWalk; // N7: the walk of a `@const` capture (frozen graph)
// a static field of one class (S13): `has` is false until the class is written (or declares it); a read then goes to the parent
template <class T> struct SSlot { bool has = false; T v{}; bool lit = true; }; // lit: a string that is still the program's constant (S13)
// D208: the weak fields of the copies made by one `$x` (or one task transfer) are settled when the copy is done: a weak field points at the COPY of its target when the target was copied too
// (a deep copy of a tree gets weak parents that are the copied parents), else a `$` copy keeps pointing at the original and a transfer gets None
struct Memo {
	std::unordered_map<const Obj *, op<Obj>> m;
	struct Post { const Obj *orig; op<Obj> holder; std::function<void(Obj *)> fix; };
	std::vector<Post> post;
	~Memo() { for (auto &p : post) { auto it = m.find(p.orig); if (it != m.end()) p.fix(it->second.get()); } }
}; // one `$x`: an object reached twice is copied once (the VM's deep copy keeps the sharing, and cycles)
// D208: weak fields. Only the classes that some weak field can point at carry a WeakAnchor (8 bytes, the topmost such class of a hierarchy); a program without `weak` has none of this.
// The anchor holds a small control block, made at the first weak store to the object: its count is the number of weak handles plus one for the anchor while the object lives. The object
// clears `alive` when its last strong handle goes (op_dec, before the destructor runs), so a weak read never yields a dying object. Counts are plain: an object, its weak handles and the
// anchor are touched by one worker at a time (a task transfer copies, and never copies a weak handle: wxf).
struct WCB { uint64_t wc = 1; bool alive = true; };
inline void wcb_release(WCB *b) { if (b && --b->wc == 0) delete b; }
struct WeakAnchor {
	WCB *wk = nullptr;
	WeakAnchor() {}
	WeakAnchor(const WeakAnchor &) {} // a copy is a new object: nobody points at it weakly
	WeakAnchor &operator=(const WeakAnchor &) { return *this; }
	~WeakAnchor() { wk_kill(); }
	void wk_kill() { if (wk) { wk->alive = false; wcb_release(wk); wk = nullptr; } }
};
template <class T> class wp {
	WCB *b_ = nullptr;
	T *p_ = nullptr;
public:
	wp() = default;
	wp(std::nullptr_t) {}
	wp(const op<T> &o) { T *p = o.get(); if (p) { WeakAnchor *a = p; if (!a->wk) a->wk = new WCB; b_ = a->wk; ++b_->wc; p_ = p; } }
	wp(const wp &o) : b_(o.b_), p_(o.p_) { if (b_) ++b_->wc; }
	wp(wp &&o) noexcept : b_(o.b_), p_(o.p_) { o.b_ = nullptr; o.p_ = nullptr; }
	~wp() { wcb_release(b_); }
	wp &operator=(const wp &o) { wp t(o); std::swap(b_, t.b_); std::swap(p_, t.p_); return *this; }
	wp &operator=(wp &&o) noexcept { wp t(std::move(o)); std::swap(b_, t.b_); std::swap(p_, t.p_); return *this; }
	wp &operator=(const op<T> &o) { wp t(o); std::swap(b_, t.b_); std::swap(p_, t.p_); return *this; }
	wp &operator=(std::nullptr_t) { wp t; std::swap(b_, t.b_); std::swap(p_, t.p_); return *this; }
	T *get() const { return b_ && b_->alive ? p_ : nullptr; }
	op<T> lock() const { return op<T>(get()); }
	op<T> cview() const { return lock().cview(); }
	op<T> plain() const { return lock(); }
	bool cv() const { return false; }
	operator op<T>() const { return lock(); }
	explicit operator bool() const { return get() != nullptr; }
	T *operator->() const { return get(); }
	T &operator*() const { return *get(); }
	template <class O = Obj> unsigned long use_count() const { T *p = get(); return p ? static_cast<const O *>(p)->rc : 0; } // (a template: Obj is only declared here, clang looks inside a plain function at once)
};
template <class T> inline bool operator==(const wp<T> &a, std::nullptr_t) { return a.get() == nullptr; }
template <class T> inline bool operator!=(const wp<T> &a, std::nullptr_t) { return a.get() != nullptr; }
template <class T, class U> inline bool operator==(const wp<T> &a, const op<U> &b) { return a.get() == b.get(); }
template <class T, class U> inline bool operator!=(const wp<T> &a, const op<U> &b) { return a.get() != b.get(); }
template <class T, class U> inline bool operator==(const op<U> &b, const wp<T> &a) { return a.get() == b.get(); }
template <class T, class U> inline bool operator!=(const op<U> &b, const wp<T> &a) { return a.get() != b.get(); }
template <class T, class U> inline bool operator==(const wp<T> &a, const wp<U> &b) { return a.get() == b.get(); }
template <class T, class U> inline bool operator!=(const wp<T> &a, const wp<U> &b) { return a.get() != b.get(); }
template <class T> inline bool feq(const wp<T> &, const wp<T> &) { return true; } // `===` of two objects does not look through weak fields (the VM compares the empty slot): a tree and its weak parent would never end
// `$x`: the copy starts with the same weak target (the copy constructor); when the target is copied too, the copy's field is moved to the copy of it once the whole copy is done
template <class T> inline void wdp(wp<T> &f, Memo &m, Obj *holder, bool xf) {
	T *t = f.get();
	if (!t) { f = nullptr; return; }
	if (xf) f = nullptr;
	m.post.push_back({t, op<Obj>(holder), [&f](Obj *c) { f = op<T>(static_cast<T *>(c)); }});
}
struct ClassId;
struct Obj {
#if YS_SLAB
	static void *operator new(size_t n) { return slab::alloc(n); }
	static void operator delete(void *p, size_t n) { slab::release(p, n); }
#endif
	uint64_t rc = 0; // the number of handles (op) that hold the object; it is deleted when the last one goes
	Obj() {}
	Obj(const Obj &) {} // a copy (`$x`, ys_clone) is a new object: nobody holds it yet
	Obj &operator=(const Obj &) { return *this; }
	virtual ~Obj() {}
	virtual std::string ys_str() const { return "<instance>"; }
	virtual const char *ys_cname() const { return ""; }
	virtual const char *ys_xbadw(FWalk &) const { return nullptr; } // N4 / N7: the first field, element or nested object that holds a closure with an `@` capture (such an error cannot cross a task: TaskFailedError), else null
	const char *ys_xbad() const;
	virtual const ClassId *ys_clsid() const { return nullptr; } // 8F: `obj` in a method: the run-time class of self as a class value
	virtual std::string ys_lstr() const { return ys_str(); } // the text inside a printed list
	virtual op<Obj> ys_clone(Memo &) const { return nullptr; }
	virtual op<Obj> ys_xfer(DMemo &) const { return nullptr; } // N7: the copy that crosses a task boundary (fields copied with ys::deep in xf mode)
	virtual const char *ys_xfz() const { return nullptr; } // N7: why a frozen graph cannot hold this object ("__destruct__" / "__copy__"), else null
	virtual void ys_xkids(FWalk &) const {} // N7: visit the objects and containers held in fields
	virtual bool ys_xhook() const { return false; } // N7: the class has `__copy__`
	virtual op<Obj> ys_xcopy() { return nullptr; } // N7: runs `__copy__` (a result that is None falls back to the field copy, as the VM)
	virtual bool ys_ideq(const Obj &) const { return true; }
	virtual std::size_t ys_vhash() const { return 0; } // 8J: the VM's hash of an instance (emitted for the classes that can be a set element or a dict key)
	virtual bool ys_predtor() { return false; } // LT8K: a class with __destruct__ runs it here, before the delete: a destructor that stores `self` keeps the object alive
};
// `class[T]` (LT8A): a class held as a value. One ClassId per user class (emitted next to the class); a value is a pointer to it, so `===` is pointer identity.
struct ClassId { const char *name; bool (*isa)(const Obj *); };
typedef const ClassId *Cls;
inline std::string fmt_cls(Cls c) { return std::string("<class '") + c->name + "'>"; }
inline std::string fmt_g(const std::vector<Cp<Cls>> &v) { std::string r = "["; for (size_t i = 0; i < v.size(); i++) r += (i ? ", " : "") + fmt_cls(*v[i]); return r + "]"; } // 8D: a list of class values
inline std::string dfmt(Cls c) { return fmt_cls(c); } // 8D: a class value held by a dict
inline bool cls_is(Cls c, const Obj *o) { return o && c->isa(o); } // `x is kind`
template <class T> inline bool cls_is(Cls c, const op<T> &o) { return cls_is(c, static_cast<const Obj *>(o.get())); }
inline void op_inc(Obj *o) { ++o->rc; }
// the count is parked high while the destructor runs: a handle made to `this` in there (a method called on self) cannot delete the object a second time
inline void op_dec(Obj *o) {
	if (--o->rc == 0) {
		o->rc = 1ull << 62;
		if (o->ys_predtor() && o->rc > (1ull << 62)) { o->rc -= 1ull << 62; return; } // the destructor made a new handle that is still held: the object lives on (its destructor does not run again)
		delete o;
	}
}
template <class T> inline unsigned long op<T>::use_count() const { return p_ ? static_cast<const Obj *>(un(p_))->rc : 0; }
// ruling 2 (2026-12-14): the objects of a class with __destruct__ are registered in creation order. At `exit` and at the end of the program the survivors are
// destroyed newest first, an object held in a field of another survivor right after its holder (the VM's runExitDestructors); the C++ destructor runs the
// user's destructor only once (ddead), so an object destroyed by that sweep is silent afterwards.
struct DReg {
	uint64_t dseq = 0;
	DReg *older = nullptr, *newer = nullptr; // its neighbours in `own`
	void *own = nullptr; // the RegSet of the worker that made the object (strict_rt.cpp)
	bool ddead = false;
	DReg();
	DReg(const DReg &);
	DReg &operator=(const DReg &) { return *this; }
	virtual ~DReg();
	virtual Obj *ys_dobj() = 0;
	virtual void ys_run_dtor() = 0; // runs __destruct__ once
	virtual void ys_dkids(std::vector<op<Obj>> &) {} // the objects held directly in fields
};
void run_exit_destructors();
void sweep_ended_workers(); // after the workers have been joined: the objects the ended workers left behind get their destructors (newest first), as the VM's exit does
// D208: there is no cycle collector in native programs (owner 2026-12-23: "never GC in native"). A circle of objects is freed when the program ends; at the end the objects with a
// `__destruct__` that are still alive get their destructors (newest first, the registry above), as the VM's exit does. `weak` fields (WeakAnchor / wp) are how a program avoids circles.
// the fields of an object that hold objects with a destructor go newest first (the VM's InstanceObject destructor); the rest after them
struct KidRel { uint64_t seq; std::function<void()> f; };
void release_kids(std::vector<KidRel> k);
inline uint64_t dseq_of(const Obj *o) { auto *d = o ? dynamic_cast<const DReg *>(o) : nullptr; return d ? d->dseq : 0; }
template <class T> KidRel kid_of(op<T> &f) { return KidRel{dseq_of(f.get()), [&f] { f.reset(); }}; }
// ruling 3 (2026-12-14): the `__copy__` hook at a plain binding. hk_held: the source is held by a variable, a field or an element (always a new copy); hk_fresh: the result of a
// call, copied only when something else holds it (the VM's use_count test). Inside the hook of an object, binding that same object is not a new copy.
inline std::vector<const void *> &hk_stack() { static thread_local std::vector<const void *> v; return v; }
template <class T> op<T> hk_held(const op<T> &s) {
	if (!s) return s;
	for (const void *p : hk_stack()) if (p == s.get()) return s;
	hk_stack().push_back(s.get());
	struct G { ~G() { hk_stack().pop_back(); } } g;
	op<T> keep = s;
	return keep->ys_hk_copy();
}
template <class T> op<T> hk_fresh(op<T> s) { if (s && s.use_count() > 1) return hk_held(s); return s; }
// the root of a user class that inherits a built-in error: the fields the VM's Error instances have
struct ErrObj : Obj {
	std::string message;
	int64_t code = 0, line = 0, col = 0;
	virtual std::vector<std::string> ys_lineage() const { return {}; } // this class, its user ancestors, then the built-in ones
	std::string ys_lstr() const override { auto l = ys_lineage(); return (l.empty() ? std::string("Error") : l[0]) + ": " + message; } // in a list an error never uses __display__
};
[[noreturn]] void throw_obj(const op<ErrObj> &o, int line, int col); // `throw obj`: the VM's throwErrorValue
void warn_obj(const op<ErrObj> &o, int line, int col); // `throw w` of an instance of a Warning class: a handler of an active try takes it, else it is shown and execution goes on
inline std::string fmt_err(const ErrObj &e, const char *cls) { return e.message.empty() ? std::string(cls) : std::string(cls) + ": " + e.message; } // an empty message prints the class alone (S15 n20)
// LT3: where the `$` that is copying objects stands: a __clone__ that returns nothing raises its TypeError there
inline YS_TLS int g_clone_line = 0, g_clone_col = 0;
inline void clone_at(int line, int col) { g_clone_line = line; g_clone_col = col; }
template <class T> inline op<T> err_init(op<T> o) { return o; }
template <class T> inline op<T> err_init(op<T> o, std::string m) { o->message = std::move(m); return o; }
template <class T> inline op<T> err_init(op<T> o, std::string m, int64_t c) { o->message = std::move(m); o->code = c; return o; }
// `a === b` on objects: the same object, or the same class with equal fields (deeply)
// a pair of objects being compared right now that is met again counts as equal (the VM's EqGuard, objects.cpp): objects that refer to themselves
struct OeqGuard {
	static std::vector<std::pair<const void *, const void *>> &active() { static thread_local std::vector<std::pair<const void *, const void *>> v; return v; }
	bool owns = false;
	bool enter(const void *a, const void *b) {
		auto &v = active();
		for (auto &p : v) if (p.first == a && p.second == b) return false;
		v.emplace_back(a, b);
		return owns = true;
	}
	~OeqGuard() { if (owns) active().pop_back(); }
};
template <class T, class U> inline bool oeq(const op<T> &a, const op<U> &b) {
	if (!a || !b) return !a && !b;
	if ((const void *)a.get() == (const void *)b.get()) return true;
	if (typeid(*a) != typeid(*b)) return false;
	OeqGuard g;
	if (!g.enter(a.get(), b.get())) return true;
	return a->ys_ideq(*b);
}
template <class T> inline bool feq(const T &a, const T &b) { return a == b; }
// LT1: an error held in a field is compared by its type, message, code and position (probed: the same message at another line is different)
inline bool feq(const Error &a, const Error &b) { return a.type() == b.type() && a.message() == b.message() && a.code() == b.code() && a.line() == b.line() && a.col() == b.col(); }
template <class T> inline bool deq(const op<T> &a, const op<T> &b) { return oeq(a, b); } // the elements of nested lists: by their fields, as `===` on the objects
template <class T> inline bool feq(const op<T> &a, const op<T> &b) { return oeq(a, b); }
inline bool feq(const Bytes &a, const Bytes &b) { return vm_streq(a.v, b.v); }
template <class T> inline i64 list_index_o(const std::vector<T> &v, const T &x) { for (size_t i = 0; i < v.size(); i++) if (oeq(v[i], x)) return (i64)i; return -1; } // 8H: xs.index(o) of a list of objects: the first equal one, -1 when none
template <class T> inline bool list_has_o(const T &x, const std::vector<T> &v) { return list_index_o(v, x) >= 0; }
template <class T> inline i64 list_count_o(const std::vector<T> &v, const T &x) { i64 n = 0; for (auto &e : v) if (oeq(e, x)) n++; return n; }
inline bool feq(const V &a, const V &b) { return vm_streq(a, b); } // a tuple of any length held in a field
template <class T> inline std::enable_if_t<std::is_base_of<Obj, T>::value, bool> feq(const std::vector<op<T>> &a, const std::vector<op<T>> &b) {
	if (a.size() != b.size()) return false;
	for (size_t i = 0; i < a.size(); i++) if (!oeq(a[i], b[i])) return false;
	return true;
}
// a list of cells (strings or lists, held as shared_ptr): equal by value
template <class T> inline std::enable_if_t<!std::is_base_of<Obj, T>::value, bool> feq(const std::vector<ys::Cp<T>> &a, const std::vector<ys::Cp<T>> &b) {
	if (a.size() != b.size()) return false;
	for (size_t i = 0; i < a.size(); i++) if (!feq(*a[i], *b[i])) return false;
	return true;
}
template <class T> inline std::string fmt_o(const op<T> &p) { return p ? p->ys_str() : std::string("None"); }
inline YS_TLS int g_disp_line = 0, g_disp_col = 0; // the print site of the object being shown (a __display__ / __inspect__ that returns a non-string raises there)
inline void disp_at(int line, int col) { g_disp_line = line; g_disp_col = col; }
template <class T> inline std::string lstr_o(const op<T> &p) { return p ? p->ys_lstr() : std::string("None"); }
inline std::string fmt_otup(const std::vector<std::string> &v) { std::string r = "("; for (size_t i = 0; i < v.size(); i++) { if (i) r += ", "; r += v[i]; } return r + (v.size() == 1 ? ",)" : ")"); } // 8H: a tuple literal of objects, printed (the elements are the text inside a printed list)
template <class T> inline std::string fmt_oset(const std::vector<op<T>> &v) { // 8H: a set literal of objects, printed: an element equal to an earlier one is dropped
	std::vector<op<T>> u;
	for (auto &e : v) { bool dup = false; for (auto &x : u) if (oeq(x, e)) { dup = true; break; } if (!dup) u.push_back(e); }
	std::string r = "{";
	for (size_t i = 0; i < u.size(); i++) { if (i) r += ", "; r += lstr_o(u[i]); }
	return r + "}";
}
template <class T> inline std::string fmt_lo(const std::vector<op<T>> &v) {
	std::string r = "[";
	for (size_t i = 0; i < v.size(); i++) { if (i) r += ", "; r += v[i] ? v[i]->ys_lstr() : std::string("None"); }
	return r + "]";
}
// LT8K: the text of one element of a printed list that holds a union with object members (an object: its text inside a list, anything else as the list shows it)
template <class T> inline std::string lstr_ue(const op<T> &p) { return p ? p->ys_lstr() : std::string("None"); }
template <class T> inline std::string lstr_ue(const T &x) { V l = V::newlist(); V::push(l, vof(x)); std::string s = V::str(l); return s.substr(1, s.size() - 2); }
template <class... U> inline std::string fmt_g(const Lst<Cp<std::variant<U...>>> &v) {
	std::string r = "[";
	for (size_t i = 0; i < v.size(); i++) r += (i ? ", " : "") + std::visit([](const auto &x) { return lstr_ue(x); }, *v[i]);
	return r + "]";
}
// the VM's NestGuard: a `$` copy of a chain of 1000 or more objects (the VM counts the copied one too) raises RecursionError (a long linked list would use up the C stack)
inline YS_TLS int nest_depth = 0;
struct NestGuard {
	NestGuard() { if (++nest_depth > 999) { --nest_depth; raise("RecursionError", "Maximum nesting depth exceeded (1000 nested containers). Does a container hold itself, or is the nesting far too deep?", 0, 0); } }
	~NestGuard() { --nest_depth; }
};
template <class T> struct IsFam : std::false_type {}; // a class of a multiple-inheritance family: Obj is a virtual base, so a downcast must be dynamic
template <class T> inline op<T> down(const op<Obj> &p) {
	if constexpr (IsFam<T>::value) return ys::dcast<T>(p);
	else return ys::scast<T>(p);
}
template <class T> inline op<T> dp(const op<T> &p, Memo &m) {
	if (!p) return nullptr;
	auto it = m.m.find(p.get());
	if (it != m.m.end()) return down<T>(it->second);
	NestGuard g;
	return down<T>(p->ys_clone(m));
}
template <class T> inline std::vector<op<T>> dp(const std::vector<op<T>> &v, Memo &m) { std::vector<op<T>> r; r.reserve(v.size()); for (auto &e : v) r.push_back(dp(e, m)); return r; }
template <class K, class T, class H> inline OrdMap<K, op<T>, H> dp(const OrdMap<K, op<T>, H> &d, Memo &m) { OrdMap<K, op<T>, H> r; for (auto &kv : d) r[kv.first] = dp(kv.second, m); return r; } // `$d` of a dict of objects
template <class T> inline std::string dfmt(const std::optional<T> &p); // `T | None` inside a printed dict
template <class T> inline std::string dfmt(const op<T> &p) { return p ? p->ys_lstr() : std::string("None"); } // an object inside a printed dict
template <class T> inline T dp_el(const T &x, Memo &) { return x; }
template <class T> inline op<T> dp_el(const op<T> &x, Memo &m) { return dp(x, m); }
template <class... T> inline OT<T...> dp(const OT<T...> &t, Memo &m) { OT<T...> r; std::apply([&](auto &...d) { std::apply([&](const auto &...e) { ((d = dp_el(e, m)), ...); }, static_cast<const std::tuple<T...> &>(t)); }, static_cast<std::tuple<T...> &>(r)); return r; } // `$t` of a tuple of objects: front to back
template <class X> inline X dp(const X &x) { Memo m; return dp(x, m); }
// `$g` of a list of lists of objects: the objects are copied (one memo for the whole copy: sharing inside it is kept)
template <class T> inline op<T> xfo(const op<T> &p, DMemo &m);
template <class T> inline op<T> deep(const op<T> &p, DMemo &m) {
	if (!m.objs) return p;
	if (m.xf) return xfo(p, m);
	if (!m.om) { m.om = new Memo; m.omdel = [](void *q) { delete static_cast<Memo *>(q); }; }
	return dp(p, *static_cast<Memo *>(m.om));
}
// ---- N7: values that cross a task boundary (docs/concurrency.md, "What crosses a boundary"). The VM's transferOut: a deep copy that keeps the sharing and the cycles inside it (one memo), runs
// `__copy__` of a hooked object INSTEAD of copying it (once, in the sender; the result is taken as it is, a None result falls back to the plain copy), never `__clone__`, and skips the hook of the
// root when nothing else holds it (a temporary is moved, not copied). The copy shares nothing with the original, so a worker never touches a count that another worker also changes.
template <class T> inline op<T> xfo(const op<T> &p, DMemo &m) {
	if (!p) return nullptr;
	if (p->ys_xhook() && static_cast<const void *>(p.get()) != m.nohook) {
		op<Obj> keep = p; // the hook is user code: it may drop the last other handle
		op<Obj> r = keep->ys_xcopy();
		if (r) return down<T>(r);
	}
	if (!m.om) { m.om = new Memo; m.omdel = [](void *q) { delete static_cast<Memo *>(q); }; }
	Memo &mm = *static_cast<Memo *>(m.om);
	auto it = mm.m.find(p.get());
	if (it != mm.m.end()) return down<T>(it->second);
	NestGuard g;
	op<Obj> r = p->ys_xfer(m);
	if (m.silent) if (auto *dr = dynamic_cast<DReg *>(r.get())) dr->ddead = true;
	return down<T>(r);
}
template <class T> inline void wxf(wp<T> &f, DMemo &m, Obj *holder) { wdp(f, *static_cast<Memo *>(m.om), holder, true); } // a weak field crossing a task: None, unless its target is part of the same transfer
template <class... T> inline OT<T...> deep(const OT<T...> &t, DMemo &m) { OT<T...> r; std::apply([&](auto &...d) { std::apply([&](const auto &...e) { ((d = deep(e, m)), ...); }, static_cast<const std::tuple<T...> &>(t)); }, static_cast<std::tuple<T...> &>(r)); return r; }
struct FWalk { std::unordered_set<const void *> seen; };
template <class T> inline const char *xbadof(const T &, FWalk &) { return nullptr; }
template <class T> inline const char *xbadof(const op<T> &p, FWalk &w) { return p && w.seen.insert(static_cast<const void *>(p.get())).second ? p->ys_xbadw(w) : nullptr; }
template <class T> inline const char *xbadof(const Cp<T> &p, FWalk &w) { return p && w.seen.insert(p.raw()).second ? xbadof(*p, w) : nullptr; }
template <class S> inline const char *xbadof(const std::vector<S> &v, FWalk &w) { for (auto &e : v) if (const char *b = xbadof(e, w)) return b; return nullptr; }
template <class S> inline const char *xbadof(const Lst<S> &v, FWalk &w) { for (auto &e : v) if (const char *b = xbadof(e, w)) return b; return nullptr; }
template <class... S> inline const char *xbadof(const std::variant<S...> &u, FWalk &w) { return std::visit([&](const auto &x) { return xbadof(x, w); }, u); }
template <class... S> inline const char *xbadof(const OT<S...> &t, FWalk &w) { const char *r = nullptr; std::apply([&](const auto &...e) { ((r = r ? r : xbadof(e, w)), ...); }, static_cast<const std::tuple<S...> &>(t)); return r; }
template <class K, class V, class H, class E> inline const char *xbadof(const ::OrdMap<K, V, H, E> &d, FWalk &w) { for (auto &kv : d) if (const char *b = xbadof(kv.second, w)) return b; return nullptr; }
inline const char *Obj::ys_xbad() const { FWalk w; return ys_xbadw(w); }
template <class T> inline void fwalk(const T &, FWalk &) {}
template <class T> inline void fwalk(const op<T> &p, FWalk &w) {
	if (!p || !w.seen.insert(static_cast<const void *>(p.get())).second) return;
	if (const char *why = p->ys_xfz()) raise("TransferError", std::string("a frozen graph shared between tasks cannot hold an object of class '") + p->ys_cname() + "': it has " + why + " (hooked objects are copied, never shared)", 0, 0);
	p->ys_xkids(w);
}
template <class T> inline void fwalk(const Cp<T> &p, FWalk &w) { if (p && w.seen.insert(p.raw()).second) fwalk(*p, w); }
template <class S> inline void fwalk(const std::vector<S> &v, FWalk &w) { for (auto &e : v) fwalk(e, w); }
template <class S> inline void fwalk(const Lst<S> &v, FWalk &w) { for (auto &e : v) fwalk(e, w); }
template <class... S> inline void fwalk(const std::variant<S...> &u, FWalk &w) { std::visit([&](const auto &x) { fwalk(x, w); }, u); }
template <class... S> inline void fwalk(const OT<S...> &t, FWalk &w) { std::apply([&](const auto &...e) { (fwalk(e, w), ...); }, static_cast<const std::tuple<S...> &>(t)); }
template <class K, class V, class H, class E> inline void fwalk(const ::OrdMap<K, V, H, E> &d, FWalk &w) { for (auto &kv : d) fwalk(kv.second, w); }
// `spawn<<@const x>>` of a task: the VM shares the frozen value; a graph that holds a hooked object is refused. Here the task gets a copy (a const value cannot show the difference); the object keeps its const mark
template <class T> inline T xfer_frozen(const T &x, int line, int col) {
	FWalk w;
	try { fwalk(x, w); } catch (Error &e) { raise("TransferError", e.message(), line, col); }
	return xfer_cap(x);
}
template <class T> struct XNeed : std::false_type {};
template <> struct XNeed<V> : std::true_type {};     // N10: the VM's own values are copied by the VM's transfer rules
template <> struct XNeed<Bytes> : std::true_type {};
template <> struct XNeed<Vec> : std::true_type {}; // does a copy of T have to walk it (an object, a shared cell)?
template <class T> struct XNeed<op<T>> : std::true_type {};
template <class T> struct XNeed<Cp<T>> : std::true_type {};
template <class S> struct XNeed<std::vector<S>> : XNeed<S> {};
template <class S> struct XNeed<Lst<S>> : XNeed<S> {};
template <class S> struct XNeed<std::optional<S>> : XNeed<S> {};
template <class... S> struct XNeed<std::tuple<S...>> : std::disjunction<XNeed<S>...> {};
template <class... S> struct XNeed<OT<S...>> : std::disjunction<XNeed<S>...> {};
template <class... S> struct XNeed<std::variant<S...>> : std::disjunction<XNeed<S>...> {};
template <class K, class V, class H, class E> struct XNeed<::OrdMap<K, V, H, E>> : std::disjunction<XNeed<K>, XNeed<V>> {};
template <class T> inline op<T> xfer(op<T> x) { DMemo m; m.xf = true; m.nohook = x.use_count() <= 1 ? static_cast<const void *>(x.get()) : nullptr; return deep(x, m); } // by value: a temporary is the only holder (moved), a variable is held twice
template <class T> inline op<T> xfer_cap(op<T> x) { DMemo m; m.xf = true; m.silent = true; m.nohook = x.use_count() <= 1 ? static_cast<const void *>(x.get()) : nullptr; return deep(x, m); }
template <class T> inline T xfer_cap(const T &x) { DMemo m; m.xf = true; m.silent = true; return deep(x, m); } // a capture of a task body: nothing the closure holds ever runs its destructor
template <class T> inline T xfer(const T &x) { if constexpr (XNeed<T>::value) { DMemo m; m.xf = true; return deep(x, m); } else return x; }
template <class T> inline op<T> xjoin(const op<T> &x) { DMemo m; m.xf = true; m.nohook = x.get(); return deep(x, m); } // join(): the result is held by the task alone
template <class T> inline T xjoin(const T &x) { return xfer(x); }

// a field read / method call / field store through a handle that is None (the checker's narrowing is not sound after `f(@x)`): the VM's AttributeError texts
[[noreturn]] void raise_none_get(const char *name, int line, int col);	// "Cannot read property 'name' of None"
[[noreturn]] void raise_none_call(const char *name, int line, int col); // "None() has no method 'name'"
[[noreturn]] void raise_none_set(int line, int col);							// "Cannot set property on non-object"
template <class T> inline T *nn_get(const op<T> &p, const char *name, int line, int col) { if (__builtin_expect(!p, 0)) raise_none_get(name, line, col); return p.get(); }
template <class T> inline T *nn_call(const op<T> &p, const char *name, int line, int col) { if (__builtin_expect(!p, 0)) raise_none_call(name, line, col); return p.get(); }
template <class T> inline T *nn_set(const op<T> &p, int line, int col) { if (__builtin_expect(!p, 0)) raise_none_set(line, col); return p.get(); }
template <class T> inline std::string typeof_o(const op<T> &p) { return p ? "instance" : "None"; }
// Class tests. A class without subclasses is emitted `final`: an object is one of them exactly when its type_info is the class's own, one comparison of addresses (a dynamic_cast walks
// the class tree and compares names). The program is one executable, so a class has one type_info.
template <class T, class U> inline bool exactly(const U *p) {
#ifdef _MSC_VER
	return typeid(*p) == typeid(T);
#else
	return &typeid(*p) == &typeid(T);
#endif
}
template <class T, class U, class = void> struct down_static : std::false_type {}; // false: U is a virtual base of T (classes with several parents) or no base at all
template <class T, class U> struct down_static<T, U, std::void_t<decltype(static_cast<T *>(std::declval<U *>()))>> : std::true_type {};
template <class T, class U> inline T *down(U *p) {
	if (!p) return nullptr;
	if constexpr (down_static<T, U>::value) {
		if (exactly<T>(p)) return static_cast<T *>(p);
		if constexpr (std::is_final<T>::value) return nullptr;
	}
	return dynamic_cast<T *>(p);
}
template <class T, class U> inline bool obj_is(const op<U> &p) { return down<T>(p.get()) != nullptr; } // `o is C` on a value whose static class is an ancestor of C (null: false)
template <class T, class U> inline op<T> downcast(const op<U> &p) { op<T> r(down<T>(p.get())); return p.cv() ? r.cview() : r; } // `o is C as v` (after the `is` test): v is as const as o
template <class T, class U> inline bool is_a(const op<U> &p) { return down<T>(p.get()) != nullptr; }

// ---- objects held in place (held): what the functions above do for a handle
template <class T> inline std::string fmt_o(const held<T> &p) { return p ? p->ys_str() : std::string("None"); }
template <class T> inline std::string lstr_o(const held<T> &p) { return p ? p->ys_lstr() : std::string("None"); }
template <class T> inline std::string dfmt(const held<T> &p) { return lstr_o(p); }
template <class T> inline std::string fmt_lo(const std::vector<held<T>> &v) { std::string r = "["; for (size_t i = 0; i < v.size(); i++) { if (i) r += ", "; r += lstr_o(v[i]); } return r + "]"; }
template <class S> inline std::string fmt_g(const Lst<Cp<Lst<S>>> &v);
template <class T> inline std::string fmt_row(const Lst<op<T>> &v) { return fmt_lo(v); }
template <class T> inline std::string fmt_row(const Lst<held<T>> &v) { return fmt_lo(v); }
template <class S> inline std::string fmt_row(const Lst<S> &v) { return fmt_g(v); }
template <class S> inline std::string fmt_g(const Lst<Cp<Lst<S>>> &v) { std::string r = "["; for (size_t i = 0; i < v.size(); i++) r += (i ? ", " : "") + fmt_row(*v[i]); return r + "]"; } // a list of rows of objects
template <class... T> inline std::string dfmt(const std::tuple<T...> &t);
template <class... T> inline std::string fmt_g(const Lst<Cp<OT<T...>>> &v) { std::string r = "["; for (size_t i = 0; i < v.size(); i++) r += (i ? ", " : "") + dfmt(static_cast<const std::tuple<T...> &>(*v[i])); return r + "]"; } // a list of tuples that hold objects
template <class S> inline std::string dfmt(const Cp<Lst<S>> &p) { return fmt_row(*p); } // a list of objects held by a dict
template <class T> inline bool oeq(const held<T> &a, const held<T> &b) { return a && b ? a->ys_ideq(*b) : !a && !b; }
template <class T, class U> inline bool oeq(const held<T> &a, const held<U> &b) { return !a && !b; } // (objects of two unrelated classes)
template <class T, class U> inline bool oeq(const held<T> &a, const op<U> &b) { return !a && !b; }
template <class T, class U> inline bool oeq(const op<T> &a, const held<U> &b) { return !a && !b; }
template <class T> inline bool feq(const held<T> &a, const held<T> &b) { return oeq(a, b); }
template <class T> inline bool deq(const held<T> &a, const held<T> &b) { return oeq(a, b); }
template <class T> inline bool feq(const std::vector<held<T>> &a, const std::vector<held<T>> &b) {
	if (a.size() != b.size()) return false;
	for (size_t i = 0; i < a.size(); i++) if (!oeq(a[i], b[i])) return false;
	return true;
}
template <class T> inline held<T> dp(const held<T> &p, Memo &m) { NestGuard g; held<T> r(p); if constexpr (T::ys_deep) if (r) r->ys_deepen(m); return r; }
template <class T> inline std::vector<held<T>> dp(const std::vector<held<T>> &v, Memo &m) {
	if (v.empty()) return {};
	NestGuard g;
	std::vector<held<T>> r(v);
	if constexpr (T::ys_deep) for (auto &e : r) if (e) e->ys_deepen(m);
	return r;
}
template <class K, class T, class H> inline OrdMap<K, held<T>, H> dp(const OrdMap<K, held<T>, H> &d, Memo &m) { OrdMap<K, held<T>, H> r(d); if constexpr (T::ys_deep) for (auto &kv : r) if (kv.second) kv.second->ys_deepen(m); return r; }
template <class T> inline held<T> dp_el(const held<T> &x, Memo &m) { return dp(x, m); }
template <class T> inline held<T> deep(const held<T> &p, DMemo &m) {
	if constexpr (T::ys_deep) {
		if (!m.objs || !p) return p;
		if (!m.om) { m.om = new Memo; m.omdel = [](void *q) { delete static_cast<Memo *>(q); }; }
		held<T> r(p);
		if (m.xf) r->ys_xdeepen(m);
		else r->ys_deepen(*static_cast<Memo *>(m.om));
		return r;
	} else return p;
}
template <class T> struct XNeed<held<T>> : std::bool_constant<T::ys_deep> {};
template <class T> inline T *nn_get(const held<T> &p, const char *name, int line, int col) { if (__builtin_expect(!p, 0)) raise_none_get(name, line, col); return p.operator->(); }
template <class T> inline T *nn_call(const held<T> &p, const char *name, int line, int col) { if (__builtin_expect(!p, 0)) raise_none_call(name, line, col); return p.operator->(); }
template <class T> inline std::string typeof_o(const held<T> &p) { return p ? "instance" : "None"; }
template <class T, class U> inline bool obj_is(const held<U> &p) { return (bool)p; } // (its class has no subclass)
template <class T, class U> inline bool is_a(const held<U> &p) { return (bool)p; }
template <class T, class U> inline held<U> downcast(const held<U> &p) { return p; }
template <class T> inline held<T> ctag(const held<T> &p) { return p; }
template <class T> inline held<T> ctag_if(bool, const held<T> &p) { return p; }
template <class H, class C> inline C ctag_as(const held<H> &, const C &c) { return c; }

// ---------------------------------------------------------------------------------------------------- dicts (docs/strict-mode-log-s7.md)
// The VM's dict is OrdMap<Value, Value, ValueHash, ValueEqual> (include/ylang/ordtable.hpp); a typed OrdMap iterates in insertion order exactly
// like it, so a dict prints and loops in the same order in the VM and in native code (the hash only decides speed, never order).
template <class T> struct DH;
template <> struct DH<i64> { std::size_t operator()(const i64 &k) const { return std::hash<i64>{}(k) + 0x9e3779b9; } };
// a string of up to 16 bytes is hashed inline (two overlapping loads, one multiply); longer ones by the library. The hash only decides speed, never the order of a dict
inline std::size_t sh_hash(const char *p, std::size_t n) {
	if (n > 16) return std::hash<std::string_view>{}(std::string_view(p, n)) + 0x9e3779b9;
	std::uint64_t a, b;
	if (n >= 8) { std::memcpy(&a, p, 8); std::memcpy(&b, p + n - 8, 8); }
	else if (n >= 4) { std::uint32_t x, y; std::memcpy(&x, p, 4); std::memcpy(&y, p + n - 4, 4); a = x; b = y; }
	else if (n > 0) { a = (std::uint8_t)p[0] | ((std::uint64_t)(std::uint8_t)p[n >> 1] << 8); b = (std::uint8_t)p[n - 1]; }
	else { a = 0; b = 0; }
	std::uint64_t h = (a ^ (b * 0xff51afd7ed558ccdull) ^ ((std::uint64_t)n << 56)) * 0x9E3779B97F4A7C15ull;
	return (std::size_t)(h ^ (h >> 29));
}
template <> struct DH<std::string> { std::size_t operator()(const std::string &k) const { return sh_hash(k.data(), k.size()); } };
// a list of ints, floats or bools as a set element (a set of lists: the elements are copies, hashed and compared by content; the order of a loop is this table's, not the VM's)
template <class T> inline std::size_t dh_elem(const T &x) { return std::hash<T>{}(x); }
inline std::size_t dh_elem(const B8 &x) { return (bool)x ? 1 : 0; }
template <class T> struct DH<std::vector<T>> {
	std::size_t operator()(const std::vector<T> &v) const { std::size_t h = v.size() + 0x9e3779b9; for (auto &e : v) h = h * 1000003u ^ dh_elem(e); return h; }
};
template <class... T> struct DH<std::tuple<T...>> { // a tuple of ints / strings as a key
	std::size_t operator()(const std::tuple<T...> &t) const { std::size_t h = sizeof...(T) + 0x9e3779b9; std::apply([&](const T &...e) { ((h = h * 1000003u ^ DH<T>{}(e)), ...); }, t); return h; }
};
template <> struct DH<bool> { std::size_t operator()(const bool &k) const { return k ? 0x9e3779b9u + 1 : 0x9e3779b9u; } };
template <> struct DH<double> { std::size_t operator()(const double &k) const { return std::hash<double>{}(k) + 0x9e3779b9; } };
template <class... T> struct DH<std::variant<T...>> { // 8L: a key of several scalar kinds: the alternative's hash mixed with its index
	std::size_t operator()(const std::variant<T...> &k) const { return std::visit([&](const auto &x) { return DH<std::decay_t<decltype(x)>>{}(x) * 31u + k.index(); }, k); }
};
// 8J: an object as a set element / dict key: equal by the class and every field (`oeq`), hashed like the VM's ValueHash of an instance
template <class T> struct OKey {
	op<T> p;
	OKey() = default;
	OKey(op<T> q) : p(std::move(q)) {}
	bool operator==(const OKey &o) const { return oeq(p, o.p); }
};
template <class T> struct DH<OKey<T>> { std::size_t operator()(const OKey<T> &k) const { return k.p->ys_vhash(); } };
template <class T> inline op<T> unkey(const OKey<T> &k) { return k.p; }
template <class X> inline const X &unkey(const X &x) { return x; }
template <class T> inline std::string dfmt(const OKey<T> &k) { return k.p ? k.p->ys_lstr() : std::string("None"); }
template <class T> inline std::string dkey_str(const OKey<T> &k) { return k.p->ys_str(); }
template <class K, class V> using Dict = OrdMap<K, V, DH<K>>;
template <class K, class V, class = std::enable_if_t<is_handle<V>::value>> inline Dict<K, V> ctag(const Dict<K, V> &d) { Dict<K, V> r(d); for (auto &kv : r) kv.second = ctag(kv.second); return r; }
template <class T> inline bool cvh(const op<T> &p) { return p.cv(); }
template <class T> inline bool cvh(const T &) { return false; } // (a raw pointer, a weak field)
template <class T> inline op<T> ctag_if(bool cs, op<T> p) { if (cs) return p.cview(); return p; } // reached through `self` of a method that may run on a const object
template <class T> inline op<T> ctag_if(bool cs, const wp<T> &p) { return ctag_if(cs, p.lock()); }
template <class C, class = std::enable_if_t<!is_handle<C>::value>> inline C ctag_if(bool cs, const C &c) { if (cs) return ctag(c); return c; }
template <class H, class C> inline C ctag_as(H *, const C &c) { return c; } // (a raw pointer is never a const view)
template <class... T> inline std::variant<T...> ctag(const std::variant<T...> &v) { return std::visit([](const auto &x) -> std::variant<T...> { if constexpr (is_handle<std::decay_t<decltype(x)>>::value) return ctag(x); else return x; }, v); } // a variant that holds a handle: a const view of it
template <class H, class C, class = std::enable_if_t<!is_handle<C>::value>> inline C ctag_as(const op<H> &holder, const C &c) { if (holder.cv()) return ctag(c); return c; } // a list / dict copied out of an object that may be a const view
inline std::string dfmt(i64 v) { return std::to_string(v); }
inline std::string dfmt(double v) { return fmt_f(v); }
inline std::string dfmt(bool v) { return v ? "true" : "false"; }
inline std::string dfmt(const std::string &v) { return "\"" + v + "\""; }
inline std::string dfmt(const Num &v) { return fmt_num(v); } // a bigint value

template <class T> inline std::string dfmt(const std::vector<T> &v) { return V::str(vof(v)); } // a list inside a set
template <class... T> inline std::string dfmt(const std::tuple<T...> &t); // (a tuple in a set, or a member of a union key)
template <class K> using Set = OrdSet<K, DH<K>>;
template <class K> inline std::string fmt_set(const Set<K> &s) {
	if (s.empty()) return "{,}";
	std::string r = "{";
	bool first = true;
	for (auto &e : s) { if (!first) r += ", "; first = false; r += dfmt(e); }
	return r + "}";
}
// `$s`: a copy keeps the order
template <class K> inline Set<K> scopy(const Set<K> &s) { return s; }
template <class K, class H> inline void read_back(const V &v, OrdSet<K, H> &dst) { V l = call_func("list", {v}, 0, 0); dst.clear(); for (size_t i = 0; i < V::len(l); i++) { K k; read_back(V::at(l, i), k); dst.insert(k); } } // a set from the library, in its order
template <class K> inline std::vector<K> ssnap(const Set<K> &s) { return std::vector<K>(s.begin(), s.end()); }
inline std::string skey_str(i64 k) { return std::to_string(k); }
inline std::string skey_str(const std::string &k) { return k; }
template <class T> inline std::string skey_str(const std::vector<T> &k) { return V::str(vof(k)); }
template <class... T> inline std::string skey_str(const std::tuple<T...> &k) { return V::str(vof(k)); }
[[noreturn]] void raise_set_missing(const std::string &key, int line, int col); // "Element not found in set: k"
template <class K> inline void sremove(Set<K> &s, const K &k, int line, int col) { if (__builtin_expect(s.erase(k) == 0, 0)) raise_set_missing(skey_str(k), line, col); }
template <class K> inline bool shas(const K &k, const Set<K> &s) { return s.find(k) != s.end(); }
inline std::string dfmt(std::monostate) { return "None"; }
template <class... T> inline std::string dfmt(const std::variant<T...> &u) { return std::visit([](const auto &x) { return dfmt(x); }, u); }
inline std::string dfmt(const ys::Cp<std::vector<i64>> &p) { return fmt_li(*p); } // a list held by a dict
inline std::string dfmt(const ys::Cp<std::vector<double>> &p) { return fmt_lf(*p); }
inline std::string dfmt(const ys::Cp<std::vector<B8>> &p) { return fmt_lb(*p); }
inline std::string dfmt(const ys::Cp<std::vector<ys::Cp<std::string>>> &p) { return fmt_g(*p); }
template <class... U> inline std::string dfmt(const ys::Cp<std::vector<ys::Cp<std::vector<ys::Cp<std::variant<U...>>>>>> &p) { return fmt_g(*p); } // a list of rows of union values held by a dict
template <class K, class V> inline std::string fmt_d(const Dict<K, V> &d) {
	if (d.empty()) return "{:}";
	std::string r = "{";
	bool first = true;
	for (auto &kv : d) { if (!first) r += ", "; first = false; r += dfmt(kv.first) + " : " + dfmt(kv.second); }
	return r + "}";
}
template <class T> struct CellFmt<std::vector<T>> { static std::string f(const std::vector<T> &x) { return V::str(vof(x)); } };
template <class K, class H> struct CellFmt<OrdSet<K, H>> { static std::string f(const OrdSet<K, H> &x) { return fmt_set(x); } };
template <class K, class V, class H> struct CellFmt<OrdMap<K, V, H>> { static std::string f(const OrdMap<K, V, H> &x) { return fmt_d(x); } };
template <class K> inline std::string fmt_g(const std::vector<Cp<Set<K>>> &v) { std::string r = "["; for (size_t i = 0; i < v.size(); i++) r += (i ? ", " : "") + fmt_set(*v[i]); return r + "]"; } // a list of sets
template <class K, class W> inline std::string fmt_g(const std::vector<Cp<Dict<K, W>>> &v) { std::string r = "["; for (size_t i = 0; i < v.size(); i++) r += (i ? ", " : "") + fmt_d(*v[i]); return r + "]"; } // a list of dicts
template <class K, class V> inline std::string dfmt(const ys::Cp<Dict<K, V>> &p) { return fmt_d(*p); }
template <class T> inline std::string dfmt(const std::optional<T> &p) { return p ? dfmt(*p) : std::string("None"); }
// 8M: a dict member of a union is a shared cell like a list member
template <class K, class V> inline bool utruthy_x(const ys::Cp<Dict<K, V>> &x) { return !x->empty(); }
template <class K, class W> inline std::string fmt_ux(const ys::Cp<Dict<K, W>> &x) { return fmt_d(*x); }
template <class K, class V> inline bool ueq_val(const ys::Cp<Dict<K, V>> &a, const ys::Cp<Dict<K, V>> &b) { return *a == *b; } // a dict held by a dict
template <class... T> inline std::string dfmt(const std::tuple<T...> &t) { // a tuple prints (a, b); one element (a,)
	std::string r = "(";
	size_t i = 0;
	std::apply([&](const auto &...e) { ((r += (i++ ? ", " : "") + dfmt(e)), ...); }, t);
	if (sizeof...(T) == 1) r += ',';
	return r + ")";
}
// `skip n` in a loop over an indexed value: ii is the element just run, the VM counter is ii + 1; below 0 it restarts at the first element, above it saturates
// the same for a range loop: ii is the value just run, the VM counter is the number of elements consumed
inline int64_t skip_nz(int64_t n, int line, int col) { // `skip 0` is an error (owner ruling 2026-12-14)
	if (n == 0) raise("ValueError", "skip amount must not be 0", line, col);
	return n;
}
inline void skip_rng(int64_t &ii, int64_t ia, int64_t is, int64_t n) {
	if (__builtin_sub_overflow(n, 1LL, &n)) n = INT64_MIN; // `skip n` ends the round (a `continue` follows) and skips n - 1 more
	int64_t c = (ii - ia) / is + 1;
	if (__builtin_add_overflow(c, n, &c)) c = n > 0 ? INT64_MAX - 1 : INT64_MIN;
	else if (c == INT64_MAX) c = INT64_MAX - 1;
	if (c < 0) c = 0;
	int64_t d;
	if (c == 0) ii = ia - is; // the loop's own step brings it back to the first element
	else if (__builtin_mul_overflow(is, c - 1, &d) || __builtin_add_overflow(ia, d, &ii)) ii = is > 0 ? INT64_MAX / 2 : INT64_MIN / 2; // far beyond any bound
}
inline void skip_idx(size_t &ii, int64_t n) {
	if (__builtin_sub_overflow(n, 1LL, &n)) n = INT64_MIN; // `skip n` ends the round (a `continue` follows) and skips n - 1 more
	int64_t c = (int64_t)ii + 1;
	if (__builtin_add_overflow(c, n, &c)) c = n > 0 ? INT64_MAX - 1 : INT64_MIN;
	else if (c == INT64_MAX) c = INT64_MAX - 1;
	if (c < 0) c = 0;
	ii = (size_t)(c - 1);
}
template <class T0, class... T> inline std::array<T0, 1 + sizeof...(T)> tarr(const std::tuple<T0, T...> &t) { return std::apply([](const auto &...e) { return std::array<T0, 1 + sizeof...(T)>{e...}; }, t); }
template <class... T> inline int64_t tlen(const std::tuple<T...> &) { return (int64_t)sizeof...(T); }
template <size_t I, class T> inline std::tuple_element_t<I, std::decay_t<T>> tget(T &&t) { return std::get<I>(std::forward<T>(t)); } // by value: the tuple may be a temporary
inline std::string dkey_str(i64 k) { return std::to_string(k); }
inline std::string dkey_str(const std::string &k) { return k; }
template <class... T> inline std::string dkey_str(const std::tuple<T...> &k) { return dfmt(k); }
inline std::string dkey_str(double k) { return fmt_f(k); } // 8L: the alternatives of a union key
inline std::string dkey_str(bool k) { return k ? "true" : "false"; }
template <class... T> inline std::string dkey_str(const std::variant<T...> &k) { return std::visit([](const auto &x) { return dkey_str(x); }, k); }
inline void unpack_n(size_t have, size_t want, int line, int col) { if (have != want) raise("ValueError", "Cannot unpack " + std::to_string(have) + " values into " + std::to_string(want) + " variables", line, col); } // 8J: `let a, b = list`
[[noreturn]] void raise_key(const std::string &key, bool del, int line, int col); // "Key not found: k" / "Cannot delete key k: it is not in the dictionary"
template <class K, class V> inline const V &dat(const Dict<K, V> &d, const K &k, int line, int col) {
	auto it = d.find(k);
	if (__builtin_expect(it == d.end(), 0)) raise_key(dkey_str(k), false, line, col);
	return it->second;
}
template <class K, class V> inline V &dat(Dict<K, V> &d, const K &k, int line, int col) {
	auto it = d.find(k);
	if (__builtin_expect(it == d.end(), 0)) raise_key(dkey_str(k), false, line, col);
	return it->second;
}
template <class K, class V> inline V &dref_arg(Dict<K, V> &d, const K &k, int line, int col) { // `f(@d[k])`: a missing key is an error (LT8A)
	auto it = d.find(k);
	if (it == d.end()) raise("KeyError", "Cannot take a reference to a missing dictionary key", line, col);
	return it->second;
}
template <class K, class V> inline V dat(Dict<K, V> &&d, const K &k, int line, int col) { return dat(d, k, line, col); } // a temporary dict: read by value
template <class K, class V> inline void ddel(Dict<K, V> &d, const K &k, int line, int col) {
	if (__builtin_expect(d.erase(k) == 0, 0)) raise_key(dkey_str(k), true, line, col);
}
// set operators: the loops of the VM's EvaluateConstBinary (same insertion sequence, so the same hash order)
template <class K> inline Set<K> set_union(const Set<K> &x, const Set<K> &y) { Set<K> out = x; out.insert(y.begin(), y.end()); return out; }
template <class K> inline Set<K> set_diff(const Set<K> &x, const Set<K> &y) { Set<K> out; for (auto &v : x) if (!y.count(v)) out.insert(v); return out; }
template <class K> inline Set<K> set_inter(const Set<K> &x, const Set<K> &y) { Set<K> out; for (auto &v : x) if (y.count(v)) out.insert(v); return out; }
template <class K> inline bool set_subset(const Set<K> &x, const Set<K> &y) { for (auto &v : x) if (!y.count(v)) return false; return true; }
template <class K> inline void set_clear(Set<K> &s) { auto dying = std::move(s); s.clear(); }
template <class K> inline K set_pop(Set<K> &s, int line, int col) { // LT2: the first element of the table, as the VM's pop
	if (__builtin_expect(s.empty(), 0)) raise("EmptyContainerError", "pop from empty set", line, col);
	auto it = s.begin();
	K v = *it;
	s.erase(it);
	return v;
}
inline std::string set_join(const Set<std::string> &s, const std::string &sep) {
	std::string r;
	size_t i = 0;
	for (const auto &e : s) { r += e; if (++i < s.size()) r += sep; }
	return r;
}
template <class K> inline bool set_same(const Set<K> &x, const Set<K> &y) { return x.size() == y.size() && set_subset(x, y); }
template <class K> inline bool set_superset(const Set<K> &x, const Set<K> &y) { return set_subset(y, x); }
template <class K> inline bool set_disjoint(const Set<K> &x, const Set<K> &y) { for (auto &v : x) if (y.count(v)) return false; return true; }
template <class K> inline Set<K> set_symdiff(const Set<K> &x, const Set<K> &y) { Set<K> out; for (auto &v : x) if (!y.count(v)) out.insert(v); for (auto &v : y) if (!x.count(v)) out.insert(v); return out; }
// mode 0 `<` proper subset, 1 `<=`, 2 `>`, 3 `>=` (the VM's setOrder)
template <class K> inline bool set_ord(int mode, const Set<K> &x, const Set<K> &y) {
	const Set<K> &small = mode < 2 ? x : y, &big = mode < 2 ? y : x;
	bool sub = small.size() <= big.size();
	for (auto it = small.begin(); sub && it != small.end(); ++it) sub = big.count(*it) > 0;
	return sub && (mode == 0 || mode == 2 ? small.size() < big.size() : true);
}
// a < b of two lists of numbers or bools (the VM's lessSeq)
template <class V> inline bool lseq(const V &a, const V &b) {
	size_t n = std::min(a.size(), b.size());
	for (size_t i = 0; i < n; i++) {
		if (a[i] < b[i]) return true;
		if (b[i] < a[i]) return false;
	}
	return a.size() < b.size();
}
// the **kw dict of a call: the keywords are inserted in the order written, a `**dict` in its iteration order
template <class D, class V> inline void kw_add(D &d, const std::string &k, V &&v) { d[k] = std::forward<V>(v); }
// 8M: a `**dict` bound at run time, with the VM's order and texts (vm_ops.cpp): repeated / unknown keys first, then each parameter in turn
template <class D> inline void kw_check(const D &d, const char *fn, std::initializer_list<const char *> fixed, std::initializer_list<const char *> named, bool open, int line, int col) {
	for (auto &kv : d) {
		const std::string &k = kv.first;
		for (auto n : named) if (k == n) raise("TooManyArgumentsError", "Argument '" + k + "' given twice", line, col);
		bool ok = open;
		for (auto n : fixed) ok = ok || k == n;
		if (!ok) raise("UnknownArgumentError", "Unknown keyword argument '" + k + "' for '" + fn + "'", line, col);
	}
}
template <class D> inline void kw_nodup(const D &d, const char *n, int line, int col) { if (d.find(std::string(n)) != d.end()) raise("TooManyArgumentsError", std::string("Argument '") + n + "' given twice (by position and by keyword)", line, col); }
template <class D> inline const typename D::mapped_type *kw_find(const D &d, const char *n) { auto it = d.find(std::string(n)); return it == d.end() ? nullptr : &it->second; }
template <class D> inline void kw_rest(D &out, const D &d, std::initializer_list<const char *> fixed) { for (auto &kv : d) { bool f = false; for (auto n : fixed) f = f || kv.first == n; if (!f) out[kv.first] = kv.second; } }
template <class D> inline void kw_add(D &d, const D &src) { for (auto &kv : src) d[kv.first] = kv.second; }
// `$d`: a copy keeps the order
template <class K, class V> inline Dict<K, V> dcopy(const Dict<K, V> &d) { return d; }
// LT3: `$d` of a dict whose values are lists (shared cells): the lists are copied too, one copy per list (a list held under two keys stays one list)
template <class K, class V> inline Dict<K, V> deep(const Dict<K, V> &d, DMemo &m) { // also the inner dict of a dict of dicts (found by ADL from deep(shared_ptr))
	Dict<K, V> r; for (auto &kv : d) r[kv.first] = deep(kv.second, m); return r;
}
template <class K, class V> inline Dict<K, V> ddeep(const Dict<K, V> &d) { DMemo m; return deep(d, m); }
template <class K, class V> inline void dclear(Dict<K, V> &d) { d.clear(); }
template <class K, class V> inline bool dhas_key(const K &k, const Dict<K, V> &d) { return d.find(k) != d.end(); }
template <class K, class V> inline std::optional<V> dget(const Dict<K, V> &d, const K &k) { auto it = d.find(k); if (it == d.end()) return std::nullopt; return it->second; }
// `d.get(s[i], dflt)` on a dict[str, V]: the key is one byte, hashed and compared as one (the hash of the one-byte string), no string made
template <class V> inline V dget_ch(const Dict<std::string, V> &d, char c, const V &dflt) {
	auto it = d.find_hashed(sh_hash(&c, 1), [c](const std::string &k) { return k.size() == 1 && k[0] == c; });
	return it == d.end() ? dflt : it->second;
}
// `d[s[i]] = v` on a dict[str, V] of scalars: an existing one-byte key takes the value in place, a new one is made once
template <class V> inline void dput_ch(Dict<std::string, V> &d, char c, V v) {
	d.slot_hashed(sh_hash(&c, 1), [c](const std::string &k) { return k.size() == 1 && k[0] == c; }, [c] { return std::string(1, c); }) = std::move(v);
}
// A local `dict[str, V]` of scalars that the function touches only by `d[s[i]] = v` and `d.get(s[i], dflt)` (Emitter::chDictLocals): nothing can see the insertion order, the count or
// the keys, so a table of bytes does. Up to 8 keys sit in two small arrays (one scan, no allocation); the ninth moves them into a 256-slot table.
template <class V> struct ChDict {
	struct Big { V val[256]; bool has[256]; };
	unsigned n = 0;
	char k[8];
	V v[8];
	std::unique_ptr<Big> big;
	V get(char c, const V &dflt) const {
		if (big) return big->has[(unsigned char)c] ? big->val[(unsigned char)c] : dflt;
		for (unsigned j = 0; j < n; j++) if (k[j] == c) return v[j];
		return dflt;
	}
	V *at(char c) {
		if (big) return big->has[(unsigned char)c] ? &big->val[(unsigned char)c] : nullptr;
		for (unsigned j = 0; j < n; j++) if (k[j] == c) return &v[j];
		return nullptr;
	}
	void put(char c, V x) {
		if (big) { big->has[(unsigned char)c] = true; big->val[(unsigned char)c] = std::move(x); return; }
		for (unsigned j = 0; j < n; j++) if (k[j] == c) { v[j] = std::move(x); return; }
		if (n < 8) { k[n] = c; v[n] = std::move(x); n++; return; }
		big.reset(new Big());
		for (unsigned j = 0; j < 8; j++) { big->has[(unsigned char)k[j]] = true; big->val[(unsigned char)k[j]] = std::move(v[j]); }
		big->has[(unsigned char)c] = true;
		big->val[(unsigned char)c] = std::move(x);
	}
};
template <class V> inline V dget_ch(const ChDict<V> &d, char c, const V &dflt) { return d.get(c, dflt); }
template <class V> inline void dput_ch(ChDict<V> &d, char c, V v) { d.put(c, std::move(v)); }
template <class V> inline V dget(const ChDict<V> &d, const std::string &k, const V &dflt) { return d.get(k[0], dflt); } // (the key is always one character)
template <class K, class V> inline V dget(const Dict<K, V> &d, const K &k, const V &dflt) { auto it = d.find(k); return it == d.end() ? dflt : it->second; }
// the slot of k (null: none); it stays where it is until the next insert
template <class K, class V> inline V *dfind(Dict<K, V> &d, const K &k) { auto it = d.find(k); return it == d.end() ? nullptr : &it->second; }
template <class V> inline V *dfind(Dict<std::string, V> &d, char c) {
	auto it = d.find_hashed(sh_hash(&c, 1), [c](const std::string &k) { return k.size() == 1 && k[0] == c; });
	return it == d.end() ? nullptr : &it->second;
}
template <class V> inline V *dfind(ChDict<V> &d, char c) { return d.at(c); }
// `d[k] = v`; k may be a text that d itself holds: a new entry gets its own copy before the table moves
template <class K, class V> inline void dset(Dict<K, V> &d, const K &k, V v) { d.set(k, std::move(v)); }
template <class K, class V> inline std::vector<std::pair<K, V>> dsnap(const Dict<K, V> &d) { return std::vector<std::pair<K, V>>(d.begin(), d.end()); } // a loop runs over a snapshot (probed)
template <class K, class V> inline std::vector<std::pair<K, char>> dsnap_k(const Dict<K, V> &d) { std::vector<std::pair<K, char>> r; r.reserve(d.size()); for (auto &kv : d) r.emplace_back(kv.first, 0); return r; } // a reference loop over objects: keys only, so a replaced object is freed at once
inline void dpush(std::vector<i64> &v, i64 x) { v.push_back(x); }
inline void dpush(std::vector<double> &v, double x) { v.push_back(x); }
inline void dpush(std::vector<B8> &v, bool x) { v.push_back(x); }
inline void dpush(std::vector<ys::Cp<std::string>> &v, const std::string &x) { v.push_back(ys::mkcell<std::string>(x)); }
template <class T> inline void dpush(Lst<op<T>> &v, const op<T> &x) { v.push_back(x); }
template <class T> inline void dpush(Lst<held<T>> &v, const held<T> &x) { v.push_back(x); }
template <class... T> inline void dpush(std::vector<ys::Cp<std::tuple<T...>>> &v, const std::tuple<T...> &x) { v.push_back(ys::mkcell<std::tuple<T...>>(x)); }
template <class L, class K, class V> inline L dkeys(const Dict<K, V> &d) { L r; r.reserve(d.size()); for (auto &kv : d) dpush(r, kv.first); return r; }
template <class L, class K, class V> inline L dvalues(const Dict<K, V> &d) { L r; r.reserve(d.size()); for (auto &kv : d) dpush(r, kv.second); return r; }
template <class L, class K> inline L set_to_list(const Set<K> &s) { std::vector<K> v(s.begin(), s.end()); stableSort(v, [](const K &a, const K &b) { return a < b; }); L r; r.reserve(v.size()); for (auto &e : v) dpush(r, e); return r; } // the VM sorts (to_list of a set)
inline void lpush(std::vector<i64> &v, i64 x) { v.push_back(x); }
inline void lpush(std::vector<double> &v, double x) { v.push_back(x); }
inline void lpush(std::vector<B8> &v, bool x) { v.push_back(x); }
template <class T> inline void lpush(std::vector<ys::Cp<T>> &v, T x) { v.push_back(ys::mkcell<T>(std::move(x))); }
// `list.map(f)` on a list of objects: f runs on each element in order (a snapshot of the handles)
template <class L, class E, class F> inline L list_map(const std::vector<E> &v, const F &f) { std::vector<E> snap(v); L r; r.reserve(snap.size()); for (const E &e : snap) lpush(r, f(e)); return r; }
// sorted_keys / sorted_by_value: stable sort by `<` (keys are int or str; values int, float, bool or str), reversed afterwards when asked (the VM's pairsOf)
template <class L, class K, class V> inline L dsorted_keys(const Dict<K, V> &d, bool rev) { std::vector<K> v; v.reserve(d.size()); for (auto &kv : d) v.push_back(kv.first); stableSort(v, [](const K &a, const K &b) { return a < b; }); if (rev) std::reverse(v.begin(), v.end()); L r; r.reserve(v.size()); for (auto &e : v) dpush(r, e); return r; }
template <class L, class K, class V> inline L dsorted_by_value(const Dict<K, V> &d, bool rev) { std::vector<std::pair<K, V>> v(d.begin(), d.end()); if (rev) stableSort(v, [](const std::pair<K, V> &a, const std::pair<K, V> &b) { return b.second < a.second; }); else stableSort(v, [](const std::pair<K, V> &a, const std::pair<K, V> &b) { return a.second < b.second; }); L r; r.reserve(v.size()); for (auto &kv : v) r.push_back(ys::mkcell<typename L::value_type::element_type>(kv.first, kv.second)); return r; }
template <class L, class K, class V> inline L ditems(const Dict<K, V> &d) { L r; r.reserve(d.size()); for (auto &kv : d) r.push_back(ys::mkcell<typename L::value_type::element_type>(kv.first, kv.second)); return r; }} // namespace ys
namespace ys {
// Lst is a std::vector for every helper that takes one; these generic helpers take any `const T &` and would win over the vector overloads by an exact match
template <class S> inline bool feq(const Lst<S> &a, const Lst<S> &b) { return feq(static_cast<const std::vector<S> &>(a), static_cast<const std::vector<S> &>(b)); }
template <class S> inline bool deq(const Lst<S> &a, const Lst<S> &b) { return deq(static_cast<const std::vector<S> &>(a), static_cast<const std::vector<S> &>(b)); }
// `===` of two objects goes through every container a field holds: the objects inside are compared by their fields too
template <class T> inline bool feq(const Cp<T> &a, const Cp<T> &b) { return a.id() == b.id() || feq(*a, *b); }
template <class K, class W, class H, class E> inline bool feq(const ::OrdMap<K, W, H, E> &a, const ::OrdMap<K, W, H, E> &b) {
	if (a.size() != b.size()) return false;
	for (auto &kv : a) { auto f = b.find(kv.first); if (f == b.end() || !feq(kv.second, f->second)) return false; }
	return true;
}
template <class... T, size_t... N> inline bool feq_each(const std::tuple<T...> &a, const std::tuple<T...> &b, std::index_sequence<N...>) { return (feq(std::get<N>(a), std::get<N>(b)) && ...); }
template <class... T> inline bool feq(const OT<T...> &a, const OT<T...> &b) { return feq_each<T...>(a, b, std::index_sequence_for<T...>()); }
template <class... T> inline bool feq(const std::variant<T...> &a, const std::variant<T...> &b) {
	return a.index() == b.index() && std::visit([&](const auto &x) { return feq(x, std::get<std::decay_t<decltype(x)>>(b)); }, a);
}
template <class S> inline Lst<S> deep(const Lst<S> &v, DMemo &m) { return Lst<S>(deep(static_cast<const std::vector<S> &>(v), m)); }
template <class S> inline V vof(const Lst<S> &x) { return vof(static_cast<const std::vector<S> &>(x)); }
} // namespace ys

#include "strict_native_rt.hpp" // stack_array / span / bitset / ordered_map (D187)

// ---------------------------------------------------------------------------------------------------- FFI (docs/ffi.md): extern functions are called directly
namespace ys {
namespace ffi_rt {
void *resolve(std::initializer_list<const char *> libs, const char *symbol, int l, int c);			 // loads the library, finds the symbol: ImportError like the VM
void *free_fn(std::initializer_list<const char *> libs, const char *name, int l, int c);
[[noreturn]] void nul(const char *fn, const char *param, int l, int c);
inline const char *cstr(const std::string &s, const char *fn, const char *param, int l, int c) {
	if (s.find('\0') != std::string::npos) nul(fn, param, l, c);
	return s.c_str();
}
std::string str_result(const char *p, const char *fn, const char *typeText, int l, int c);				 // NULL and bad UTF-8 raise ValueError
std::optional<std::string> str_opt(const char *p, const char *fn, int l, int c);						 // NULL is None
std::string owned_result(char *p, void *freeFn, const char *fn, const char *typeText, int l, int c); // copy, then free
std::optional<std::string> owned_opt(char *p, void *freeFn, const char *fn, int l, int c);
void errno_pre();
void errno_post();
// ThreadAffinityError (docs/ffi.md): an `extern` block inside a function records the thread that ran it; a call from another thread of a function that only threads bound is refused (the VM's rule, src/ffi_call.cpp)
extern std::atomic<bool> g_nested; // some block ran inside a function: until then check_thread costs one relaxed load
extern int (*thread_ident)(std::string &name); // set by the native task glue: the Thread.start thread of the running task (0 and "main" outside one)
void opened(uint64_t decl);     // the block of this declaration ran here (in a function)
void opened_top(uint64_t decl); // ... at program start (a top-level block: free to use in every thread)
void check_thread_slow(uint64_t decl, const char *fn, int l, int c);
inline void check_thread(uint64_t decl, const char *fn, int l, int c) { if (__builtin_expect(g_nested.load(std::memory_order_relaxed), 0)) check_thread_slow(decl, fn, l, c); }
} // namespace ffi_rt
} // namespace ys
#endif
