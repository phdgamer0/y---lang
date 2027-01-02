#pragma once
#include "msvc_compat.hpp" // the GCC builtins used below
#include "ylang/strict_rt_func.hpp"
#include "ylang/strict_rt_obj.hpp"
namespace ys {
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
	std::size_t operator()(const std::tuple<T...> &t) const {
		if constexpr ((std::is_same_v<T, i64> && ...)) { std::size_t h = 0; std::apply([&](const T &...e) { ((h = h * 0x9E3779B97F4A7C15ull + (std::size_t)e), ...); }, t); return h; } // ints only: one multiply and one add per element (the table mixes the result again)
		std::size_t h = sizeof...(T) + 0x9e3779b9; std::apply([&](const T &...e) { ((h = h * 1000003u ^ DH<T>{}(e)), ...); }, t); return h; }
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
template <class H, class T, class D> inline Cp<T, D> ctag_as(const op<H> &, const Cp<T, D> &c) { return c; } // a cell a method handed out: a write to it is tested by `wchk` where it is made
inline std::string dfmt(i64 v) { return std::to_string(v); }
inline std::string dfmt(double v) { return fmt_f(v); }
inline std::string dfmt(bool v) { return v ? "true" : "false"; }
inline std::string dfmt(const std::string &v) { return "\"" + v + "\""; }
inline std::string dfmt(const Num &v) { return fmt_num(v); } // a bigint value

template <class T> inline std::string dfmt(const std::vector<T> &v) { return V::str(vof(v)); } // a list inside a set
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
template <class K, class V> __attribute__((always_inline)) inline bool vhas(const K &k, V &v) { return v.has(k); } // `k is in s` through a look-up view of s (Set::view)
template <class K> inline bool shas(const K &k, const Set<K> &s) { return s.find(k) != s.end(); }
inline std::string dfmt(std::monostate) { return "None"; }
inline std::string dfmt(const Bytes &b) { return V::str(b.v); } // a bytes member of a union inside a collection
template <class... T> inline std::string dfmt(const std::variant<T...> &u) { return std::visit([](const auto &x) { return dfmt(x); }, u); }
inline std::string dfmt(const ys::Cp<std::vector<i64>> &p) { return fmt_li(*p); } // a list held by a dict
inline std::string dfmt(const ys::Cp<std::vector<double>> &p) { return fmt_lf(*p); }
inline std::string dfmt(const ys::Cp<std::vector<B8>> &p) { return fmt_lb(*p); }
inline std::string dfmt(const ys::Cp<std::vector<ys::Cp<std::string>>> &p) { return fmt_g(*p); }
template <class... U> inline std::string dfmt(const ys::Cp<std::vector<ys::Cp<std::vector<ys::Cp<std::variant<U...>>>>>> &p) { return fmt_g(*p); } // a list of rows of union values held by a dict
template <class T> inline std::string dfmt(const ys::Cp<std::vector<T>> &p) { return fmt_g(*p); } // any other list held by a dict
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
template <class K, class V> inline void dpop_drop(Dict<K, V> &d, const K &k, int line, int col) { // `d.pop(k)` with the value dropped
	if (__builtin_expect(d.erase(k) == 0, 0)) raise("KeyError", "Key " + dkey_str(k) + " is not in the dictionary", line, col);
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
template <class C> inline bool has_bigkey(I k, const C &d) { if (big_boxed(k)) { big_free(k.b); return false; } return d.find(k.v) != d.end(); } // `x is in d` with an int that may have outgrown 64 bits: such a value is in no dict / set of ints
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
// the keys, so a table with a place for each byte does (measured against a list of up to 8 keys that is searched: 25 % fewer cycles for wordle, no mispredicted search)
template <class V> struct ChDict {
	bool has[256] = {};
	V v[256];
	V get(char c, V dflt) const { return has[(unsigned char)c] ? v[(unsigned char)c] : dflt; }
	V *at(char c) { return has[(unsigned char)c] ? &v[(unsigned char)c] : nullptr; }
	V &make(char c, V dflt) { // the slot of c; a new one holds dflt
		V &x = v[(unsigned char)c];
		x = get(c, dflt);
		has[(unsigned char)c] = true;
		return x;
	}
	void put(char c, V x) { has[(unsigned char)c] = true; v[(unsigned char)c] = x; }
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
// the slot of k; a new one holds dflt
template <class K, class V> inline V &dmake(Dict<K, V> &d, const K &k, V dflt) { auto r = d.try_emplace(k); if (r.second) r.first->second = std::move(dflt); return r.first->second; }
template <class V> inline V &dmake(ChDict<V> &d, char c, V dflt) { return d.make(c, dflt); }
// `d[k] = v`; k may be a text that d itself holds: a new entry gets its own copy before the table moves
template <class K, class V> inline void dset(Dict<K, V> &d, const K &k, V v) { d.set(k, std::move(v)); }
template <class K, class V> inline std::vector<std::pair<K, V>> dsnap(const Dict<K, V> &d) { return std::vector<std::pair<K, V>>(d.begin(), d.end()); } // a loop runs over a snapshot (probed)
template <class K, class V> inline std::vector<std::pair<K, char>> dsnap_k(const Dict<K, V> &d) { std::vector<std::pair<K, char>> r; r.reserve(d.size()); for (auto &kv : d) r.emplace_back(kv.first, 0); return r; } // a reference loop over objects: keys only, so a replaced object is freed at once
// A local `dict[int, V]` of scalars (Emitter::idictLocals: made by `{}`, never passed, returned or deleted from, written only by `d[k] = v`): the first CAP entries live in the frame in the order
// they were made, found by a byte table when the key is below 256; any other key, or the CAP+1st entry, moves the whole dict into a Dict once, which keeps the order.
template <class V, int CAP = 48> struct IDict {
	using P = std::pair<i64, V>;
	alignas(P) unsigned char raw[CAP * sizeof(P)];
	unsigned n = 0;
	uint8_t pos[256];
	std::unique_ptr<Dict<i64, V>> big;
	IDict() { memset(pos, 0xFF, 256); }
	P *e() { return reinterpret_cast<P *>(raw); }
	const P *e() const { return reinterpret_cast<const P *>(raw); }
	size_t size() const { return big ? big->size() : n; }
	void spill() { big.reset(new Dict<i64, V>()); for (unsigned i = 0; i < n; i++) big->set(e()[i].first, std::move(e()[i].second)); }
	V &operator[](i64 k) { return make(k, V()); } // the store `d[k] = v` of an assignment whose key or value calls a function
	V *find(i64 k) {
		if (big) return dfind(*big, k);
		if ((uint64_t)k < 256 && pos[k] != 0xFF) return &e()[pos[k]].second;
		return nullptr;
	}
	V &make(i64 k, V dflt) { // the slot of k; a new one holds dflt (it stays where it is until the next make)
		if (__builtin_expect(!big, 1)) {
			if ((uint64_t)k < 256) {
				if (pos[k] != 0xFF) return e()[pos[k]].second;
				if (n < (unsigned)CAP) { pos[k] = (uint8_t)n; new (&e()[n]) P(k, dflt); return e()[n++].second; }
			}
			spill();
		}
		return dmake(*big, k, dflt);
	}
};
template <class V, int C> inline V dget(const IDict<V, C> &d, i64 k, const V &dflt) { V *p = const_cast<IDict<V, C> &>(d).find(k); return p ? *p : dflt; }
template <class V, int C> inline V *dfind(IDict<V, C> &d, i64 k) { return d.find(k); }
template <class V, int C> inline V &dmake(IDict<V, C> &d, i64 k, V dflt) { return d.make(k, dflt); }
template <class V, int C> inline void dset(IDict<V, C> &d, i64 k, V v) { d.make(k, v) = std::move(v); }
// the entries of the loop: the frame's own array while the body does not write d (the emitter checks), else a copy
template <class V> struct IDSnap { std::vector<std::pair<i64, V>> own; const std::pair<i64, V> *p; size_t n; size_t size() const { return n; } const std::pair<i64, V> &operator[](size_t i) const { return p[i]; } };
template <class V, int C> inline IDSnap<V> dsnap(const IDict<V, C> &d) {
	IDSnap<V> s;
	if (d.big) { s.own.assign(d.big->begin(), d.big->end()); s.p = s.own.data(); s.n = s.own.size(); } else { s.p = d.e(); s.n = d.n; }
	return s;
}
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
