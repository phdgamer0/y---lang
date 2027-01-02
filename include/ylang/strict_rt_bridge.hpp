#pragma once
#include "msvc_compat.hpp" // the GCC builtins used below
#include "ylang/strict_rt_core.hpp"
#include "ylang/lib_typed.hpp"
#include "ylang/fixed_kinds.hpp"
#include <functional>
namespace ys {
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
class V;
namespace fx { V vfx(uint8_t kind, int64_t bits); V vfxf(uint8_t kind, double d); }
// the FW_* kind of a fixed-width type inside a std::tuple, -1 for any other: a bool is a C++ `bool` there (the `unsigned char` that is an element of a list[bool] is a uint8 in a tuple). An int64 or
// a float64 has the C++ type of a plain int or float: the emitter, which knows the y-- type, boxes those (Emitter::vOf)
template <class T> constexpr int fw_of = std::is_same_v<T, int8_t> ? FW_I8 : std::is_same_v<T, int16_t> ? FW_I16 : std::is_same_v<T, int32_t> ? FW_I32 : std::is_same_v<T, uint8_t> ? FW_U8 : std::is_same_v<T, uint16_t> ? FW_U16 : std::is_same_v<T, uint32_t> ? FW_U32 : std::is_same_v<T, uint64_t> ? FW_U64 : std::is_same_v<T, float> ? FW_F32 : -1;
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
	static V native(std::function<V(const std::vector<V> &)> f, size_t takes, const char *name); // a callable the VM's methods (map, sort_by...) and libraries can call; another number of arguments than it takes raises, as in the VM
	static bool is_float(const V &v);
	static bool is_none(const V &v);
	static int tag(const V &v); // 0 None, 1 int, 2 BigInt, 3 float, 4 bool, 5 string, -1 anything else
	static int form(const V &v); // like tag(), and 6 bytes, 7 list, 8 dict
	static V tup(const std::vector<V> &e); // a tuple value
	template <class T> static V el(const T &x) { // an element of a tuple
		if constexpr (std::is_same_v<T, float>) return fx::vfxf(FW_F32, (double)x);
		else if constexpr (fw_of<T> >= 0) return fx::vfx((uint8_t)fw_of<T>, (int64_t)x);
		else return of(x);
	}
	template <class... Ts> static V of(const std::tuple<Ts...> &t) { std::vector<V> e; std::apply([&](const auto &...x) { (e.push_back(el(x)), ...); }, t); return tup(e); } // a native tuple as the VM's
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
std::string as_s(V &&v); // what a call has just returned: its text is moved out when nobody else holds it
std::vector<i64> as_li(const V &v);
std::vector<double> as_lf(const V &v);
std::vector<B8> as_lb(const V &v);
// the VM's methods and functions, by name
V call_method(V &recv, const char *name, std::initializer_list<V> args, int line, int col);
V call_func(const char *name, std::initializer_list<V> args, int line, int col);
// ord(): the number of a text of one character; a byte below 0xC0 is its own number, everything else (and the errors) is the library's
__attribute__((cold, noinline)) inline i64 ord_slow(const std::string &s, int line, int col) { return as_I(call_func("ord", {V::s(s)}, line, col)).v; }
inline i64 ord_ch(char c, int line, int col) { return (unsigned char)c < 0xC0 ? (i64)(unsigned char)c : ord_slow(std::string(1, c), line, col); }
inline i64 ord(const std::string &s, int line, int col) { return s.size() == 1 ? ord_ch(s[0], line, col) : ord_slow(s, line, col); }
std::string input_line(const std::string &prompt, int line, int col); // `input()` / `input(prompt)`: the built-in without the call_func detour while no task runs
// N9 (report D206): int(str), float(str), f-string format specs, round: the VM's own rules on plain values, no bridge lock (src/strict_rt.cpp)
I bi_int_str(const std::string &s, int line, int col);
I bigint_str(const std::string &s, int line, int col); // bigint(str): up to 18 digits are the int itself, anything else is the VM's bigint()
I bi_int_grp(const ylt::RxM &m, long long k, int il, int ic, int line, int col); // int(m[k]) of an in-place match: up to 18 digits are read from the subject, anything else goes through bi_int_str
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
void set_const(V &v); // a library object bound by `let const` or a const parameter: this handle and every copy of it refuse a store into a field, as in the VM
inline V const_of(V v) { set_const(v); return v; }
bool obj_truthy(const V &v); // the truth of a library object or of a union with one (`Event | bool | None`), as `if` sees it
V reflect_ref(const V &v); // a const reference to a private copy of v: what the VM's __variable_pairs__ holds for a field
V named_arg(const char *name, const V &value); // `%name = value`, as the VM hands it to a library function
V make_ref(V &target); // a reference value to `target`, for a library's @x out-parameter; read the result back from `target`
V call_mod(const char *mod, const char *fn, std::initializer_list<V> args, int line, int col);
template <class T> inline std::vector<i64> ivec(std::vector<T> &&v) { // list[int] from a library result (std::vector<long long>)
	if constexpr (std::is_same_v<T, i64>) return std::move(v);
	else return std::vector<i64>(v.begin(), v.end());
}
inline std::vector<ys::Cp<std::string>> strvec(const std::vector<std::string> &v) { // list[str] from a library result
	std::vector<ys::Cp<std::string>> r;
	r.reserve(v.size());
	for (const auto &s : v) r.push_back(ys::mkcell<std::string>(s));
	return r;
}
inline std::vector<ys::Cp<std::string>> strvec(std::vector<std::string> &&v) {
	std::vector<ys::Cp<std::string>> r;
	r.reserve(v.size());
	for (auto &s : v) r.push_back(ys::mkcell<std::string>(std::move(s)));
	return r;
}
inline std::vector<ys::Cp<std::vector<ys::Cp<std::string>>>> striter(std::vector<std::vector<std::string>> &&v) { // list[list[str]] from Regex.find_iter
	std::vector<ys::Cp<std::vector<ys::Cp<std::string>>>> r;
	r.reserve(v.size());
	for (auto &g : v) r.push_back(ys::mkcell<std::vector<ys::Cp<std::string>>>(strvec(std::move(g))));
	return r;
}
int v_fwk(const V &v); // the fixed-width kind (FW_*) of a value, -1 when it is not one
inline V tup_el(const ys::Cp<std::string> &x) { return V::s(*x); }
template <class T> inline V tup_el(const T &x) { return V::of(x); }
template <class T> inline V tup_from(const std::vector<T> &v) { std::vector<V> e; e.reserve(v.size()); for (const auto &x : v) e.push_back(tup_el(x)); return V::tup(e); } // a list as the VM's tuple
int json_kind(const V &v); // 0 None, 1 bool, 2 int, 3 bigint, 4 float, 5 str, 6 list, 7 dict (-1: not a JSON value)
bool in_range(const V &item, const V &range); // `x is in r` for a range value
struct RngInfo { double s, e, st; bool incl, isF; };
RngInfo range_info(const V &range); // the fields of the VM's RangeObject (a loop over a range value, LT2)
V get_mod(const char *mod, const char *name);
V range_v(std::initializer_list<V> startEndStep, bool startInclusive, bool endInclusive, int line, int col); // `a..b` as a value: the VM's OP_BUILD_RANGE
} // namespace ys
