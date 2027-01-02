#pragma once
#include "msvc_compat.hpp" // the GCC builtins used below
#include "ylang/strict_rt_numunion.hpp"
#include <functional>
#include <map>
namespace ys {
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
// The results of a `cached` function of ints and bools that gives an int, a float or a bool: `return f_memo(f_new, x);`. With one int argument the results of 0 .. 4095 have a
// place of their own. The last other ones are in a table where a hit is one index and one compare, so the function that asks is small enough to be inlined; every result that is
// not in `few` stays in the map. Constant-initialised: no guard at each call.
template <class V, class... A> struct FastMemo {
	struct Slot { std::tuple<A...> k; V v; };
	static constexpr bool one = std::is_same<std::tuple<A...>, std::tuple<i64>>::value;
	static constexpr uint64_t mark = 0x5bd1e995; // added to what `few` holds: 0 is then "not known". (A result that would be stored as 0 goes to the map)
	uint64_t few[one ? 4096 : 1] = {};
	Slot slot[256] = {};
	std::unordered_map<std::tuple<A...>, V, typename CallMemo<V, A...>::H> *all = nullptr;
	static constexpr size_t at(A... a) { uint64_t h = 0; ((h = (h ^ (uint64_t)a) * 0x9e3779b97f4a7c15ull), ...); return h >> 56; }
	template <size_t... I> static constexpr size_t firstOne(std::index_sequence<I...>) { return at(A(I == 0)...); }
	constexpr FastMemo() { // an empty slot holds zeros, and zeros belong to slot 0: give that one a key of another slot (one int: zero is never looked for in a slot)
		if constexpr (!one) {
			static_assert(firstOne(std::index_sequence_for<A...>{}) != 0, "this key must not belong to slot 0");
			std::get<0>(slot[0].k) = 1;
		}
	}
	template <class F> V operator()(F f, A... a) {
		if (one && __builtin_expect(((uint64_t)a, ...) < 4096, 1)) {
			const uint64_t e = few[((uint64_t)a, ...)];
			if (__builtin_expect(e != 0, 1)) { V v; const uint64_t b = e - mark; memcpy(&v, &b, sizeof v); return v; }
		} else {
			const Slot &s = slot[at(a...)];
			if (__builtin_expect(s.k == std::tuple<A...>(a...), 1)) return s.v;
		}
		return look(f, a...);
	}
	template <class F> __attribute__((noinline)) V look(F f, A... a) {
		const std::tuple<A...> k(a...);
		const bool small = one && ((uint64_t)a, ...) < 4096;
		if (all) if (auto it = all->find(k); it != all->end()) {
			if (!small) slot[at(a...)] = Slot{k, it->second};
			return it->second;
		}
		const V v = f(a...);
		if (small) {
			uint64_t b = 0;
			memcpy(&b, &v, sizeof v);
			if ((few[((uint64_t)a, ...)] = b + mark) != 0) return v;
		} else slot[at(a...)] = Slot{k, v};
		if (!all) all = new std::decay_t<decltype(*all)>;
		all->insert_or_assign(k, v);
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
template <class R, class... A> inline bool utruthy_x(const Fn<R(A...)> &) { return true; } // a function member of a union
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
template <class S> inline std::string dfmt(const Fn<S> &x) { return fmt_fn(x); } // a function held by a dict or a list
template <class S> inline std::string dfmt(const Cp<Fn<S>> &p) { return fmt_fn(*p); }
template <class S> inline std::string fmt_g(const std::vector<Cp<Fn<S>>> &v) { std::string r = "["; for (size_t i = 0; i < v.size(); i++) r += (i ? ", " : "") + fmt_fn(*v[i]); return r + "]"; }
template <class R, class... A, size_t... Ix> inline V vfn_call(const Fn<R(A...)> &fn, const std::vector<V> &a, std::index_sequence<Ix...>) {
	if constexpr (std::is_void<R>::value) { fn.f(from<std::decay_t<A>>(a[Ix])...); return V::none(); }
	else return vof(fn.f(from<std::decay_t<A>>(a[Ix])...));
}
template <class R, class... A> inline V vfn(const Fn<R(A...)> &fn) { return V::native([fn](const std::vector<V> &a) -> V { return vfn_call(fn, a, std::index_sequence_for<A...>{}); }, sizeof...(A), fn.name); }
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
	T x = std::move(v.back());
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

} // namespace ys
