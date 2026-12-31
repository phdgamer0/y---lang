// Runtime of the strict native container types (D187, docs/native-types.md): stack_array[T, N] is ys::SA<T, N>, a std::array with the list conversions the emitted code relies on.
// Included at the end of strict_rt.hpp.
#pragma once
#ifndef YLANG_STRICT_NATIVE_RT_HPP
#define YLANG_STRICT_NATIVE_RT_HPP
#include "msvc_compat.hpp" // the GCC builtins used below
#include <algorithm>
#include <array>
#include <bitset>
#include <map>
#include <optional>
#include <tuple>
#include <vector>
#include "ylang/strict_rt_dict.hpp" // dpush and the dict helpers the list helpers below call

namespace ys {

// stack_array[T, N]: inline storage, no heap. It converts to and from std::vector<T> so a library helper written for lists still takes it (a copy; the emitter
// writes the hot operations (index, store, for, length, fill, sort, reverse, swap, ===, copy) directly on the array).
template <class T, size_t N> struct SA : std::array<T, N> {
	using Base = std::array<T, N>;
	constexpr SA() : Base{} {}
	template <class... A, class = std::enable_if_t<(sizeof...(A) == N) && (std::is_convertible_v<A, T> && ...)>> constexpr SA(A... a) : Base{{(T)a...}} {}
	SA(const std::vector<T> &v) : Base{} { std::copy_n(v.begin(), std::min(v.size(), N), this->begin()); } // the checker made the lengths equal
	operator std::vector<T>() const { return std::vector<T>(this->begin(), this->end()); }
};
[[noreturn]] __attribute__((cold)) void raise_sa_len(const char *type, size_t have, size_t want, int line, int col); // ValueError "stack_array[int, 4]: the list has 3 elements, not 4"
template <class T, size_t N, class L> inline SA<T, N> sa_from(const L &v, const char *type, int line, int col) { // `stack_array[T, N](xs)`: a copy of the list, the length checked
	if (__builtin_expect(v.size() != N, 0)) raise_sa_len(type, v.size(), N, line, col);
	SA<T, N> r;
	std::copy_n(v.begin(), N, r.begin());
	return r;
}
template <class T, size_t N> inline SA<T, N> sa_rep(const T &v) { SA<T, N> r; r.fill(v); return r; } // `[v] * N`

template <class T, size_t N> inline T &at(SA<T, N> &v, i64 i, int line, int col) { return v[at_idx(i, N, line, col)]; }
template <class T, size_t N> inline const T &at(const SA<T, N> &v, i64 i, int line, int col) { return v[at_idx(i, N, line, col)]; }
template <class T, size_t N> inline T &at(SA<T, N> &v, I i, int line, int col) { return v[at_idx_big(i, N, line, col)]; }
template <class T, size_t N> inline const T &at(const SA<T, N> &v, I i, int line, int col) { return v[at_idx_big(i, N, line, col)]; }
template <class T, size_t N> inline T at(SA<T, N> &&v, i64 i, int line, int col) { return v[at_idx(i, N, line, col)]; }
template <class T, size_t N> inline T at(SA<T, N> &&v, I i, int line, int col) { return v[at_idx_big(i, N, line, col)]; }
template <class T, size_t N> inline T &atu(SA<T, N> &v, i64 i) { return v[(size_t)i]; }
template <class T, size_t N> inline const T &atu(const SA<T, N> &v, i64 i) { return v[(size_t)i]; }
template <class T, size_t N> inline T &at_w(SA<T, N> &v, i64 i, int line, int col) {
	if (__builtin_expect((uint64_t)i >= (uint64_t)N, 0)) {
		if (i < 0) i += (i64)N;
		if ((uint64_t)i >= (uint64_t)N) raise_index_w(line, col);
	}
	return v[(size_t)i];
}
template <class T, size_t N> inline T &at_w(SA<T, N> &v, I i, int line, int col) { if (i.b) { big_free(i.b); raise_index_w(line, col); } return at_w(v, i.v, line, col); }
// span[T]: a view of a list or a stack_array, only ever a parameter; the checker keeps the viewed list from being resized while the call runs
template <class T> struct Span {
	T *p = nullptr;
	size_t n = 0;
	Span(std::vector<T> &v) : p(v.data()), n(v.size()) {}
	Span(const std::vector<T> &v) : p(const_cast<T *>(v.data())), n(v.size()) {} // an @const span: the checker allows no write
	template <size_t N> Span(SA<T, N> &a) : p(a.data()), n(N) {}
	template <size_t N> Span(const SA<T, N> &a) : p(const_cast<T *>(a.data())), n(N) {}
	size_t size() const { return n; }
	T *begin() const { return p; }
	T *end() const { return p + n; }
	T *data() const { return p; }
	T &operator[](size_t i) const { return p[i]; }
	operator std::vector<T>() const { return std::vector<T>(p, p + n); }
};
template <class T> inline T &at(const Span<T> &v, i64 i, int line, int col) { return v.p[at_idx(i, v.n, line, col)]; }
template <class T> inline T &at(const Span<T> &v, I i, int line, int col) { return v.p[at_idx_big(i, v.n, line, col)]; }
template <class T> inline T &atu(const Span<T> &v, i64 i) { return v.p[(size_t)i]; }
template <class T> inline T &at_w(const Span<T> &v, i64 i, int line, int col) {
	if (__builtin_expect((uint64_t)i >= (uint64_t)v.n, 0)) {
		if (i < 0) i += (i64)v.n;
		if ((uint64_t)i >= (uint64_t)v.n) raise_index_w(line, col);
	}
	return v.p[(size_t)i];
}
template <class T> inline T &at_w(const Span<T> &v, I i, int line, int col) { if (i.b) { big_free(i.b); raise_index_w(line, col); } return at_w(v, i.v, line, col); }

// bitset[N]: a std::bitset<N> with the list-like operations the emitted code uses (D187). The VM runs it as Collections.NativeBitSet: bit 0 is the rightmost digit when printed,
// negative indexes count from the end, the errors and their texts are the library class's.
template <size_t N> struct BS {
	std::bitset<N> b;
	BS() = default;
	explicit BS(uint64_t v) : b(v) {}
	size_t size() const { return N; }
	bool operator[](size_t i) const { return b[i]; }
	bool operator==(const BS &o) const { return b == o.b; }
	bool operator!=(const BS &o) const { return b != o.b; }
	struct Ref {
		std::bitset<N> *p;
		size_t i;
		Ref &operator=(bool v) { p->set(i, v); return *this; }
		Ref &operator=(B8 v) { p->set(i, v != 0); return *this; }
		operator bool() const { return (*p)[i]; }
	};
	struct It {
		const std::bitset<N> *p;
		size_t i;
		bool operator*() const { return (*p)[i]; }
		It &operator++() { i++; return *this; }
		bool operator!=(const It &o) const { return i != o.i; }
	};
	It begin() const { return It{&b, 0}; }
	It end() const { return It{&b, N}; }
};
[[noreturn]] __attribute__((cold)) void raise_bitset_index(int line, int col); // IndexError "BitSet index out of range"
template <size_t N> inline size_t bs_idx(i64 i, int line, int col) {
	if (__builtin_expect((uint64_t)i >= (uint64_t)N, 0)) {
		if (i < 0) i += (i64)N;
		if ((uint64_t)i >= (uint64_t)N) raise_bitset_index(line, col);
	}
	return (size_t)i;
}
template <size_t N> inline size_t bs_idx(I i, int line, int col) { if (i.b) { big_free(i.b); raise_bitset_index(line, col); } return bs_idx<N>(i.v, line, col); }
template <size_t N, class Ix> inline bool at(const BS<N> &v, Ix i, int line, int col) { return v.b[bs_idx<N>(i, line, col)]; }
template <size_t N, class Ix> inline bool at(BS<N> &&v, Ix i, int line, int col) { return v.b[bs_idx<N>(i, line, col)]; }
template <size_t N> inline bool atu(const BS<N> &v, i64 i) { return v.b[(size_t)i]; }
template <size_t N, class Ix> inline typename BS<N>::Ref at_w(BS<N> &v, Ix i, int line, int col) { return typename BS<N>::Ref{&v.b, bs_idx<N>(i, line, col)}; }
template <size_t N> inline BS<N> bs_and(const BS<N> &a, const BS<N> &c) { BS<N> r; r.b = a.b & c.b; return r; }
template <size_t N> inline BS<N> bs_or(const BS<N> &a, const BS<N> &c) { BS<N> r; r.b = a.b | c.b; return r; }
template <size_t N> inline BS<N> bs_xor(const BS<N> &a, const BS<N> &c) { BS<N> r; r.b = a.b ^ c.b; return r; }
template <size_t N> inline BS<N> bs_not(const BS<N> &a) { BS<N> r; r.b = ~a.b; return r; }
[[noreturn]] __attribute__((cold)) void raise_bitset_shift(int line, int col); // ValueError "BitSet: negative shift"
template <size_t N> inline BS<N> bs_shl(const BS<N> &a, i64 k, int line, int col) { if (k < 0) raise_bitset_shift(line, col); BS<N> r; if ((uint64_t)k < N) r.b = a.b << (size_t)k; return r; }
template <size_t N> inline BS<N> bs_shr(const BS<N> &a, i64 k, int line, int col) { if (k < 0) raise_bitset_shift(line, col); BS<N> r; if ((uint64_t)k < N) r.b = a.b >> (size_t)k; return r; }
template <size_t N, class Ix> inline void bs_set(BS<N> &a, Ix i, bool v, int line, int col) { a.b.set(bs_idx<N>(i, line, col), v); }
template <size_t N, class Ix> inline void bs_flip(BS<N> &a, Ix i, int line, int col) { a.b.flip(bs_idx<N>(i, line, col)); }
[[noreturn]] __attribute__((cold)) void raise_bitset_fit(uint64_t v, size_t n, int line, int col); // OverflowError "BitSet: v does not fit n bits"
template <size_t N> inline BS<N> bs_from(uint64_t v, int line, int col) { if (N < 64 && (v >> N) != 0) raise_bitset_fit(v, N, line, col); return BS<N>(v); }
template <size_t N> inline std::string fmt_bs(const BS<N> &v) { return "0b" + v.b.to_string(); }
template <size_t N> inline std::string fmt_lb(const BS<N> &v) { return fmt_bs(v); } // the printing hook: println, string(), f-strings of a bitset
// ordered_map[K, V]: a std::map (sorted by key). The VM runs it as Collections.NativeOrderedMap: the same keys order (`<`), the same messages, a nan key is a ValueError.
[[noreturn]] __attribute__((cold)) void raise_om_key(const std::string &repr, int line, int col);	// KeyError "OrderedMap: key not found: k"
[[noreturn]] __attribute__((cold)) void raise_om_empty(int line, int col);							// KeyError "OrderedMap: the map is empty"
[[noreturn]] __attribute__((cold)) void raise_om_nan(int line, int col);							// ValueError "OrderedMap: a nan key has no place in the order"
template <class K, class V> struct OM : std::map<K, V> {
	using std::map<K, V>::map;
	V &operator[](const K &k) { if constexpr (std::is_floating_point_v<K>) if (k != k) raise_om_nan(0, 0); return std::map<K, V>::operator[](k); } // `m[k] = v` of the emitted code: the nan rule of the VM's class
	V &operator[](K &&k) { if constexpr (std::is_floating_point_v<K>) if (k != k) raise_om_nan(0, 0); return std::map<K, V>::operator[](std::move(k)); }
};
template <class T> inline std::string om_repr(const T &x) { return as_s(call_func("repr", {V::of(x)}, 0, 0)); } // the VM's own repr, as the library class prints its keys and values
template <class K> inline const K &om_chk(const K &k, int line, int col) {
	if constexpr (std::is_floating_point_v<K>) if (__builtin_expect(k != k, 0)) raise_om_nan(line, col);
	return k;
}
template <class K, class V> inline const V &dat(const OM<K, V> &d, const K &k, int line, int col) {
	auto it = d.find(om_chk(k, line, col));
	if (__builtin_expect(it == d.end(), 0)) raise_om_key(om_repr(k), line, col);
	return it->second;
}
template <class K, class V> inline V &dat(OM<K, V> &d, const K &k, int line, int col) {
	auto it = d.find(om_chk(k, line, col));
	if (__builtin_expect(it == d.end(), 0)) raise_om_key(om_repr(k), line, col);
	return it->second;
}
template <class K, class V> inline V dat(OM<K, V> &&d, const K &k, int line, int col) { return dat(d, k, line, col); }
template <class K, class V> inline void ddel(OM<K, V> &d, const K &k, int line, int col) { // `delete m[k]`: KeyError like remove
	auto it = d.find(om_chk(k, line, col));
	if (it == d.end()) raise_om_key(om_repr(k), line, col);
	d.erase(it);
}
template <class K, class V> inline void om_put(OM<K, V> &d, const K &k, const V &v, int line, int col) { d[om_chk(k, line, col)] = v; }
template <class K, class V> inline bool om_has(const OM<K, V> &d, const K &k, int line, int col) { return d.find(om_chk(k, line, col)) != d.end(); }
template <class K, class V> inline V om_get(const OM<K, V> &d, const K &k, const V &dflt, int line, int col) { auto it = d.find(om_chk(k, line, col)); return it == d.end() ? dflt : it->second; }
template <class K, class V> inline V om_remove(OM<K, V> &d, const K &k, int line, int col) {
	auto it = d.find(om_chk(k, line, col));
	if (it == d.end()) raise_om_key(om_repr(k), line, col);
	V r = it->second;
	d.erase(it);
	return r;
}
template <class K, class V> inline const K &om_first(const OM<K, V> &d, int line, int col) { if (d.empty()) raise_om_empty(line, col); return d.begin()->first; }
template <class K, class V> inline const K &om_last(const OM<K, V> &d, int line, int col) { if (d.empty()) raise_om_empty(line, col); return d.rbegin()->first; }
template <class K, class V> inline std::tuple<K, V> om_pop_first(OM<K, V> &d, int line, int col) { if (d.empty()) raise_om_empty(line, col); std::tuple<K, V> r(d.begin()->first, d.begin()->second); d.erase(d.begin()); return r; }
template <class K, class V> inline std::tuple<K, V> om_pop_last(OM<K, V> &d, int line, int col) { if (d.empty()) raise_om_empty(line, col); auto it = std::prev(d.end()); std::tuple<K, V> r(it->first, it->second); d.erase(it); return r; }
template <class K, class V> inline std::optional<K> om_lower(const OM<K, V> &d, const K &k, int line, int col) { auto it = d.lower_bound(om_chk(k, line, col)); if (it == d.end()) return std::nullopt; return it->first; }
template <class K, class V> inline std::optional<K> om_upper(const OM<K, V> &d, const K &k, int line, int col) { auto it = d.upper_bound(om_chk(k, line, col)); if (it == d.end()) return std::nullopt; return it->first; }
template <class L, class K, class V> inline L om_keys(const OM<K, V> &d) { L r; r.reserve(d.size()); for (auto &kv : d) dpush(r, kv.first); return r; }
template <class L, class K, class V> inline L om_values(const OM<K, V> &d) { L r; r.reserve(d.size()); for (auto &kv : d) dpush(r, kv.second); return r; }
template <class L, class K, class V> inline L om_items(const OM<K, V> &d) { L r; r.reserve(d.size()); for (auto &kv : d) r.push_back(ys::mkcell<typename L::value_type::element_type>(kv.first, kv.second)); return r; }
template <class L, class K, class V> inline L om_range(const OM<K, V> &d, const K &lo, const K &hi, int line, int col) { // lo <= key < hi, in key order
	L r;
	for (auto it = d.lower_bound(om_chk(lo, line, col)); it != d.end() && it->first < hi; ++it) r.push_back(ys::mkcell<typename L::value_type::element_type>(it->first, it->second));
	return r;
}
template <class K, class V> inline std::vector<std::pair<K, V>> dsnap(const OM<K, V> &d) { return std::vector<std::pair<K, V>>(d.begin(), d.end()); } // `for k in m` runs over a snapshot, as the library class's __traverse__ copies its keys
template <class K, class V> inline bool dhas_key(const K &k, const OM<K, V> &d) { return d.find(om_chk(k, 0, 0)) != d.end(); }
template <class K, class V> inline std::string fmt_om(const OM<K, V> &d) {
	std::string r = "OrderedMap({";
	bool first = true;
	for (auto &kv : d) { if (!first) r += ", "; first = false; r += om_repr(kv.first) + ": " + om_repr(kv.second); }
	return r + "})";
}
template <class K, class V> inline std::string fmt_d(const OM<K, V> &d) { return fmt_om(d); } // println, string(), f-strings

namespace fx {
template <class T> inline std::string fmt_list(const Span<T> &v) {
	using B = base_t<T>;
	std::string r = "[";
	for (size_t i = 0; i < v.n; i++) { if (i) r += ", "; r += fmt<B>((B)v[i]); }
	return r + "]";
}
template <class T, size_t N> inline std::string fmt_list(const SA<T, N> &v) {
	using B = base_t<T>;
	std::string r = "[";
	for (size_t i = 0; i < N; i++) { if (i) r += ", "; r += fmt<B>((B)v[i]); }
	return r + "]";
}
} // namespace fx
template <class X> struct is_sa_t : std::false_type {};
template <class T, size_t N> struct is_sa_t<SA<T, N>> : std::true_type {};
template <class T, size_t N> inline std::string fmt_mat(const SA<T, N> &m) { // a stack_array of numbers or of stack_arrays (a matrix) prints as nested lists (D191)
	if constexpr (is_sa_t<T>::value) {
		std::string r = "[";
		for (size_t i = 0; i < N; i++) r += (i ? ", " : "") + fmt_mat(m[i]);
		return r + "]";
	} else if constexpr (std::is_same_v<T, double>) return fmt_lf(std::vector<double>(m.begin(), m.end()));
	else if constexpr (std::is_same_v<T, int64_t>) return fmt_li(std::vector<int64_t>(m.begin(), m.end()));
	else if constexpr (std::is_same_v<T, B8>) return fmt_lb(std::vector<B8>(m.begin(), m.end()));
	else return fx::fmt_list(m);
}
// one of them held by an optional, a union or a dict (a shared cell), and as the argument of a `cached` function
template <class T, size_t N> struct CellFmt<SA<T, N>> { static std::string f(const SA<T, N> &x) { return fmt_mat(x); } };
template <size_t N> struct CellFmt<BS<N>> { static std::string f(const BS<N> &x) { return fmt_bs(x); } };
template <class T, size_t N> inline std::string dfmt(const Cp<SA<T, N>> &p) { return fmt_mat(*p); }
template <size_t N> inline std::string dfmt(const Cp<BS<N>> &p) { return fmt_bs(*p); }
template <class T, size_t N> inline size_t khash(const SA<T, N> &v) {
	size_t h = N;
	for (auto &e : v) {
		size_t x;
		if constexpr (is_sa_t<T>::value) x = khash(e);
		else x = std::hash<fx::base_t<T>>{}((fx::base_t<T>)e);
		h ^= x + 0x9e3779b9 + (h << 6) + (h >> 2);
	}
	return h;
}
template <size_t N> inline size_t khash(const BS<N> &v) { return std::hash<std::bitset<N>>{}(v.b); }
template <class K, class V> inline OM<K, V> dcopy(const OM<K, V> &d) { return d; }
template <class T, size_t N> inline void sa_swap(SA<T, N> &v, i64 i, i64 j, int line, int col) { std::swap(v[at_idx(i, N, line, col)], v[at_idx(j, N, line, col)]); }

inline i64 bit_length_i(i64 v) { unsigned long long u = v < 0 ? 0ULL - (unsigned long long)v : (unsigned long long)v; return u ? 64 - __builtin_clzll(u) : 0; } // int.bit_length()

} // namespace ys
#endif
