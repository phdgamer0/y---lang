#pragma once
#ifdef _MSC_VER
#include "msvc_compat.hpp" // the GCC builtins used below; libraries do not get the /FI of y---lang's own targets (found next to this header, whatever -I the library uses)
#endif
#ifndef YLANG_STRICT_RT_CORE_HPP
#define YLANG_STRICT_RT_CORE_HPP
// Run-time header of the native backend for `#mode=strict` files (docs/strict-mode-log-s3.md).
// It includes NO VM header: plain C++ types, inline fast paths, and declarations of out-of-line slow paths that
// libylang_core.so implements (src/strict_rt.cpp). Generated code includes only this file.
#include <atomic>
#include "ylang/stable_sort.hpp"
#include "ylang/slab.hpp"
#include <algorithm>
#include <limits>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <variant>
#include <unordered_map>
#include <vector>
// Per-worker state (docs/concurrency-workers.md): the globals a running program owns (call depth, stack floor, try registrations, ...) are thread_local: with several
// workers every worker thread has its own copy, and the task switch hooks (strict_task_rt.cpp) swap them between the tasks of one worker. A task never changes worker
// once it runs. `initial-exec`: one `%fs:` load, no __tls_get_addr call, although libylang_core is a shared library.
#if defined(__GNUC__) || defined(__clang__)
#define YS_TLS thread_local __attribute__((tls_model("initial-exec")))
#else
#define YS_TLS thread_local
#endif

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
// A handle for a while: it names an object that a list or a field keeps all the time (the emitter proved it), so nothing is counted. With `c` it is a const view.
template <class T> union Lent {
	op<T> v;
	explicit Lent(const op<T> &x, bool c = false) {
		uintptr_t b;
		static_assert(sizeof(op<T>) == sizeof b, "a handle is one pointer");
		std::memcpy(&b, static_cast<const void *>(&x), sizeof b);
		if (cvt<T>::value && c && b) b |= 1;
		std::memcpy(static_cast<void *>(&v), &b, sizeof b);
	}
	Lent(const Lent &) = delete;
	explicit Lent(op<T> &&, bool = false) = delete; // a temporary would be gone at once
	~Lent() {} // (the count was never raised)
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
// an optional that sets only its flag when empty (a std::optional of a big class in `held` zeroed all of its bytes); the code tests has_value() before every use of the value
template <class T> class OptBox {
	union { T v_; };
	bool has_ = false;
public:
	OptBox() noexcept {}
	explicit OptBox(const T &x) : has_(true) { ::new ((void *)&v_) T(x); }
	OptBox(const OptBox &o) : has_(o.has_) { if (has_) ::new ((void *)&v_) T(o.v_); }
	OptBox(OptBox &&o) noexcept(std::is_nothrow_move_constructible_v<T>) : has_(o.has_) { if (has_) ::new ((void *)&v_) T(std::move(o.v_)); }
	OptBox &operator=(const OptBox &o) { if (this != &o) { if (!o.has_) reset(); else if (has_) v_ = o.v_; else { ::new ((void *)&v_) T(o.v_); has_ = true; } } return *this; }
	OptBox &operator=(OptBox &&o) noexcept(std::is_nothrow_move_constructible_v<T> && std::is_nothrow_move_assignable_v<T>) { if (this != &o) { if (!o.has_) reset(); else if (has_) v_ = std::move(o.v_); else { ::new ((void *)&v_) T(std::move(o.v_)); has_ = true; } } return *this; }
	~OptBox() { reset(); }
	bool has_value() const { return has_; }
	T &operator*() { return v_; }
	const T &operator*() const { return v_; }
	void reset() { if (has_) { has_ = false; v_.~T(); } }
	T &emplace() { reset(); ::new ((void *)&v_) T(); has_ = true; return v_; }
};
template <class T> class held {
	std::conditional_t<T::ys_opt, OptBox<T>, T> v_{};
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
// a method that takes `ys_cs` (it runs on a const object when the bit is set): a write to `self` raises where it is, in the VM's words
template <class T> inline T *wo(bool cs, T *p, const char *prop, int line, int col) {
	if (__builtin_expect(cs, 0)) raise("ConstError", std::string("Cannot change property '") + prop + "' of a const object", line, col);
	return p;
}
template <class T> inline T *wm(bool cs, T *p, const char *method, int line, int col) {
	if (__builtin_expect(cs, 0)) raise("ConstError", std::string("Cannot call mutating method '") + method + "' on const object", line, col);
	return p;
}
template <class T> inline T *wcv(bool cs, T *p, int line, int col) {
	if (__builtin_expect(cs, 0)) raise("ConstError", "Cannot modify a const value", line, col);
	return p;
}
// what a method handed out of a const object (the result `r`, the call is over): a write to it raises where the write is
template <class R> inline R &&wchk(R &&r, bool cs, const char *msg, int line, int col) {
	if (__builtin_expect(cs, 0)) raise("ConstError", msg, line, col);
	return std::forward<R>(r);
}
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
extern const std::vector<const char *> &dtor_tries; // what a __destruct__ catches: every error (so that none of them counts as uncaught), but it is no `catch Warning` for a warning
extern void (*dtor_hook)(bool); // a program with tasks: a __destruct__ begins (true) or has ended (false); in a cancelled task its waits are not cancelled
Error *pend_swap(Error *e); // `e` (null: none) becomes the failure that waits (g_pend); gives the one that waited
struct DtorRun { // around a __destruct__. A failure that waits for the end of the scope that is being left must not surface inside it
	TryReg tr{&dtor_tries};
	Error *held = __builtin_expect(g_pend, 0) ? pend_swap(nullptr) : nullptr;
	void (*const hook)(bool) = dtor_hook;
	DtorRun() { if (hook) hook(true); }
	DtorRun(const DtorRun &) = delete;
	~DtorRun() {
		if (hook) hook(false);
		if (__builtin_expect(held != nullptr, 0)) delete pend_swap(held); // only the first one waits
	}
};
int64_t err_code(const char *type); // the default code of a built-in error type
[[noreturn]] __attribute__((cold)) void raise_recursion(int file = 0); // file: 1,000,000 * the number of the file of the code, see set_files
[[noreturn]] __attribute__((cold)) void raise_index(int line, int col);			// "List index out of range"
[[noreturn]] __attribute__((cold)) void raise_zero_div(int line, int col);			// "Division by zero"
[[noreturn]] __attribute__((cold)) void raise_zero_mod(int line, int col);			// "Modulo by zero"
[[noreturn]] __attribute__((cold)) void raise_str_index(const char *msg, int line, int col);
[[noreturn]] __attribute__((cold)) void raise_assert(const std::string &msg, bool hasMsg, int line, int col);
int run_main(const char *script, void (*body)());
// S23: the words of the command line. The VM runs `ymm script words...`: `main(*args)` gets the script name and the words, `main(args)` one list of the words
inline int g_argc = 1;
void set_files(const char *const *names); // the program and the files it imports: a line number over 1,000,000 is 1,000,000 * the place in this list + the line in that file
int shown_line(int line); // the line without its file, for a text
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
[[noreturn]] void sys_exit(i64 code, int line, int col); // `System.Exit(n)`
[[noreturn]] void exit_program(i64 code, int line, int col); // `exit(n)`: output flushed, no finally block runs (the VM's exit)

// ---------------------------------------------------------------------------------------------------- frames
extern long max_depth; // 20,000 unless YMM_MAX_DEPTH says otherwise (read at start-up)
inline YS_TLS int frames_left = 19999; // max_depth minus the calls that are open now; it starts one lower: the VM counts the frame of the script itself
inline YS_TLS char *stack_floor = nullptr; // the lowest address the program may use (set when the body starts)
inline YS_TLS bool small_stack = false; // in a task (64 KB)
// Little stack left? A task has room for a few hundred calls only, and a limit above the default (`--max-depth`, YMM_MAX_DEPTH) can need more stack than the program has (A7)
// (__builtin_frame_address(0) would take a register from every function for a frame pointer)
#ifdef __x86_64__
#define YS_SP "rsp"
#else
#define YS_SP "sp"
#endif
#if defined(__clang__) && (defined(__x86_64__) || defined(__aarch64__))
register char *sp_now __asm__(YS_SP); // clang gives a local variable no value of its own here: without optimization it wrote garbage into the stack pointer
#endif
__attribute__((always_inline)) inline bool stack_low(size_t need = 0) { // `need`: bytes that must be free as well
#if defined(__clang__) && (defined(__x86_64__) || defined(__aarch64__))
	return sp_now - need < stack_floor;
#elif defined(__GNUC__) && !defined(__MINGW32__) && (defined(__x86_64__) || defined(__aarch64__))
	register char *sp __asm__(YS_SP);
	__asm__("" : "+r"(sp));
	return sp - need < stack_floor;
#else
	return (char *)__builtin_frame_address(0) - need < stack_floor;
#endif
}
[[noreturn]] __attribute__((noinline, cold)) void frame_raise(int file); // (it never returns: a call that could come back would cost every function registers)
#ifdef __MINGW32__
__attribute__((noinline)) void frame_slow(int file);
__attribute__((noinline)) bool room_slow(size_t bytes);
#endif
struct Frame {
	__attribute__((always_inline)) explicit Frame(int file = 0) { // inline in every function: counting down makes the count and its test one instruction and a branch
#ifdef __MINGW32__
		if (__builtin_expect(--frames_left < 0, 0)) frame_raise(file);
		if (__builtin_expect(small_stack, 0)) frame_slow(file); // out of line: with the address of the frame in every function, errors raised in native tasks were lost on Windows (suspected: it upsets the unwinder)
#else
		if (__builtin_expect(--frames_left < 0, 0) || __builtin_expect(stack_low(), 0)) frame_raise(file);
#endif
	}
	~Frame() { ++frames_left; }
};
// B4: a recursion that passes `p - k` (k >= 1) and calls only while p >= lo has at most p0 - lo + 1 frames below an entry with p = p0: true when they all fit under the
// limit the checked frames use (with spare), so the frame-free clone can run it
inline bool rec_ok(int64_t p0, int64_t lo) {
	int64_t d;
	if (__builtin_expect(__builtin_sub_overflow(p0, lo, &d), 0)) return false;
	const int64_t left = max_depth > 20000 ? frames_left - (max_depth - 20000) : frames_left; // the clone does not look at the stack: 20,000 calls always fit, but not in a task
	return d < left - 4 && !small_stack;
}
inline bool leaf_ok() { return frames_left > 0; }
// Are `levels` nested calls and the stack they need free? Then the functions below this entry neither count nor ask (src/transpiler/strict_emit_levels.cpp)
__attribute__((always_inline)) inline bool room(int levels, size_t bytes) {
#ifdef __MINGW32__
	return __builtin_expect(frames_left >= levels, 1) && (__builtin_expect(!small_stack, 1) || room_slow(bytes)); // (out of line: see Frame)
#else
	return __builtin_expect(frames_left >= levels, 1) && __builtin_expect(!stack_low(bytes), 1);
#endif
}
inline void leaf_check(int file = 0) { if (__builtin_expect(frames_left <= 0, 0)) raise_recursion(file); }

// ---------------------------------------------------------------------------------------------------- ints with growth
// Every int expression that can leave 64 bits is evaluated as an I: v is the value, b (non-null) a boxed BigInt that
// does not fit 64 bits. A store into a typed int calls to_int, which raises the VM's TypeError for a boxed value.
// A bigint that fits 64 bits needs no box: b is small_big and v is the value. Only to_bg makes one; the runtime reads b as a box only where big_boxed says so.
struct Big;
struct I {
	i64 v;
	Big *b;
};
static Big *const small_big = reinterpret_cast<Big *>(1);
inline bool big_boxed(I x) { return (uintptr_t)x.b > 1; }
inline I mk(i64 v) { return I{v, nullptr}; }
i64 exit_code(I x, int line, int col); // the status of `exit(<checked int>)`: a value beyond 64 bits is the VM's ValueError
inline double fneg(double x) { return -x; } // IEEE negation: -(0.0) is -0.0, as in the VM
I slow_clone(I a);
I big_lit(const char *dec); // an integer literal that does not fit 64 bits
I to_bg(I x); // a value entering a `bigint` parameter or result: a small int becomes a (small) BigInt, as the VM's coercion does
inline I clone(I a) { return (uintptr_t)a.b > 1 ? slow_clone(a) : a; }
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
inline void big_drop(Big *b) { if ((uintptr_t)b > 1) big_free(b); } // (the tag of a small bigint has nothing to free; big_free itself accepts it too: only the places that free small bigints all the time skip the call)
inline bool is_big(I x) { if (__builtin_expect(x.b == nullptr, 1)) return false; big_free(x.b); return true; } // `x is bigint`
// a temporary that holds an I while the rest of an expression is evaluated: freed if that raises; converting it to an I (the argument of the operation that
// consumes it) hands the box over
struct IT {
	I i;
	IT(I x) : i(x) {}
	IT(const IT &) = delete;
	IT &operator=(const IT &) = delete;
	operator I() { I r = i; i.b = nullptr; return r; }
	~IT() { if (i.b) big_drop(i.b); }
};
inline void drop(I x) { if (x.b) big_drop(x.b); } // evaluated and thrown away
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
	IOwn &operator=(I x) { if (b) big_drop(b); v = x.v; b = x.b; return *this; }
	~IOwn() { if (b) big_drop(b); }
};
inline i64 to_int(I x, int sink, const char *name, int line, int col) {
	if (__builtin_expect(x.b != nullptr, 0)) raise_big(x.b, sink, name, line, col);
	return x.v;
}
// `f(@s)` for a parameter `@p: int`, with an inferred int s that may have left 64 bits: the callee works on the plain number
inline i64 &iref(I &s, const char *name, int line, int col) {
	if (__builtin_expect(s.b != nullptr, 0)) raise_big(clone(s).b, S_PARAM, name, line, col);
	return s.v;
}
inline I add(I a, I b) {
	i64 r;
	if (__builtin_expect(((uintptr_t)a.b | (uintptr_t)b.b) <= 1 && !__builtin_add_overflow(a.v, b.v, &r), 1)) return I{r, nullptr};
	return slow_bin(ADD, a, b, 0, 0);
}
inline I sub(I a, I b) {
	i64 r;
	if (__builtin_expect(((uintptr_t)a.b | (uintptr_t)b.b) <= 1 && !__builtin_sub_overflow(a.v, b.v, &r), 1)) return I{r, nullptr};
	return slow_bin(SUB, a, b, 0, 0);
}
inline I mul(I a, I b) {
	i64 r;
	if (__builtin_expect(((uintptr_t)a.b | (uintptr_t)b.b) <= 1 && !__builtin_mul_overflow(a.v, b.v, &r), 1)) return I{r, nullptr};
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
	if (__builtin_expect((uintptr_t)a.b <= 1 && a.v != INT64_MIN, 1)) return I{-a.v, nullptr};
	return slow_neg(a);
}
inline I fdiv(I a, I b, int line, int col) { // `//` floors
	if (__builtin_expect(((uintptr_t)a.b | (uintptr_t)b.b) <= 1 && b.v != 0 && b.v != -1, 1)) {
		i64 q = a.v / b.v, r = a.v - q * b.v;
		return I{(r != 0 && ((r ^ b.v) < 0)) ? q - 1 : q, nullptr};
	}
	return slow_bin(FDIV, a, b, line, col);
}
inline I mod(I a, I b, int line, int col) {
	if (__builtin_expect(((uintptr_t)a.b | (uintptr_t)b.b) <= 1 && b.v != 0 && b.v != -1, 1)) {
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
// std::vector::reserve of the library is never inlined: an empty list gets its first block here (the same allocation, the same capacity)
#if defined(__GLIBCXX__) && !defined(_GLIBCXX_DEBUG)
template <class S> struct VecParts : std::vector<S> {
	static void set(std::vector<S> &v, S *b, S *p, S *e) { auto &i = v.*(&VecParts::_M_impl); i._M_start = b; i._M_finish = p; i._M_end_of_storage = e; }
};
template <class V> inline void vroom(V &v, size_t n) {
	if (v.capacity() == 0 && n) { using S = typename V::value_type; S *b = std::allocator<S>().allocate(n); VecParts<S>::set(v, b, b, b + n); }
	else v.reserve(n);
}
#else
template <class V> inline void vroom(V &v, size_t n) { v.reserve(n); }
#endif
// B7: room for the `append`s of a counted loop (capped: a huge bound must not turn into an early MemoryError)
// room for the n elements a counted loop appends to v (at most 128 MiB ahead). A list that needs more again and again still doubles: the loop may stand inside another one
template <class V> inline void reserve_for(V &v, int64_t n) {
	const int64_t most = (int64_t)((1u << 27) / sizeof(typename V::value_type));
	const size_t want = v.size() + (size_t)(n < 0 ? 0 : n < most ? n : most);
	if (want > v.capacity()) vroom(v, want > v.size() * 2 ? want : v.size() * 2);
}
// the same for a loop that may append n elements, or fewer: a short one gets the room at once
template <class V> inline void reserve_few(V &v, int64_t n) { if (n > 1 && n <= 32) reserve_for(v, n); }
// fills a new list, about n elements: the end of the list is a local variable here (push_back loads and stores it in the list for every element)
#if defined(__GLIBCXX__) && !defined(_GLIBCXX_DEBUG)
template <class L> class Filler {
	using S = typename L::value_type;
	struct Parts { S *b, *p, *e; };
	L &l_;
	Parts a_;
	static __attribute__((noinline)) Parts grown(Parts o) {
		const size_t n = (size_t)(o.p - o.b), room = n ? n * 2 : 4;
		S *b = std::allocator<S>().allocate(room);
		for (size_t i = 0; i < n; i++) { ::new ((void *)(b + i)) S(std::move(o.b[i])); o.b[i].~S(); }
		if (o.b) std::allocator<S>().deallocate(o.b, n);
		return {b, b + n, b + room};
	}
public:
	Filler(L &l, size_t n) : l_(l), a_{nullptr, nullptr, nullptr} { if (n) { a_.b = a_.p = std::allocator<S>().allocate(n); a_.e = a_.b + n; } }
	Filler(const Filler &) = delete;
	template <class X> __attribute__((always_inline)) void put(X &&x) {
		if (__builtin_expect(a_.p == a_.e, 0)) a_ = grown(a_);
		::new ((void *)a_.p) S(std::forward<X>(x));
		++a_.p;
	}
	~Filler() { VecParts<S>::set(l_, a_.b, a_.p, a_.e); }
};
#else
template <class L> class Filler {
	L &l_;
public:
	Filler(L &l, size_t n) : l_(l) { l.reserve(n); }
	template <class X> void put(X &&x) { l_.push_back(std::forward<X>(x)); }
};
#endif
// a loop (at `pos` of start .. stop) whose inner loops append to v, which had `before` elements in front of it: once the next turn may not fit, room for the turns left at the rate so far (at most 64 MiB ahead)
size_t room_wanted(size_t size, double more, size_t bytes); // (numbers only: v stays in registers)
template <class V> inline void room_ahead(V &v, size_t before, int64_t start, int64_t pos, int64_t stop) {
	const double done = (double)(pos > start ? pos - start : start - pos), grown = (double)v.size() - (double)before;
	if (__builtin_expect((double)(v.capacity() - v.size()) * done < grown, 0)) v.reserve(room_wanted(v.size(), grown * ((double)(stop > pos ? stop - pos : pos - stop) / done), sizeof(typename V::value_type)));
}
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
inline bool lt(I a, I b) { return __builtin_expect(((uintptr_t)a.b | (uintptr_t)b.b) <= 1, 1) ? a.v < b.v : slow_cmp(0, a, b); }
inline bool le(I a, I b) { return __builtin_expect(((uintptr_t)a.b | (uintptr_t)b.b) <= 1, 1) ? a.v <= b.v : slow_cmp(1, a, b); }
inline bool gt(I a, I b) { return __builtin_expect(((uintptr_t)a.b | (uintptr_t)b.b) <= 1, 1) ? a.v > b.v : slow_cmp(2, a, b); }
inline bool ge(I a, I b) { return __builtin_expect(((uintptr_t)a.b | (uintptr_t)b.b) <= 1, 1) ? a.v >= b.v : slow_cmp(3, a, b); }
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
inline bool ieq(I a, I b) { return __builtin_expect(((uintptr_t)a.b | (uintptr_t)b.b) <= 1, 1) ? a.v == b.v : slow_cmp(4, a, b); }
inline bool ine(I a, I b) { return !ieq(a, b); }
inline bool itruthy(I a) { return (uintptr_t)a.b > 1 ? slow_truthy(a) : a.v != 0; }
inline double tof(I a) { return __builtin_expect((uintptr_t)a.b <= 1, 1) ? (double)a.v : slow_tof(a); }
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
	double r = __builtin_fmod(a, b);
	return (r != 0 && ((r < 0) != (b < 0))) ? r + b : r;
}
I ffloor(double a, double b, int line, int col);	// float `//`
I int_of(I x, int line, int col); // int(bigint): an int when it fits 64 bits, else OverflowError (the VM's int())
inline i64 int_v(I x, int line, int col) { return __builtin_expect((uintptr_t)x.b <= 1, 1) ? x.v : int_of(x, line, col).v; } // (inline: int_of is a call into the library)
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
void put_i(std::string &d, i64 v); // d += v
inline std::string fmt_i(i64 v) { // (one variable for every way out: it is built in the caller's place; push_back is inline, `std::string(1, c)` a call into the library)
	std::string r;
	if ((uint64_t)v < 10) r.push_back((char)('0' + v));
	else put_i(r, v);
	return r;
}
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
	std::string_view between = " ";
	Line(line_arg<T>... a) : v(std::forward<line_arg<T>>(a)...) {}
	Line &&sep(std::string_view s) && { between = s; return std::move(*this); } // `%sep = s`: a temporary lives to the end of the statement too
	template <bool Err> void write(bool nl) {
		LBT<Err> lb;
		std::apply([&](auto &...a) { bool more = false; ((more ? lb.raw(between.data(), between.size()) : (void)(more = true), put(lb, a)), ...); }, v);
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
// the one byte `s[i]` is (a negative index counts from the end), the VM's errors when it is out of range (A13)
inline char str_ch(const std::string &s, I i, int line, int col) {
	const i64 k = i.v + (i.v < 0 ? (i64)s.size() : 0);
	if (__builtin_expect(i.b != nullptr || (uint64_t)k >= s.size(), 0)) raise_str_index("String index out of range", line, col);
	return s[(size_t)k];
}
struct Fit { bool ok; }; // the loop in front proved `0 <= i < s.size()`: no check
inline char str_ch(Fit f, const std::string &s, I i, int line, int col) { return f.ok ? s[(size_t)i.v] : str_ch(s, i, line, col); }
// a text of one byte: one of 256 that exist once, so that `s[i]` and `for c in s` make no text of their own
extern const std::string *const letters;
inline const std::string &letter(char c) { return letters[(unsigned char)c]; }
template <size_t N> constexpr int only_ch(const char (&s)[N]) { return N == 2 ? (unsigned char)s[0] : -1; }
inline int only_ch(const std::string &s) { return s.size() == 1 ? (unsigned char)s[0] : -1; } // the byte of a text of one byte, -1 for every other text
inline const std::string &str_at1(Fit f, const std::string &s, I i, int line, int col) { return letter(str_ch(f, s, i, line, col)); } // `s[i]`
inline const std::string &str_at1(const std::string &s, I i, int line, int col) { return letter(str_ch(s, i, line, col)); }
// sp16: libstdc++'s append / construct of a literal of a few bytes is a call into the library; up to 8 bytes the bytes are pushed one by one (push_back checks the room inline); a string that is not a literal keeps `+=` (a memcpy is fewer instructions than 5 pushes)
inline void sapp(std::string &d, const char *p, size_t n) { if (n <= 8) { for (size_t i = 0; i < n; i++) d.push_back(p[i]); } else d.append(p, n); }
inline char str_ch(char c) { return c; } // a letter kept as its byte (`for c in s`)
inline const std::string &str_at1(char c) { return letter(c); }
inline void sapp(std::string &d, char c) { d.push_back(c); }
inline void sapp(std::string &d, const std::string &s) { if (s.size() == 1) d.push_back(s[0]); else d += s; } // (a character of a string is a string of one byte)
inline std::string slit(const char *p, size_t n) { std::string r; if (n <= 8) { for (size_t i = 0; i < n; i++) r.push_back(p[i]); } else r.assign(p, n); return r; }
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
// A text that a loop builds from small pieces, in a std::string nobody else can name (the join of a comprehension): the pointer, the length and the room stay in registers
// (a std::string keeps them in memory and writes its end mark at every append). The string is as long as its room until finish() cuts it.
struct WrAt { char *p; size_t n, cap; };
__attribute__((noinline)) inline WrAt wr_grow(std::string &s, size_t n, size_t need) {
	s.resize(n);
	s.resize((n + need) * 2);
	return {s.data(), n, s.size()};
}
__attribute__((noinline)) inline WrAt wr_add1(std::string &s, size_t n, const Tx &x) {
	s.resize(n);
	text_add(s, {x});
	const size_t m = s.size();
	s.resize(m + 64);
	return {s.data(), m, s.size()};
}
struct Wr {
	std::string &s;
	char *p;
	size_t n = 0, cap;
	Wr(std::string &str, size_t room) : s(str) { s.resize(room < 32 ? 32 : room > 65536 ? 65536 : room); p = s.data(); cap = s.size(); } // (room: the most the loop can add, but a filter may drop nearly all of it)
	__attribute__((always_inline)) void put(const char *q, size_t k) {
		if (__builtin_expect(n + k > cap, 0)) { WrAt r = wr_grow(s, n, k); p = r.p; cap = r.cap; }
		if (k == 1) p[n] = q[0]; // (a call of memcpy costs more than the byte: most pieces are one character)
		else std::memcpy(p + n, q, k);
		n += k;
	}
	__attribute__((always_inline)) void put(const std::string &t) { put(t.data(), t.size()); }
	// the pieces of a made text: a string without a width and an int 0 .. 999 (right aligned in a width up to 8, or none) are written here, any other piece by the library
	__attribute__((always_inline)) void add(std::initializer_list<Tx> t) {
		for (const Tx &x : t) {
			if (x.p ? x.w == 0 : (uint64_t)x.v < 1000 && (x.w == 0 || (x.a == '>' && x.z && x.w <= 8))) {
				if (x.p) { put(x.p, x.n); continue; }
				const size_t dg = x.v < 10 ? 1 : x.v < 100 ? 2 : 3, pad = x.w > dg ? x.w - dg : 0;
				if (__builtin_expect(n + pad + dg > cap, 0)) { WrAt r = wr_grow(s, n, pad + dg); p = r.p; cap = r.cap; }
				for (size_t i = 0; i < pad; i++) p[n + i] = x.z;
				n += pad;
				if (dg == 3) p[n++] = (char)('0' + x.v / 100);
				if (dg >= 2) p[n++] = (char)('0' + x.v / 10 % 10);
				p[n++] = (char)('0' + x.v % 10);
				continue;
			}
			WrAt r = wr_add1(s, n, x);
			p = r.p; n = r.n; cap = r.cap;
		}
	}
	std::string &&finish() { s.resize(n); return std::move(s); }
};
inline void wr_ret(Wr &w, const std::string &t) { w.put(t); } // `return text` of a function that writes into a join (`<name>__to`)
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
// `x[a:b]` with plain ints: slice_idx for the step 1
struct Cut { size_t at, n; };
inline Cut cut_at(size_t size, bool ha, int64_t a, bool hb, int64_t b) {
	const int64_t len = (int64_t)size;
	if (!ha) a = 0;
	else if (a < 0) a = a + len < 0 ? 0 : a + len;
	else if (a > len) a = len;
	if (!hb) b = len;
	else if (b < 0) b = b + len < 0 ? 0 : b + len;
	else if (b > len) b = len;
	return {(size_t)a, b > a ? (size_t)(b - a) : 0};
}
inline std::string str_cut(const std::string &s, bool ha, int64_t a, bool hb, int64_t b) { const Cut c = cut_at(s.size(), ha, a, hb, b); return std::string(s.data() + c.at, c.n); }
template <class T> inline std::vector<T> list_cut(const std::vector<T> &v, bool ha, int64_t a, bool hb, int64_t b) {
	const Cut c = cut_at(v.size(), ha, a, hb, b);
	return std::vector<T>(v.begin() + (int64_t)c.at, v.begin() + (int64_t)(c.at + c.n));
}
inline int str_cmp(const std::string &a, const std::string &b) { return a.compare(b); }
bool str_has(const std::string &needle, const std::string &s);
template <size_t N> __attribute__((always_inline)) inline bool str_has(char c, const char (&s)[N]) { // `c is in "+-*/"`: a letter is compared with each of them
	if (N > 33) return std::memchr(s, c, N - 1) != nullptr;
	bool hit = false;
	for (size_t i = 0; i + 1 < N; i++) hit |= s[i] == c;
	return hit;
}
template <size_t N> __attribute__((always_inline)) inline bool str_has(const std::string &needle, const char (&s)[N]) {
	return needle.size() == 1 ? str_has(needle[0], s) : std::string_view(s, N - 1).find(needle) != std::string_view::npos;
}
template <size_t... N> inline bool str_in(const std::string &s, const char (&...lit)[N]) { return ((s.size() == N - 1 && std::memcmp(s.data(), lit, N - 1) == 0) || ...); } // `s is in ["a", "b"]`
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
// `let const s := xs.sorted()` that is only read as s[e] and length(s): the copy stays unsorted and an index selects (src/transpiler/strict_emit_calls.cpp, nthLet)
struct NthVec {
	std::vector<i64> v;
	size_t size() const { return v.size(); }
};
inline i64 at(NthVec &s, i64 i, int line, int col) {
	const size_t k = at_idx(i, s.v.size(), line, col);
	std::nth_element(s.v.begin(), s.v.begin() + (std::ptrdiff_t)k, s.v.end());
	return s.v[k];
}
inline i64 at(NthVec &s, I i, int line, int col) {
	const size_t k = at_ix(i, s.v.size(), line, col);
	std::nth_element(s.v.begin(), s.v.begin() + (std::ptrdiff_t)k, s.v.end());
	return s.v[k];
}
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
// `xs[i] = v` with a v that left 64 bits: the VM looks at the index first (l, c), then at the value. L: a list, a stack_array, a span
template <class L, class N> [[noreturn]] __attribute__((noinline, cold)) void raise_put(L &&v, N i, Big *b, int l, int c, int line, int col) {
	IOwn held(I{0, b});
	(void)at_w(v, i, l, c);
	held.b = nullptr;
	raise_big(b, S_ELEM, "", line, col);
}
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
template <class F> inline char str_ch(const std::string &s, const Later<F> &i, int line, int col) { return str_ch(s, i.f(), line, col); }
template <class F> inline const std::string &str_at1(const std::string &s, const Later<F> &i, int line, int col) { return str_at1(s, i.f(), line, col); }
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
__attribute__((cold)) void range_odd(i64 a, i64 b, i64 s, int line, int col, bool call); // raises for a bound beyond 2**53 or the step 0
// call: from range(...), not from a..b. Inline (A15): with literal bounds the test is folded away; otherwise it is a few compares
inline void range_check(i64 a, i64 b, i64 s, int line, int col, bool call = false) {
	const uint64_t lim = 1ull << 53; // one test for all three: |x| <= 2**53 when x + 2**53 is below 2**54 (or just 2**54: range_odd looks closely)
	if (__builtin_expect(((((uint64_t)a + lim) | ((uint64_t)b + lim) | ((uint64_t)s + lim)) >> 54) != 0 || s == 0, 0)) range_odd(a, b, s, line, col, call);
}
std::vector<i64> range_list(I a, I b, I s, bool inclusive, int line, int col, bool call = false); // call: from range(...) (its own step message)


// A shared cell (a string or a list that is an element of a list, a dict value, a boxed variable): an intrusive 64-bit count in front of the value, taken from the slab
// pool like objects (a string cell is 40 bytes, a std::shared_ptr one was 48 plus the malloc header). Single-threaded like `op`; `==` compares identity.
template <class T> struct CellBox {
	uint64_t rc = 0;
	T v;
	template <class... A> explicit CellBox(A &&...a) : v(std::forward<A>(a)...) {}
	struct call {};
	template <class F> CellBox(call, F &f) : v(f()) {} // the result of f is built in place
#if YS_SLAB
	static void *operator new(size_t n) { return slab::alloc(n); }
	static void operator delete(void *p, size_t n) { slab::release(p, n); }
#endif
};
// A tuple of ints and bools needs no cell, it lives in the list itself: it never changes, and nothing tells two equal ones apart (a float could: two lists that share a NaN are equal)
template <class T> struct InPlace : std::false_type {};
template <class... S> struct InPlace<std::tuple<S...>> : std::bool_constant<(sizeof...(S) > 0 && sizeof...(S) <= 4 && ((std::is_same_v<S, i64> || std::is_same_v<S, bool>) && ...))> {};
template <class T, class = void> class Cp {
	CellBox<T> *b_ = nullptr; // the low bit marks a const view (D190), see op
	template <class U, class> friend class Cp;
	template <class U, class... A> friend Cp<U> mkcell(A &&...);
	static CellBox<T> *un(CellBox<T> *p) { return reinterpret_cast<CellBox<T> *>(reinterpret_cast<uintptr_t>(p) & ~uintptr_t(1)); }
	explicit Cp(CellBox<T> *b) : b_(b) { ++b_->rc; }
	__attribute__((noinline)) static void dead(CellBox<T> *b) { delete b; } // out of line: the count itself is then small enough to be inlined everywhere
	void drop() { CellBox<T> *b = un(b_); if (b && --b->rc == 0) dead(b); }
public:
	typedef T element_type;
	Cp() = default;
	Cp(std::nullptr_t) {}
	Cp(const Cp &o) : b_(o.b_) { if (b_) ++un(b_)->rc; }
	Cp(Cp &&o) noexcept : b_(o.b_) { o.b_ = nullptr; }
	~Cp() { drop(); }
	Cp &operator=(const Cp &o) { CellBox<T> *n = o.b_; if (n) ++un(n)->rc; CellBox<T> *old = b_; b_ = n; if (old && --un(old)->rc == 0) dead(un(old)); return *this; }
	Cp &operator=(Cp &&o) noexcept { if (this != &o) { CellBox<T> *old = b_; b_ = o.b_; o.b_ = nullptr; if (old && --un(old)->rc == 0) dead(un(old)); } return *this; }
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
template <class T> class Cp<T, std::enable_if_t<InPlace<T>::value>> { // the interface of a cell
	mutable T v_{};
public:
	typedef T element_type;
	Cp() = default;
	template <class... A> explicit Cp(std::in_place_t, A &&...a) : v_(std::forward<A>(a)...) {}
	T *get() const { return &v_; }
	T *operator->() const { return &v_; }
	T &operator*() const { return v_; }
	explicit operator bool() const { return true; }
	unsigned long use_count() const { return 1; }
	const void *id() const { return &v_; }
	bool cv() const { return false; }
	const Cp &cview() const { return *this; }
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
template <class T, class U> inline bool operator==(const Cp<T> &a, const Cp<U> &b) { if constexpr (InPlace<T>::value) return *a == *b; else return a.id() == b.id(); }
template <class T, class U> inline bool operator!=(const Cp<T> &a, const Cp<U> &b) { return !(a == b); }
template <class T, class... A> inline Cp<T> mkcell(A &&...a) {
	if constexpr (InPlace<T>::value) return Cp<T>(std::in_place, std::forward<A>(a)...);
	else return Cp<T>(new CellBox<T>(std::forward<A>(a)...));
}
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
	FCell &operator=(V v) { if (c_.use_count() == 1 && !c_.cv()) *c_ = std::move(v); else c_ = mkcell<V>(std::move(v)); return *this; }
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
template <class T> inline ys::Cp<T> mkc(const T &v) { return ys::mkcell<T>(v); }
template <class T> inline ys::Cp<T> mkc(T &&v) { return ys::mkcell<T>(std::forward<T>(v)); }
// A list literal (`[x + 1, y]`, `[[x + 1, y], [x, y + 1]]`) whose int elements can outgrow 64 bits, stored in a typed place: the element types are named only when one did.
[[noreturn]] void lit_big(const I *v, const unsigned *len, size_t rows, const char *pre, const char *into, int line, int col);
template <size_t N> inline bool lit_any(const I (&v)[N]) { bool b = false; for (const I &x : v) b |= x.b != nullptr; return b; }
template <size_t N> inline std::vector<i64> lit_li(I (&&v)[N], const char *pre, const char *into, int line, int col) {
	if (__builtin_expect(lit_any(v), 0)) { const unsigned n = (unsigned)N; lit_big(v, &n, 0, pre, into, line, col); }
	std::vector<i64> r(N);
	for (size_t i = 0; i < N; i++) r[i] = v[i].v;
	return r;
}
template <size_t N, size_t R> inline std::vector<Cp<std::vector<i64>>> lit_rows(I (&&v)[N], const unsigned (&&len)[R], const char *pre, const char *into, int line, int col) {
	if (__builtin_expect(lit_any(v), 0)) lit_big(v, len, R, pre, into, line, col);
	std::vector<Cp<std::vector<i64>>> r;
	r.reserve(R);
	const I *x = v;
	for (unsigned n : len) {
		std::vector<i64> row(n);
		for (i64 &y : row) y = (x++)->v;
		r.push_back(mkc(std::move(row)));
	}
	return r;
}
template <class T, class F> inline ys::Cp<T> mkf(F f) { if constexpr (InPlace<T>::value) return ys::mkcell<T>(f()); else return ys::mkcell<T>(typename CellBox<T>::call{}, f); } // a cell for what f() returns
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
// `put(@xs[0])` of a function that gives its parameter a new text: lists that were copied from xs share the cell, in the VM each has a place of its own. The place gets its own cell first
template <class T> inline ys::Cp<T> &own(ys::Cp<T> &c) {
	if (c.use_count() > 1) {
		ys::Cp<T> n = ys::mkc<T>(*c);
		c = std::move(n);
	}
	return c;
}
template <class T> inline T dr(ys::Cp<T> &&p) { if (p.use_count() == 1) return std::move(*p); return *p; } // a pointer that is a temporary: take the value now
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
	if constexpr (InPlace<T>::value) return p; else {
	if constexpr (std::is_same<T, std::string>::value) return ys::mkcell<T>(*p); // a text cell never changes and holds no other cell: a second copy of it cannot be told from a shared one
	else if (p.raw()->rc == 1) return ys::mkcell<T>(deep(*p, m)); // one owner, the one this copy came through: it cannot be met again, no need to remember it
	auto it = m.m.find(p.raw());
	if (it != m.m.end()) return ys::Cp<T>::from_raw(static_cast<CellBox<T> *>(it->second.np));
	auto np = ys::mkcell<T>();
	m.m[p.raw()] = {np.raw(), [](void *q) { auto *b = static_cast<CellBox<T> *>(q); if (--b->rc == 0) delete b; }};
	++np.raw()->rc;
	*np = deep(*p, m);
	return np;
	}
}
template <class S> inline std::vector<S> deep(const std::vector<S> &v, DMemo &m) { if constexpr (std::is_arithmetic_v<S>) return v; std::vector<S> r; vroom(r, v.size()); for (const S &e : v) r.push_back(deep(e, m)); return r; }
template <class... T> inline std::variant<T...> deep(const std::variant<T...> &u, DMemo &m) { return std::visit([&](const auto &x) { return std::variant<T...>(std::in_place_type<std::decay_t<decltype(x)>>, deep(x, m)); }, u); } // a union with a list member: the list is copied (LT8B)
template <class T> inline T deep(const T &x) { DMemo m; return deep(x, m); }
// the parameter of a constructor that only does `let self.x = $p`: a list nobody needs after the call (a temporary, a local that dies) becomes the field when none of its rows has another owner
template <class T> inline bool sole(const T &) { return true; }
template <class S> inline bool sole(const std::vector<Cp<S>> &v) {
	if constexpr (!InPlace<S>::value) for (const Cp<S> &c : v) if (c.raw()->rc != 1 || !sole(*c)) return false;
	return true;
}
template <class T> struct Take {
	const T *p;
	bool mine;
	Take(const T &x) : p(&x), mine(false) {}
	Take(T &&x) : p(&x), mine(true) {}
	operator T() const { if (mine && sole(*p)) return std::move(const_cast<T &>(*p)); return deep(*p); }
};
template <class T> inline T deep(const Take<T> &t) { return t; }
// `d = deep(s)` for a field of a ys::Spare object, which held as much before: numbers and rows of numbers are written over the old ones
template <class T> inline void refill(T &d, const T &s) { d = deep(s); }
template <class A, std::enable_if_t<std::is_arithmetic_v<A> && !std::is_same_v<A, bool>, int> = 0> inline void refill(std::vector<A> &d, const std::vector<A> &s) {
	const size_t n = s.size();
	if (d.size() != n || n > 64) { d = s; return; }
	const A *from = s.data();
	A *to = d.data();
	size_t i = 0;
	for (; i + 4 <= n; i += 4) memcpy(to + i, from + i, 4 * sizeof(A)); // (a call of memcpy for a row of 4 costs more than the copy)
	for (; i < n; i++) to[i] = from[i];
}
template <class A, std::enable_if_t<std::is_arithmetic_v<A>, int> = 0> inline void refill(std::vector<Cp<std::vector<A>>> &d, const std::vector<Cp<std::vector<A>>> &s) {
	const size_t n = s.size();
	bool fits = d.size() == n;
	for (size_t i = 0; fits && i < n; i++) fits = s[i].raw()->rc == 1 && d[i] && d[i].raw()->rc == 1 && !d[i].cv(); // (a row that is in the list twice is one row in the copy too)
	if (!fits) { d = deep(s); return; }
	for (size_t i = 0; i < n; i++) refill(*d[i], *s[i]);
}
template <class T> inline void refill(T &d, const Take<T> &s) { if (s.mine) d = deep(s); else refill(d, *s.p); }
// how much memory a value holds, in words
template <class T> inline size_t bulk(const T &) { return 1; }
inline size_t bulk(const std::string &s) { return s.capacity() / 8; }
template <class S> inline size_t bulk(const std::vector<S> &v);
template <class S> inline size_t bulk(const Cp<S> &c) { return c ? bulk(*c) + 4 : 0; }
template <class S> inline size_t bulk(const std::vector<S> &v) {
	size_t n = v.capacity();
	if constexpr (!std::is_arithmetic_v<S>) { if (n > 64) return n * 100; for (const S &x : v) n += bulk(x); }
	return n;
}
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

} // namespace ys
#endif
