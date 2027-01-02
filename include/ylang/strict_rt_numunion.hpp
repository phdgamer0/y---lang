#pragma once
#include "msvc_compat.hpp" // the GCC builtins used below
#include "ylang/strict_rt_vmvals.hpp"
#include <optional>
#include <tuple>
#include "ylang/ordtable.hpp"
namespace ys {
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
template <class T> inline V vof(const T &x) { if constexpr (fw_of<T> >= 0) return V::el(x); else return V::of(x); } // (a fixed-width number is the VM's fixed-width value)
inline V vof(const Bytes &b) { return b.v; }
inline V vof(const V &v) { return v; } // a library object held in a union (the VM's own value)
template <class T> inline V vel(const T &x) { if constexpr (fw_of<T> >= 0) return V::el(x); else return vof(x); } // an element of a tuple
template <class... T> inline V vof(const std::tuple<T...> &t) { std::vector<V> e; std::apply([&](const auto &...x) { (e.push_back(vel(x)), ...); }, t); return V::tup(e); }
inline V sum_list(V v) { return V::tag(v) == 1 ? V::newlist() : v; } // sum() of a list of lists: the VM knows that an empty one is a list from its declared type, which a boxed list has not
template <class L, class F> inline V vlist(const L &x, F f) { V r = V::newlist(); for (auto &e : x) V::push(r, f(*e)); return r; } // a list of cells, every element boxed by f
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
template <class T> inline bool utruthy_x(const ys::Cp<T> &x) { return !x->empty(); }
inline bool utruthy_x(const Bytes &x) { return bytes_truthy(x.v); }
inline bool utruthy_x(const V &x) { return !V::is_none(x); }
template <class T> inline std::enable_if_t<(fw_of<T> >= 0), bool> utruthy_x(const T &x) { return x != 0; } // a fixed-width member
 // LT8B: a list, dict or set member of a union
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
inline std::string fmt_ux(const Bytes &x) { return V::str(x.v); }
inline std::string fmt_ux(const V &x) { return V::str(x); }
template <class T> inline std::enable_if_t<(fw_of<T> >= 0), std::string> fmt_ux(const T &x) { return fx::fmt<T>(x); } // a fixed-width member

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
template <class T, class = void> struct has_eq : std::false_type {};
template <class T> struct has_eq<T, std::void_t<decltype(std::declval<const T &>() == std::declval<const T &>())>> : std::true_type {};
template <class T> inline bool ueq_val(const T &a, const T &b) { if constexpr (has_eq<T>::value) return a == b; else return feq(a, b); } // (bytes, functions, handles: the runtime's own `===`)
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
template <class T> struct is_cell : std::false_type {}; // a list or dict member of a union
template <class T> struct is_cell<ys::Cp<T>> : std::true_type { using type = T; };
template <class T> struct is_vec : std::false_type {};
template <class T> struct is_vec<std::vector<T>> : std::true_type {};
template <class T> inline bool elem_fits(const V &v) { // can this element be read as a T (which of two list members the VM's list is)
	const int f = V::form(v);
	if constexpr (std::is_same_v<T, i64>) return f == 1;
	else if constexpr (std::is_same_v<T, double>) return f == 1 || f == 3;
	else if constexpr (std::is_same_v<T, B8> || std::is_same_v<T, bool>) return f == 4;
	else if constexpr (std::is_same_v<T, std::string>) return f == 5;
	else if constexpr (std::is_same_v<T, ys::Cp<std::string>>) return f == 5; // a list of texts that somebody else may hold
	else if constexpr (is_cell<T>::value) return f == (is_vec<typename is_cell<T>::type>::value ? 7 : 8);
	else return true;
}
template <class A, class U> inline bool read_cell(const V &v, int f, U &dst) { // the list or dict member A, when v is one
	if constexpr (is_cell<A>::value) {
		using S = typename is_cell<A>::type;
		if constexpr (is_vec<S>::value) {
			if (f != 7) return false;
			for (size_t i = 0, n = V::len(v); i < n; i++) if (!elem_fits<typename S::value_type>(V::at(v, i))) return false;
		} else if (f != 8) return false;
		auto c = ys::mkcell<S>();
		read_back(v, *c);
		dst = std::move(c);
		return true;
	} else return false;
}
template <class... T> inline void read_back(const V &v, std::variant<T...> &dst);
template <class... T> inline void read_other(const V &v, std::variant<T...> &dst) { // bytes, a list, a dict or an object of a library class
	const int f = V::form(v);
	if constexpr ((std::is_same_v<T, Bytes> || ...)) if (f == 6) { dst = Bytes(v); return; }
	if constexpr ((is_cell<T>::value || ...)) if ((read_cell<T>(v, f, dst) || ...)) return;
	if constexpr ((std::is_same_v<T, V> || ...)) { dst = v; return; }
	else raise("TypeError", "internal: a value of another kind in a union", 0, 0);
}
template <class... T> inline void read_back(const V &v, std::variant<T...> &dst) {
	switch (V::tag(v)) {
	case 0: if constexpr ((std::is_same_v<T, std::monostate> || ...)) dst = std::monostate{}; break;
	case 1: if constexpr ((std::is_same_v<T, i64> || ...)) dst = as_int(v, S_ELEM, "", 0, 0); else if constexpr ((std::is_same_v<T, Num> || ...)) dst = Num(as_I(v)); else if constexpr ((std::is_same_v<T, double> || ...)) dst = as_f(v); break; // (a small int in a union with a bigint member and no int member is that bigint)
	case 2: if constexpr ((std::is_same_v<T, Num> || ...)) dst = Num(as_I(v)); break;
	case 3: if constexpr ((std::is_same_v<T, double> || ...)) dst = as_f(v); break;
	case 4: if constexpr ((std::is_same_v<T, bool> || ...)) dst = as_b(v); break;
	case 5: if constexpr ((std::is_same_v<T, std::string> || ...)) dst = as_s(v); break;
	default: read_other(v, dst);
	}
}
// a value of another union (or a scalar, None, an optional) as a union of this type: every alternative of the source exists in the target
template <class Dst, class X> inline Dst to_un(const X &x) { return Dst(std::in_place_type<X>, x); }
template <class Dst, class T> inline Dst to_un(const std::optional<T> &o) { if (o) return Dst(std::in_place_type<T>, *o); return Dst(std::in_place_type<std::monostate>); }
template <class Dst, class... T> inline Dst to_un(const std::variant<T...> &u) { return std::visit([](const auto &x) { return Dst(std::in_place_type<std::decay_t<decltype(x)>>, x); }, u); }
template <class Dst, class... T> inline Dst un_narrow(const std::variant<T...> &u) { return std::visit([](const auto &x) -> Dst { using X = std::decay_t<decltype(x)>; using N = std::conditional_t<std::is_same_v<X, Num>, std::monostate, X>; /* (a name that depends on X: clang checks the others in branches it drops) */ if constexpr (std::is_constructible_v<Dst, std::in_place_type_t<X>, const X &>) return Dst(std::in_place_type<X>, x); else if constexpr (std::is_same_v<X, Num> && std::is_constructible_v<Dst, std::in_place_type_t<std::monostate>>) return Dst(std::in_place_type<N>); /* a small value of a `bigint` member (`is bigint` is false for it) that the checker narrowed away: it matches no other member */ else raise("TypeError", "internal: a narrowed union holds another kind", 0, 0); }, u); }
template <class P, class... T> inline P un_opt_obj(const std::variant<T...> &u) { if (auto *p = std::get_if<P>(&u)) return *p; return P(); } // a union of objects narrowed to one class and None: the handle, or null
// a number stored into a union that has a float member: a BigInt turned into a float already (num_store), a small int stays an int (or becomes the float member when there is no int member)
template <class Dst> inline Dst to_un_num(const Num &n) {
	if (n.isF) return Dst(std::in_place_type<double>, n.f);
	if constexpr (std::is_constructible_v<Dst, std::in_place_type_t<int64_t>, int64_t>) return Dst(std::in_place_type<int64_t>, n.i.v);
	else return Dst(std::in_place_type<double>, (double)n.i.v);
}
// an int expression that may hold a BigInt stored into a union with a bigint member: a boxed value is the bigint member; a small one the int member, else the bigint member
template <class Dst> inline Dst to_un_int(I x) {
	if (!x.b) {
		if constexpr (std::is_constructible_v<Dst, std::in_place_type_t<int64_t>, int64_t>) return Dst(std::in_place_type<int64_t>, x.v);
		else if constexpr (std::is_constructible_v<Dst, std::in_place_type_t<double>, double>) return Dst(std::in_place_type<double>, (double)x.v); // `bigint | float`: a small value is the float (the VM's store)
	}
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
} // namespace ys
