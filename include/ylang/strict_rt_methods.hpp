#pragma once
// N8 (report D204): built-in methods of str, list, dict and set as plain C++ (no ys::mcall, no bridge lock, no V conversion).
// The VM stays the reference: the algorithms are the VM's own (include/ylang/pystring.h is shared) or mirror src/methods_ext_str.cpp /
// src/methods.cpp line by line; every error is raised by the VM's own method (vm_raise), so its type and text are the VM's.
// Included by a generated program only when it uses one of these functions (the emitter sets gUsesMeth).
#include "msvc_compat.hpp" // the GCC builtins used below
#include "ylang/strict_rt_dict.hpp"
#include <string>
#include <vector>
#include <algorithm>
#include <optional>
#include <cerrno>
#include <cctype>
#include <cstdlib>

namespace ys {
// list.compact(): the None elements leave the list, in place
template <class T> inline bool none_elem(const std::optional<T> &e) { return !e; }
template <class T> inline bool none_elem(const T &) { return false; }
template <class T> inline bool none_elem(const ys::Cp<T> &e) { return none_elem(*e); } // a cell of the list
template <class L> inline void list_compact(L &v) { v.erase(std::remove_if(v.begin(), v.end(), [](const auto &e) { return none_elem(e); }), v.end()); }

namespace sm {

using SL = std::vector<ys::Cp<std::string>>; // list[str]

inline std::string &lv(std::string &&s) { return static_cast<std::string &>(s); } // a temporary string as the receiver of an in-place method: it lives to the end of the full expression

// the VM's own method raises the error (and would do the work); never returns
[[noreturn]] void vm_raise(const std::string &s, const char *name, std::initializer_list<V> args, int line, int col);

// str.to_int() / to_float(): the plain case parsed here, with the VM's own tests (src/methods_ext_str.cpp); a failure, a bigint result or any doubt runs the VM's method (its error, its bigint)
inline I s_to_int(const std::string &s, int line, int col) {
	if (!s.empty() && !std::isspace((unsigned char)s[0]) && !std::isspace((unsigned char)s.back())) {
		errno = 0;
		char *end = nullptr;
		long long v = std::strtoll(s.c_str(), &end, 10);
		if (end == s.c_str() + s.size() && errno != ERANGE) return mk(v);
	}
	return as_I(mcall(s, "to_int", {}, line, col));
}
inline double s_to_float(const std::string &s, int line, int col) {
	if (!s.empty() && !std::isspace((unsigned char)s[0]) && !std::isspace((unsigned char)s.back())) {
		char *end = nullptr;
		double v = std::strtod(s.c_str(), &end);
		if (end == s.c_str() + s.size()) return v;
	}
	return as_f(mcall(s, "to_float", {}, line, col));
}

// ---- tests (no arguments)
bool s_isalpha(const std::string &s);
bool s_isalnum(const std::string &s);
bool s_isdigit(const std::string &s);
bool s_isspace(const std::string &s);
// the same four tests and the case maps inline, for the "C" locale (the program never calls setlocale): the emitter uses these names
template <class P> inline bool s_all_i(const std::string &s, P p) { if (s.empty()) return false; for (unsigned char c : s) if (!p(c)) return false; return true; }
inline bool s_isalpha_i(const std::string &s) { return s_all_i(s, [](unsigned char c) { return (c | 32) >= 'a' && (c | 32) <= 'z'; }); }
inline bool s_isalnum_i(const std::string &s) { return s_all_i(s, [](unsigned char c) { return ((c | 32) >= 'a' && (c | 32) <= 'z') || (c >= '0' && c <= '9'); }); }
inline bool s_isdigit_i(const std::string &s) { return s_all_i(s, [](unsigned char c) { return c >= '0' && c <= '9'; }); }
inline bool s_isspace_i(const std::string &s) { return s_all_i(s, [](unsigned char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }); }
bool s_isupper(const std::string &s);
bool s_islower(const std::string &s);
bool s_isdecimal(const std::string &s); // the VM's isdecimal (sign, digits, one dot)
bool s_isnumeric(const std::string &s);

// ---- search
inline bool s_startswith(const std::string &s, const std::string &p) { return s.size() >= p.size() && s.compare(0, p.size(), p) == 0; }
inline bool s_endswith(const std::string &s, const std::string &p) { return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0; }
inline bool s_contains(const std::string &s, const std::string &p) { return s.find(p) != std::string::npos; }
i64 s_find(const std::string &s, const std::string &sub, i64 start); // find(sub[, start])
i64 s_rfind(const std::string &s, const std::string &sub);
i64 s_index(const std::string &s, const std::string &sub, int line, int col);
i64 s_count(const std::string &s, const std::string &sub, i64 start, i64 end, int nargs, int line, int col);

// ---- pieces
// the library builds plain strings; the cells (ys::Cp) are made here, in the program's own translation unit (the library and a sanitizer build may allocate cells differently)
std::vector<std::string> s_split_raw(const std::string &s, const std::string &d); // split(d): an empty d gives the characters
std::vector<std::string> s_split_ws_raw(const std::string &s); // split(): words
std::vector<std::string> s_lines_raw(const std::string &s);
std::vector<std::string> s_chars_raw(const std::string &s, int nargs, i64 b, i64 e);
inline SL to_sl(std::vector<std::string> &&v) { SL r; r.reserve(v.size()); for (auto &x : v) r.push_back(ys::mkc<std::string>(std::move(x))); return r; }
template <class T> inline T a_piece(const char *b, const char *e) { if constexpr (std::is_same<T, std::string>::value) return std::string(b, e); else return ys::mkc<std::string>(std::string(b, e)); }
template <class T> std::vector<T> split_as(const std::string &s, const std::string &d) { // T: a cell, or the plain text (a list only read by index, Emitter::plainTexts)
	if (d.size() != 1) { if constexpr (std::is_same<T, std::string>::value) return s_split_raw(s, d); else return to_sl(s_split_raw(s, d)); }
	const char *p = s.data(), *const end = p + s.size();
	const char c = d[0];
	size_t n = 1;
	for (const char *q = p; q < end; q++) n += *q == c;
	std::vector<T> r;
	r.reserve(n);
	for (const char *q; p < end && (q = (const char *)memchr(p, c, end - p)); p = q + 1) r.push_back(a_piece<T>(p, q)); // (the library's memchr is vectorised)
	r.push_back(a_piece<T>(p, end));
	return r;
}
inline SL s_split(const std::string &s, const std::string &d) { return split_as<SL::value_type>(s, d); }
inline std::vector<std::string> s_split_plain(const std::string &s, const std::string &d) { return split_as<std::string>(s, d); }
std::string s_piece(const std::string &s, const std::string &d, i64 k, int line, int col); // split(d)[k] for a d that is not empty, k >= -1
inline bool is_blank(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); } // std::isspace of the "C" locale
template <class T> std::vector<T> split_ws_as(const std::string &s) { // runs of blanks separate the words
	const char *p = s.data(), *const end = p + s.size();
	size_t n = 0;
	bool gap = true;
	for (const char *q = p; q < end; q++) { const bool b = is_blank(*q); n += gap && !b; gap = b; }
	std::vector<T> r;
	r.reserve(n);
	while (n--) {
		while (is_blank(*p)) p++;
		const char *const w = p;
		while (p < end && !is_blank(*p)) p++;
		r.push_back(a_piece<T>(w, p));
	}
	return r;
}
inline SL s_split_ws(const std::string &s) { return split_ws_as<SL::value_type>(s); }
inline std::vector<std::string> s_split_ws_plain(const std::string &s) { return split_ws_as<std::string>(s); }
inline SL s_lines(const std::string &s) { return to_sl(s_lines_raw(s)); }
inline SL s_chars(const std::string &s, int nargs, i64 b, i64 e) { return to_sl(s_chars_raw(s, nargs, b, e)); }
std::tuple<std::string, std::string, std::string> s_partition(const std::string &s, const std::string &sep, bool last, int line, int col);
std::string s_join(const SL &v, const std::string &sep);
std::string s_join_ints(const std::vector<i64> &v, const std::string &sep);

// ---- in place (the receiver changes and is returned) and their `modify_original = false` copies
std::string &s_upper(std::string &s);
std::string &s_lower(std::string &s);
inline std::string &s_append(std::string &s, const std::string &x) { sapp(s, x); return s; } // (x may be s itself)
inline std::string &s_upper_i(std::string &s) { for (char &c : s) if (c >= 'a' && c <= 'z') c = (char)(c - 32); return s; }
inline std::string &s_lower_i(std::string &s) { for (char &c : s) if (c >= 'A' && c <= 'Z') c = (char)(c + 32); return s; }
std::string &s_capitalize(std::string &s);
std::string &s_casefold(std::string &s);
std::string &s_title(std::string &s);
std::string &s_swapcase(std::string &s);
std::string s_upper_c(const std::string &s);
std::string s_lower_c(const std::string &s);
std::string s_capitalize_c(const std::string &s);
std::string s_casefold_c(const std::string &s);
// strip / lstrip / rstrip (kind 0 both, 1 left, 2 right; chars = the default set when `dflt`), trim / trim_left / trim_right are the same with the ext table's loop
std::string &s_strip(std::string &s, int kind, const std::string &chars);
std::string s_strip_c(const std::string &s, int kind, const std::string &chars);
std::string &s_trim(std::string &s, int kind, const std::string &chars);
extern const std::string k_ws; // " \t\n\r\v\f"
// ljust / rjust / center (kind 0 / 1 / 2, the VM's base methods), pad_left / pad_right (kind 3 / 4, the ext ones)
std::string &s_just(std::string &s, int kind, i64 width, const std::string &fill, bool hasFill, const char *name, int line, int col);
std::string s_just_c(const std::string &s, int kind, i64 width, const std::string &fill, bool hasFill, const char *name, int line, int col);
std::string &s_zfill(std::string &s, i64 width, const char *name, int line, int col);
std::string &s_repeat(std::string &s, i64 n, int line, int col);
std::string &s_replace(std::string &s, const std::string &from, const std::string &to, int mode, const char *name, int line, int col); // mode 0 all, 1 first, 2 last
std::string &s_remove_prefix(std::string &s, const std::string &p);
std::string &s_remove_suffix(std::string &s, const std::string &p);


// ---------------------------------------------------------------------------------------------------- lists
// L: std::vector<int64_t> / std::vector<double> / std::vector<ys::Cp<std::string>> (a list[int] / list[float] / list[str]). The VM's methods
// (src/methods.cpp, src/methods_ext.cpp) are mirrored; an error is raised by the VM's own method on the same list (lraise).
template <class T> inline const T &elv(const T &x) { return x; }
template <class T> inline const T &elv(const ys::Cp<T> &x) { return *x; }
template <class L> [[noreturn]] void lraise(const L &v, const char *name, std::initializer_list<V> args, int line, int col) {
	V r = vof(v);
	call_method(r, name, args, line, col);
	raise("InternalError", std::string("list.") + name + ": the VM did not raise the error the native backend expected", line, col);
}
template <class L> inline auto l_first(const L &v, int line, int col) -> const std::decay_t<decltype(elv(v[0]))> & {
	if (__builtin_expect(v.empty(), 0)) lraise(v, "first", {}, line, col);
	return elv(v.front());
}
template <class L> inline auto l_last(const L &v, int line, int col) -> const std::decay_t<decltype(elv(v[0]))> & {
	if (__builtin_expect(v.empty(), 0)) lraise(v, "last", {}, line, col);
	return elv(v.back());
}
template <class L> inline L l_sorted(const L &v, bool rev) { // sortedCopy: a stable sort, then reversed
	L r(v);
	if (rev) stableSort(r, [](const auto &a, const auto &b) { return elv(b) < elv(a); }); // descending and stable: equal elements keep their order
	else stableSort(r, [](const auto &a, const auto &b) { return elv(a) < elv(b); });
	return r;
}
template <class L> inline L l_reversed(const L &v) { return L(v.rbegin(), v.rend()); }
template <class L, class X> inline i64 l_index(const L &v, const X &x) { for (size_t i = 0; i < v.size(); i++) if (elv(v[i]) == x) return (i64)i; return -1; }
template <class L, class X> inline i64 l_count(const L &v, const X &x) { i64 c = 0; for (auto &e : v) if (elv(e) == x) c++; return c; }
I l_sum_i(const std::vector<i64> &v, int line, int col);
double l_average_i(const std::vector<i64> &v, int line, int col);
inline double l_sum_f(const std::vector<double> &v) { double t = 0; for (double d : v) t = t + d; return t; } // 0 + el, left to right
inline double l_average_f(const std::vector<double> &v) { if (v.empty()) return 0.0; double t = 0; for (double d : v) t = t + d; return t / (double)v.size(); }
template <class L> inline auto l_min(const L &v, int line, int col) -> std::decay_t<decltype(elv(v[0]))> {
	if (__builtin_expect(v.empty(), 0)) lraise(v, "min", {}, line, col);
	size_t b = 0;
	for (size_t i = 1; i < v.size(); i++) if (elv(v[i]) < elv(v[b])) b = i;
	return elv(v[b]);
}
template <class L> inline auto l_max(const L &v, int line, int col) -> std::decay_t<decltype(elv(v[0]))> {
	if (__builtin_expect(v.empty(), 0)) lraise(v, "max", {}, line, col);
	size_t b = 0;
	for (size_t i = 1; i < v.size(); i++) if (elv(v[i]) > elv(v[b])) b = i;
	return elv(v[b]);
}
template <class L, class X> inline void l_remove(L &v, const X &x, int line, int col) {
	for (size_t i = 0; i < v.size(); i++) if (elv(v[i]) == x) { v.erase(v.begin() + (std::ptrdiff_t)i); return; }
	lraise(v, "remove", {vof(x)}, line, col);
}
template <class L> inline void l_extend(L &v, const L &o) { // `xs.extend(xs)`: the elements as they were
	if (static_cast<const void *>(&v) == static_cast<const void *>(&o)) { L snap(o); v.insert(v.end(), snap.begin(), snap.end()); }
	else v.insert(v.end(), o.begin(), o.end());
}
template <class L> inline void l_unique(L &v) { // the first of equal elements stays
	L out;
	for (auto &e : v) { bool ex = false; for (auto &u : out) if (elv(u) == elv(e)) { ex = true; break; } if (!ex) out.push_back(e); }
	v = std::move(out);
}
void l_unique_i(std::vector<i64> &v);
inline void sort_floats(std::vector<double> &v, bool rev = false) { // what the VM's stable sort gives, with the speed of std::sort: only nan (not ordered) and -0.0 / 0.0 (equal, but different texts) need care
	std::vector<double> zeros;
	for (double x : v) {
		if (x != x) return rev ? stableSort(v, [](double a, double b) { return b < a; }) : stableSort(v, [](double a, double b) { return a < b; });
		if (x == 0) zeros.push_back(x);
	}
	if (rev) { // descending and stable: the zeros (-0.0 and 0.0 are equal) keep their order
		std::sort(v.begin(), v.end(), std::greater<double>());
		std::copy(zeros.begin(), zeros.end(), std::lower_bound(v.begin(), v.end(), 0.0, std::greater<double>()));
		return;
	}
	std::sort(v.begin(), v.end());
	std::copy(zeros.begin(), zeros.end(), std::lower_bound(v.begin(), v.end(), 0.0));
}
template <class L> inline void l_sort(L &v, bool rev) { // on a copy, replaced at the end (the VM)
	L e(v);
	if (e.size() > 1) {
		if constexpr (std::is_same_v<L, std::vector<double>>) sort_floats(e, rev);
		else if constexpr (std::is_arithmetic_v<typename L::value_type> || std::is_same_v<typename L::value_type, std::string>) { // equal elements are not told apart
			std::sort(e.begin(), e.end());
			if (rev) std::reverse(e.begin(), e.end());
		} else if (rev) stableSort(e, [](const auto &a, const auto &b) { return elv(b) < elv(a); }); // equal strings in shared cells are different places; descending and stable
		else stableSort(e, [](const auto &a, const auto &b) { return elv(a) < elv(b); });
	}
	v = std::move(e);
}
// a lambda is called directly; the VM walks a snapshot of the elements (a callback that changes the list does not change the walk)
template <class T> inline void pushv(std::vector<T> &o, T x) { o.push_back(std::move(x)); }
inline void pushv(std::vector<ys::Cp<std::string>> &o, std::string x) { o.push_back(ys::mkc<std::string>(std::move(x))); }
template <class Out, class L, class F> inline Out l_map(const L &v, F &&f) { L snap(v); Out o; o.reserve(snap.size()); for (auto &e : snap) pushv(o, f(elv(e))); return o; }
template <class L, class F> inline L l_select(const L &v, F &&f, bool keep) { L snap(v), o; for (auto &e : snap) if ((bool)f(elv(e)) == keep) o.push_back(e); return o; }
template <class L, class F> inline auto l_find(const L &v, F &&f) -> std::optional<std::decay_t<decltype(elv(v[0]))>> {
	L snap(v);
	for (auto &e : snap) if ((bool)f(elv(e))) return elv(e);
	return std::nullopt;
}
template <class U, class L, class F> inline U l_fold(const L &v, U acc, F &&f) { L snap(v); for (auto &e : snap) acc = f(acc, elv(e)); return acc; }
template <class L, class F> inline void l_sort_by(L &v, F &&f, bool rev) {
	L snap(v);
	using Key = std::decay_t<decltype(f(elv(snap[0])))>;
	std::vector<Key> keys;
	for (auto &e : snap) keys.push_back(f(elv(e)));
	std::vector<size_t> idx(snap.size());
	for (size_t i = 0; i < idx.size(); i++) idx[i] = i;
	if (rev) stableSort(idx, [&](size_t p, size_t q) { return keys[q] < keys[p]; }); // descending and stable: equal keys keep their order
	else stableSort(idx, [&](size_t p, size_t q) { return keys[p] < keys[q]; });
	L out;
	for (size_t i : idx) out.push_back(snap[i]);
	v = std::move(out);
}


// ---------------------------------------------------------------------------------------------------- dicts (ys::Dict: the VM's own table, insertion order)
template <class D> [[noreturn]] void draise(const D &d, const char *name, std::initializer_list<V> args, int line, int col) {
	V r = vof(d);
	call_method(r, name, args, line, col);
	raise("InternalError", std::string("dict.") + name + ": the VM did not raise the error the native backend expected", line, col);
}
template <class D, class K> inline bool d_has_key(const D &d, const K &k) { return d.count(k) > 0; }
template <class D, class X> inline bool d_has_value(const D &d, const X &x) { for (auto &kv : d) if (kv.second == x) return true; return false; }
template <class D> inline void d_update(D &d, const D &o) { // update / merge: the keys of `o` in its order, new keys appended, old ones keep their place
	if (static_cast<const void *>(&d) == static_cast<const void *>(&o)) return;
	for (auto &kv : o) d[kv.first] = kv.second;
}
template <class D, class K> inline typename D::mapped_type d_pop(D &d, const K &k, int line, int col) {
	auto it = d.find(k);
	if (__builtin_expect(it == d.end(), 0)) draise(d, "pop", {vof(k)}, line, col);
	auto v = it->second;
	d.erase(k);
	return v;
}
template <class D, class K> inline typename D::mapped_type d_pop_obj(D &d, const K &k, int line, int col) { // objects have no VM value: the error comes from an empty dict (it names only the key)
	auto it = d.find(k);
	if (__builtin_expect(it == d.end(), 0)) draise(Dict<typename D::key_type, i64>(), "pop", {vof(k)}, line, col);
	auto v = it->second;
	d.erase(k);
	return v;
}
template <class D> inline typename D::mapped_type d_pop0(D &d, int line, int col) {
	if (__builtin_expect(d.empty(), 0)) draise(d, "pop", {}, line, col);
	auto it = d.begin();
	auto v = it->second;
	auto k = it->first;
	d.erase(k);
	return v;
}
template <class D, class K, class X> inline typename D::mapped_type d_get_or_insert(D &d, const K &k, const X &x) {
	auto it = d.find(k);
	if (it != d.end()) return it->second;
	d[k] = x;
	return x;
}
template <class D, class X> inline std::optional<typename D::key_type> d_find_key(const D &d, const X &x) { for (auto &kv : d) if (kv.second == x) return kv.first; return std::nullopt; }


// ---------------------------------------------------------------------------------------------------- sets (ys::Set: the VM's table; the walk is over a snapshot in table order)
template <class S> inline V set_as_vm(const S &s, int line, int col) { V l = V::newlist(); for (auto &e : s) V::push(l, V::of(e)); return call_func("set", {l}, line, col); }
template <class S> [[noreturn]] void sraise(const S &s, const char *name, int line, int col) {
	V r = set_as_vm(s, line, col);
	call_method(r, name, {}, line, col);
	raise("InternalError", std::string("set.") + name + ": the VM did not raise the error the native backend expected", line, col);
}
template <class S> inline typename S::key_type set_min(const S &s, int line, int col) { if (__builtin_expect(s.empty(), 0)) sraise(s, "min", line, col); auto b = s.begin(); typename S::key_type best = *b; for (auto &e : s) if (e < best) best = e; return best; }
template <class S> inline typename S::key_type set_max(const S &s, int line, int col) { if (__builtin_expect(s.empty(), 0)) sraise(s, "max", line, col); typename S::key_type best = *s.begin(); for (auto &e : s) if (best < e) best = e; return best; }
template <class S> inline I set_sum_i(const S &s, int line, int col) {
	i64 t = 0;
	for (i64 x : s) if (__builtin_add_overflow(t, x, &t)) { V r = set_as_vm(s, line, col); return as_I(call_method(r, "sum", {}, line, col)); }
	return mk(t);
}
template <class S, class F> inline S set_select(const S &s, F &&f, bool keep) { std::vector<typename S::key_type> snap(s.begin(), s.end()); S o; for (auto &e : snap) if ((bool)f(e) == keep) o.insert(e); return o; }
template <class S, class F> inline std::optional<typename S::key_type> set_find(const S &s, F &&f) { std::vector<typename S::key_type> snap(s.begin(), s.end()); for (auto &e : snap) if ((bool)f(e)) return e; return std::nullopt; }
template <class T> inline bool truthy_el(const T &x) { return x != 0; }
inline bool truthy_el(const std::string &x) { return !x.empty(); }
template <class S, class F> inline bool set_of(const S &s, F &&f, int kind) { // All_Of 0, Any_Of 1, None_Of 2, One_Of 3: the first decisive element ends the walk
	std::vector<typename S::key_type> snap(s.begin(), s.end());
	int hits = 0;
	for (auto &e : snap) {
		bool t = (bool)f(e);
		if (kind == 0 && !t) return false;
		if (kind == 1 && t) return true;
		if (kind == 2 && t) return false;
		if (kind == 3 && t && ++hits > 1) return false;
	}
	return kind == 0 || kind == 2 || (kind == 3 && hits == 1);
}
template <class S, class F> inline bool set_quant(const S &s, F &&f, bool all) { std::vector<typename S::key_type> snap(s.begin(), s.end()); for (auto &e : snap) { bool t = (bool)f(e); if (all && !t) return false; if (!all && t) return true; } return all; }
template <class S> inline bool set_quant0(const S &s, bool all) { for (auto &e : s) { bool t = truthy_el(e); if (all && !t) return false; if (!all && t) return true; } return all; }


// ---------------------------------------------------------------------------------------------------- built-in functions on one list: sum(xs), max(xs), min(xs)
template <class L> inline auto f_extreme(const L &v, bool wantMax, const char *fn, int line, int col) -> std::decay_t<decltype(elv(v[0]))> {
	if (__builtin_expect(v.empty(), 0)) { V r = vof(v); call_func(fn, {r}, line, col); raise("InternalError", std::string(fn) + "(): the VM did not raise the error the native backend expected", line, col); }
	size_t b = 0;
	for (size_t i = 1; i < v.size(); i++) if (wantMax ? elv(v[b]) < elv(v[i]) : elv(v[i]) < elv(v[b])) b = i;
	return elv(v[b]);
}
inline I f_sum_i(const std::vector<i64> &v, int line, int col) {
	i64 t = 0;
	for (i64 x : v) if (__builtin_add_overflow(t, x, &t)) { V r = vof(v); return as_I(call_func("sum", {r}, line, col)); }
	return mk(t);
}

// N9: enumerate / zip of native lists: a list of tuples (the VM's `[(i, x), ...]`); a str element is copied out of its cell
template <class R, class TT, class L> inline R l_enumerate(const L &v) {
	R r;
	r.reserve(v.size());
	i64 i = 0;
	for (auto &e : v) r.push_back(ys::mkc<TT>(TT(i++, elv(e))));
	return r;
}
template <class R, class TT, class... L> inline R l_zip(const L &...ls) {
	size_t n = std::min({ls.size()...});
	R r;
	r.reserve(n);
	for (size_t i = 0; i < n; i++) r.push_back(ys::mkc<TT>(TT(elv(ls[i])...)));
	return r;
}
// lists of objects: the elements are handles, the results hold the same objects. A callback sees a snapshot, as above
template <class L, class F> inline L l_filter(const L &v, F &&f) { return l_select(v, f, true); }
template <class L, class F> inline L l_reject(const L &v, F &&f) { return l_select(v, f, false); }
template <class L, class F> inline bool l_any_f(const L &v, F &&f) { L snap(v); for (auto &e : snap) if ((bool)f(elv(e))) return true; return false; }
template <class L, class F> inline bool l_all_f(const L &v, F &&f) { L snap(v); for (auto &e : snap) if (!(bool)f(elv(e))) return false; return true; }
template <class L, class F> inline bool l_none_f(const L &v, F &&f) { return !l_any_f(v, f); }
template <class L, class F> inline i64 l_find_index(const L &v, F &&f) { L snap(v); for (size_t i = 0; i < snap.size(); i++) if ((bool)f(elv(snap[i]))) return (i64)i; return -1; }
template <class L, class F> inline void l_each(const L &v, F &&f) { L snap(v); for (auto &e : snap) f(elv(e)); }
template <class L, class F> inline typename L::value_type l_find_o(const L &v, F &&f) { L snap(v); for (auto &e : snap) if ((bool)f(e)) return e; return nullptr; }
template <class L, class A, class F> inline A l_fold_o(L v, A acc, F &&f) { for (auto &e : v) acc = f(acc, e); return acc; } // v is the snapshot the callback may not change
// list.contains / swap / copy / take / drop / any / all / sorted_by on lists of numbers (src/methods_ext.cpp): the VM's own method raises every error
template <class L, class X> inline bool l_contains(const L &v, const X &x) { for (auto &e : v) if (elv(e) == x) return true; return false; }
template <class L> inline void l_swap(L &v, i64 i, i64 j, int line, int col) {
	const i64 n = (i64)v.size(), a = i < 0 ? i + n : i, b = j < 0 ? j + n : j;
	if (__builtin_expect(a < 0 || a >= n || b < 0 || b >= n, 0)) lraise(v, "swap", {V::of(i), V::of(j)}, line, col);
	std::swap(v[(size_t)a], v[(size_t)b]);
}
template <class L> inline L l_copy(const L &v) { return v; }
template <class L> inline L l_take(const L &v, i64 n, int line, int col) {
	if (__builtin_expect(n < 0, 0)) lraise(v, "take", {V::of(n)}, line, col);
	return L(v.begin(), v.begin() + (std::ptrdiff_t)std::min<size_t>((size_t)n, v.size()));
}
template <class L> inline L l_drop(const L &v, i64 n, int line, int col) {
	if (__builtin_expect(n < 0, 0)) lraise(v, "drop", {V::of(n)}, line, col);
	return L(v.begin() + (std::ptrdiff_t)std::min<size_t>((size_t)n, v.size()), v.end());
}
template <class L, class F> inline bool l_any(const L &v, F &&f) { L snap(v); for (auto &e : snap) if ((bool)f(elv(e))) return true; return false; }
template <class L, class F> inline bool l_all(const L &v, F &&f) { L snap(v); for (auto &e : snap) if (!(bool)f(elv(e))) return false; return true; }
template <class L, class F> inline L l_sorted_by_k(const L &v, F &&f, bool rev) { L r(v); if (!r.empty()) l_sort_by(r, f, rev); return r; }
template <class L, class F> inline void l_sort_by_o(L &v, F &&f) { if (!v.empty()) l_sort_by(v, f, false); }
template <class L, class F> inline L l_sorted_by(const L &v, F &&f) { L r(v); l_sort_by_o(r, f); return r; }
template <class T> inline T l_end_o(const std::vector<T> &v, bool last, int line, int col) {
	if (__builtin_expect(v.empty(), 0)) raise("EmptyContainerError", last ? "list.last() on an empty list" : "list.first() on an empty list", line, col);
	return last ? v.back() : v.front();
}
template <class T> inline void l_remove_o(std::vector<T> &v, const T &x, int line, int col) {
	for (size_t i = 0; i < v.size(); i++) if (oeq(v[i], x)) { v.erase(v.begin() + (std::ptrdiff_t)i); return; }
	raise("ValueError", "list.remove(x): x not in list", line, col);
}
} // namespace sm
} // namespace ys
