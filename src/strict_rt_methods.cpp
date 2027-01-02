// N8 (report D204): the out-of-line half of include/ylang/strict_rt_methods.hpp. Algorithms are the VM's: include/ylang/pystring.h
// (shared) or the loops of src/methods_ext_str.cpp, copied statement by statement. Errors come from the VM's own method (vm_raise).
#include "ylang/strict_rt_methods.hpp"
#include "ylang/pystring.h"
#include <cctype>
#include <climits>
#include <unordered_set>

namespace ys {
namespace sm {

const std::string k_ws = " \t\n\r\v\f";

static std::string &vm_inplace(std::string &s, const char *name, std::initializer_list<V> args, int line, int col) {
	V r = V::of(s);
	call_method(r, name, args, line, col);
	s = as_s(r);
	return s;
}
void vm_raise(const std::string &s, const char *name, std::initializer_list<V> args, int line, int col) {
	V r = V::of(s);
	call_method(r, name, args, line, col);
	raise("InternalError", std::string("string.") + name + ": the VM did not raise the error the native backend expected", line, col);
}

// ---- tests
static bool allOf(const std::string &s, int (*p)(int)) {
	if (s.empty()) return false;
	for (unsigned char c : s) if (!p(c)) return false;
	return true;
}
bool s_isalpha(const std::string &s) { return allOf(s, [](int c) { return (int)(std::isalpha(c) != 0); }); }
bool s_isalnum(const std::string &s) { return allOf(s, [](int c) { return (int)(std::isalnum(c) != 0); }); }
bool s_isdigit(const std::string &s) { return allOf(s, [](int c) { return (int)(std::isdigit(c) != 0); }); }
bool s_isspace(const std::string &s) { return allOf(s, [](int c) { return (int)(std::isspace(c) != 0); }); }
bool s_isupper(const std::string &s) { return ::isupper_str(s); }
bool s_islower(const std::string &s) { return ::islower_str(s); }
bool s_isdecimal(const std::string &s) { return ::isdecimal_str(s); }
bool s_isnumeric(const std::string &s) { // methods_ext_str.cpp isNumeric
	size_t i = (!s.empty() && (s[0] == '-' || s[0] == '+')) ? 1 : 0;
	bool digit = false, dot = false;
	for (; i < s.size(); i++) {
		if (std::isdigit((unsigned char)s[i])) digit = true;
		else if (s[i] == '.' && !dot) dot = true;
		else return false;
	}
	return digit;
}

// ---- search
i64 s_find(const std::string &s, const std::string &sub, i64 start) {
	if (start < 0) start = std::max<i64>(0, (i64)s.size() + start);
	if (start > (i64)s.size()) return -1;
	size_t p = sub.size() == 1 ? s.find(sub[0], (size_t)start) : s.find(sub, (size_t)start);
	return p == std::string::npos ? -1 : (i64)p;
}
i64 s_rfind(const std::string &s, const std::string &sub) {
	size_t p = s.rfind(sub);
	return p == std::string::npos ? -1 : (i64)p;
}
i64 s_index(const std::string &s, const std::string &sub, int line, int col) {
	int found = ::index(s, sub);
	if (found < 0) vm_raise(s, "index", {V::of(sub)}, line, col);
	return found;
}
i64 s_count(const std::string &s, const std::string &sub, i64 start, i64 end, int nargs, int line, int col) {
	if (nargs == 1) return ::count(s, sub);
	if (start < 0) {
		if (nargs == 2) vm_raise(s, "count", {V::of(sub), V::of(start)}, line, col);
		vm_raise(s, "count", {V::of(sub), V::of(start), V::of(end)}, line, col);
	}
	if (nargs == 2) return ::count(s, sub, (size_t)start);
	return ::count(s, sub, (size_t)start, (size_t)end);
}

// ---- pieces
std::vector<std::string> s_split_raw(const std::string &s, const std::string &d) {
	std::vector<std::string> r;
	if (d.empty()) { // the characters
		r.reserve(s.size());
		for (char c : s) r.push_back(std::string(1, c));
		return r;
	}
	size_t pos = 0, found;
	r.reserve(s.size() / d.size() / 2 + 1);
	while ((found = s.find(d, pos)) != std::string::npos) {
		r.push_back(s.substr(pos, found - pos));
		pos = found + d.size();
	}
	r.push_back(s.substr(pos));
	return r;
}
std::string s_piece(const std::string &s, const std::string &d, i64 k, int line, int col) {
	if (k < 0) {
		const size_t at = d.size() == 1 ? s.rfind(d[0]) : std::string::npos;
		if (at != std::string::npos) return s.substr(at + 1);
	} else {
		size_t pos = 0;
		for (i64 i = 0;; i++) {
			const size_t found = d.size() == 1 ? s.find(d[0], pos) : s.find(d, pos);
			if (i == k) return s.substr(pos, found == std::string::npos ? found : found - pos);
			if (found == std::string::npos) break;
			pos = found + d.size();
		}
	}
	const std::vector<std::string> all = s_split_raw(s, d); // the last piece for a longer d, or the IndexError
	return ys::at(all, k, line, col);
}
std::vector<std::string> s_split_ws_raw(const std::string &s) { // `in >> w` on an istringstream: runs of isspace characters separate the words
	std::vector<std::string> r;
	size_t i = 0, n = s.size();
	while (i < n) {
		while (i < n && std::isspace((unsigned char)s[i])) i++;
		size_t b = i;
		while (i < n && !std::isspace((unsigned char)s[i])) i++;
		if (i > b) r.push_back(s.substr(b, i - b));
	}
	return r;
}
std::vector<std::string> s_lines_raw(const std::string &s) { // splitLines
	std::vector<std::string> r;
	size_t at = 0;
	while (at < s.size()) {
		size_t p = s.find('\n', at);
		std::string l = s.substr(at, p == std::string::npos ? std::string::npos : p - at);
		if (!l.empty() && l.back() == '\r') l.pop_back();
		r.push_back(std::move(l));
		if (p == std::string::npos) break;
		at = p + 1;
	}
	return r;
}
std::vector<std::string> s_chars_raw(const std::string &s, int nargs, i64 b, i64 e) {
	return ::chars(s, nargs >= 1 ? b : 0, nargs >= 2 ? e : LLONG_MAX);
}
std::tuple<std::string, std::string, std::string> s_partition(const std::string &s, const std::string &sep, bool last, int line, int col) {
	if (sep.empty()) vm_raise(s, last ? "rpartition" : "partition", {V::of(sep)}, line, col);
	size_t p = last ? s.rfind(sep) : s.find(sep);
	if (p == std::string::npos) return last ? std::make_tuple(std::string(), std::string(), s) : std::make_tuple(s, std::string(), std::string());
	return std::make_tuple(s.substr(0, p), sep, s.substr(p + sep.size()));
}
std::string s_join(const SL &v, const std::string &sep) {
	if (v.empty()) return std::string();
	size_t len = sep.size() * (v.size() - 1);
	for (auto &x : v) len += x->size();
	std::string r;
	r.reserve(len);
	for (size_t i = 0; i < v.size(); i++) {
		r += *v[i];
		if (i + 1 < v.size()) r += sep;
	}
	return r;
}
std::string s_join_ints(const std::vector<i64> &v, const std::string &sep) {
	std::string r;
	for (size_t i = 0; i < v.size(); i++) {
		r += std::to_string(v[i]);
		if (i + 1 < v.size()) r += sep;
	}
	return r;
}

// ---- in place
std::string &s_upper(std::string &s) { ::upper_inplace(s); return s; }
std::string &s_lower(std::string &s) { ::lower_inplace(s); return s; }
std::string &s_capitalize(std::string &s) { if (!s.empty() && s[0] >= 'a' && s[0] <= 'z') s[0] = (char)::toupper((unsigned char)s[0]); return s; }
std::string &s_casefold(std::string &s) { for (char &c : s) if (c >= 'A' && c <= 'Z') c = char(c + 32); return s; }
std::string &s_title(std::string &s) { bool start = true; for (auto &c : s) { c = (char)(start ? std::toupper((unsigned char)c) : std::tolower((unsigned char)c)); start = !std::isalnum((unsigned char)c); } return s; }
std::string &s_swapcase(std::string &s) { for (auto &c : s) c = (char)(std::isupper((unsigned char)c) ? std::tolower((unsigned char)c) : std::toupper((unsigned char)c)); return s; }
std::string s_upper_c(const std::string &s) { return ::upper(s); }
std::string s_lower_c(const std::string &s) { return ::lower(s); }
std::string s_capitalize_c(const std::string &s) { return ::capitalize(s); }
std::string s_casefold_c(const std::string &s) { return ::casefold(s); }

std::string s_strip_c(const std::string &s, int kind, const std::string &chars) {
	return kind == 0 ? ::strip(s, chars) : kind == 1 ? ::lstrip(s, chars) : ::rstrip(s, chars);
}
std::string &s_strip(std::string &s, int kind, const std::string &chars) {
	if (kind != 2) {
		size_t start = s.find_first_not_of(chars);
		if (start == std::string::npos) { s.clear(); return s; }
		if (kind == 1) { s.erase(0, start); return s; }
		size_t end = s.find_last_not_of(chars);
		s = s.substr(start, end - start + 1);
		return s;
	}
	size_t end = s.find_last_not_of(chars);
	if (end == std::string::npos) s.clear(); else s.resize(end + 1);
	return s;
}
std::string &s_trim(std::string &s, int kind, const std::string &chars) { // trimWith
	size_t b = 0, e = s.size();
	if (kind != 2) while (b < e && chars.find(s[b]) != std::string::npos) b++;
	if (kind != 1) while (e > b && chars.find(s[e - 1]) != std::string::npos) e--;
	s = s.substr(b, e - b);
	return s;
}

static bool justOk(i64 width, const std::string &fill, bool hasFill) {
	return width <= 500000000 && width >= INT_MIN && (!hasFill || fill.size() == 1);
}
std::string s_just_c(const std::string &s, int kind, i64 width, const std::string &fill, bool hasFill, const char *name, int line, int col) {
	if (!justOk(width, fill, hasFill)) {
		std::string t = s;
		if (kind <= 2) vm_inplace(t, name, hasFill ? std::initializer_list<V>{V::of(width), V::of(fill), V::of(false)} : std::initializer_list<V>{V::of(width), V::of(false)}, line, col);
		else vm_inplace(t, name, hasFill ? std::initializer_list<V>{V::of(width), V::of(fill)} : std::initializer_list<V>{V::of(width)}, line, col);
		return t;
	}
	char c = hasFill ? fill[0] : ' ';
	const int w = (int)std::max<i64>(width, 0); // a negative width pads nothing
	switch (kind) {
	case 0: case 4: return ::ljust(s, w, c);
	case 1: case 3: return ::rjust(s, w, c);
	default: return ::center(s, w, c);
	}
}
std::string &s_just(std::string &s, int kind, i64 width, const std::string &fill, bool hasFill, const char *name, int line, int col) {
	if (!justOk(width, fill, hasFill)) {
		if (kind <= 2) return hasFill ? vm_inplace(s, name, {V::of(width), V::of(fill)}, line, col) : vm_inplace(s, name, {V::of(width)}, line, col);
		return hasFill ? vm_inplace(s, name, {V::of(width), V::of(fill)}, line, col) : vm_inplace(s, name, {V::of(width)}, line, col);
	}
	s = s_just_c(s, kind, width, fill, hasFill, name, line, col);
	return s;
}
std::string &s_zfill(std::string &s, i64 n, const char *name, int line, int col) {
	if (n > 500000000) return vm_inplace(s, name, {V::of(n)}, line, col);
	size_t sign = (!s.empty() && (s[0] == '-' || s[0] == '+')) ? 1 : 0;
	if (n > (i64)s.size()) s.insert(sign, std::string((size_t)n - s.size(), '0'));
	return s;
}
std::string &s_repeat(std::string &s, i64 n, int line, int col) {
	if (n < 0 || (n > 0 && !s.empty() && (uint64_t)n > 500000000ULL / s.size())) return vm_inplace(s, "repeat", {V::of(n)}, line, col);
	std::string o = s, r;
	if (!o.empty()) { r.reserve(o.size() * (size_t)n); for (i64 i = 0; i < n; i++) r += o; }
	s = std::move(r);
	return s;
}
std::string &s_replace(std::string &s, const std::string &from, const std::string &to, int mode, const char *name, int line, int col) {
	if (from.empty()) return vm_inplace(s, name, {V::of(from), V::of(to)}, line, col);
	if (mode == 2) {
		size_t p = s.rfind(from);
		if (p != std::string::npos) s.replace(p, from.size(), to);
		return s;
	}
	std::string out;
	size_t at = 0;
	for (size_t p; (p = s.find(from, at)) != std::string::npos;) {
		out.append(s, at, p - at);
		out += to;
		at = p + from.size();
		if (mode == 1) break;
	}
	if (at == 0) return s; // nothing found
	out.append(s, at, std::string::npos);
	s = std::move(out);
	return s;
}
std::string &s_remove_prefix(std::string &s, const std::string &p) { if (s.rfind(p, 0) == 0) s = s.substr(p.size()); return s; }
std::string &s_remove_suffix(std::string &s, const std::string &p) { if (s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0) s.resize(s.size() - p.size()); return s; }


// ---- lists
I l_sum_i(const std::vector<i64> &v, int line, int col) {
	i64 t = 0;
	for (i64 x : v) if (__builtin_add_overflow(t, x, &t)) { V r = vof(v); return as_I(call_method(r, "sum", {}, line, col)); } // beyond 64 bits: the VM's BigInt
	return mk(t);
}
double l_average_i(const std::vector<i64> &v, int line, int col) {
	if (v.empty()) return 0.0;
	i64 t = 0;
	for (i64 x : v) if (__builtin_add_overflow(t, x, &t)) { V r = vof(v); return as_f(call_method(r, "average", {}, line, col)); }
	return (double)t / (double)v.size();
}
void l_unique_i(std::vector<i64> &v) {
	std::unordered_set<i64> seen;
	std::vector<i64> out;
	for (i64 x : v) if (seen.insert(x).second) out.push_back(x);
	v = std::move(out);
}

} // namespace sm
} // namespace ys
