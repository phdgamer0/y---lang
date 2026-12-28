// Hand-written C++17 version of apps/ledger/src/*.ymm: same text format, same reports, same query language, same CSV import, same bench.
// Differs:
//  * Regex: the patterns of the program are run by PCRE2 (the library underneath the runtime's Regex module; link with -lpcre2-8), compiled
//    once each. The month arithmetic of days.ymm (months, next_month) works on year/month numbers, not on texts re-read by a regex.
//  * Decimal units are an integer that is a plain int64 while it fits and a small own bigint (base 2^32) when it does not, so nothing
//    overflows or rounds in silence, as in the program (its `bigint`); powers of ten come from a cache.
//  * Calendar: Time.Date is replaced by the same civil-date arithmetic and the same messages; Csv, Json (indent 2), Hash.sha256 are own code
//    that writes what the runtime's modules write.
//  * The query is a tree of std::function closures, as in the program.
//  * `bench` prints its timings (stderr) as the program does; Random.Seed(seed) of the program has no effect on the output and is left out.
//  * An error of the program ("ledger: message", exit 1; "usage: ..." exit 2; check problems exit 3) has the same message; the messages of
//    an invalid regex of an import rule are PCRE2's own.
#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// ---------------------------------------------------------------- errors
struct Err { std::string msg; };
struct ValueError : Err {};
struct JournalError : Err {};
struct IOError : Err {};
struct QueryError : ValueError {};
struct Usage { std::string msg; };
static ValueError valueError(std::string m) { ValueError e; e.msg = std::move(m); return e; }
static Err plainError(std::string m) { Err e; e.msg = std::move(m); return e; }

// ---------------------------------------------------------------- strings
static bool isSp(char c) { return c == ' ' || (c >= 9 && c <= 13); }
static std::string trimmed(const std::string &s) {
	size_t b = 0, e = s.size();
	while (b < e && isSp(s[b])) b++;
	while (e > b && isSp(s[e - 1])) e--;
	return s.substr(b, e - b);
}
static std::string trimmedRight(const std::string &s) {
	size_t e = s.size();
	while (e > 0 && isSp(s[e - 1])) e--;
	return s.substr(0, e);
}
static std::string lowered(std::string s) { for (auto &c : s) if (c >= 'A' && c <= 'Z') c += 32; return s; }
static std::string padLeft(const std::string &s, size_t w) { return s.size() >= w ? s : std::string(w - s.size(), ' ') + s; }
static std::string padRight(const std::string &s, size_t w) { return s.size() >= w ? s : s + std::string(w - s.size(), ' '); }
static std::vector<std::string> splitOn(const std::string &s, const std::string &sep) {
	std::vector<std::string> v;
	size_t from = 0, at;
	while ((at = s.find(sep, from)) != std::string::npos) { v.push_back(s.substr(from, at - from)); from = at + sep.size(); }
	v.push_back(s.substr(from));
	return v;
}
static std::string joinWith(const std::vector<std::string> &v, const std::string &sep, size_t from = 0) {
	std::string r;
	for (size_t i = from; i < v.size(); i++) { if (i > from) r += sep; r += v[i]; }
	return r;
}
static std::string replacedAll(const std::string &s, const std::string &from, const std::string &to) {
	std::string r;
	size_t i = 0, at;
	while ((at = s.find(from, i)) != std::string::npos) { r += s.substr(i, at - i); r += to; i = at + from.size(); }
	return r + s.substr(i);
}
static bool allDigits(const std::string &s) {
	if (s.empty()) return false;
	for (char c : s) if (c < '0' || c > '9') return false;
	return true;
}
static bool isAlphaStr(const std::string &s) {
	if (s.empty()) return false;
	for (char c : s) if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) return false;
	return true;
}
static int64_t toInt(const std::string &text) { // int(): blanks around, sign, digits
	size_t a = 0, b = text.size();
	while (a < b && isSp(text[a])) a++;
	while (b > a && isSp(text[b - 1])) b--;
	size_t i = a;
	if (i < b && (text[i] == '+' || text[i] == '-')) i++;
	bool ok = i < b;
	for (size_t k = i; k < b; k++) if (text[k] < '0' || text[k] > '9') ok = false;
	errno = 0;
	long long v = ok ? std::strtoll(text.c_str() + a, nullptr, 10) : 0;
	if (!ok || errno) throw valueError("Invalid literal for int(): '" + text + "'");
	return v;
}
static std::string pad(int64_t n, int w) { char b[32]; std::snprintf(b, sizeof b, "%0*lld", w, (long long)n); return b; }

// ---------------------------------------------------------------- regex (PCRE2)
class Re {
	pcre2_code *code = nullptr;
	pcre2_match_data *md = nullptr;
	uint32_t groups = 0;

public:
	explicit Re(const std::string &pattern) {
		int err;
		PCRE2_SIZE off;
		code = pcre2_compile((PCRE2_SPTR)pattern.data(), pattern.size(), 0, &err, &off, nullptr);
		if (!code) {
			PCRE2_UCHAR buf[256];
			pcre2_get_error_message(err, buf, sizeof buf);
			throw plainError("Regex error: " + std::string((const char *)buf) + " (pattern '" + pattern + "')");
		}
		pcre2_jit_compile(code, PCRE2_JIT_COMPLETE);
		pcre2_pattern_info(code, PCRE2_INFO_CAPTURECOUNT, &groups);
		md = pcre2_match_data_create_from_pattern(code, nullptr);
	}
	Re(const Re &) = delete;
	~Re() { pcre2_match_data_free(md); pcre2_code_free(code); }
	// the groups of the first match (group 0 first; an unset group is ""), or an empty list
	std::vector<std::string> search(const std::string &s, size_t from = 0, uint32_t opts = 0, bool *emptyAtStart = nullptr, size_t *endOut = nullptr) {
		int rc = pcre2_match(code, (PCRE2_SPTR)s.data(), s.size(), from, opts, md, nullptr);
		if (rc < 0) return {};
		PCRE2_SIZE *ov = pcre2_get_ovector_pointer(md);
		std::vector<std::string> r;
		for (uint32_t g = 0; g <= groups; g++) r.push_back(ov[2 * g] == PCRE2_UNSET ? std::string() : s.substr(ov[2 * g], ov[2 * g + 1] - ov[2 * g]));
		if (endOut) *endOut = ov[1];
		if (emptyAtStart) *emptyAtStart = ov[0] == ov[1];
		return r;
	}
	bool matches(const std::string &s) { return pcre2_match(code, (PCRE2_SPTR)s.data(), s.size(), 0, 0, md, nullptr) >= 0; }
	bool found(const std::string &s) { return pcre2_match(code, (PCRE2_SPTR)s.data(), s.size(), 0, 0, md, nullptr) >= 0; }
	std::vector<std::vector<std::string>> findIter(const std::string &s) {
		std::vector<std::vector<std::string>> out;
		size_t pos = 0;
		uint32_t opts = 0;
		while (pos <= s.size()) {
			bool empty;
			size_t end;
			auto g = search(s, pos, opts, &empty, &end);
			if (g.empty()) break;
			out.push_back(std::move(g));
			opts = empty ? PCRE2_NOTEMPTY_ATSTART : 0;
			pos = end;
		}
		return out;
	}
};

// ---------------------------------------------------------------- bigint
struct Big {
	bool neg = false;
	std::vector<uint32_t> m; // little endian, no leading zeros
	void trim() { while (!m.empty() && !m.back()) m.pop_back(); if (m.empty()) neg = false; }
	static Big from(int64_t v) {
		Big b;
		uint64_t u = v < 0 ? 0 - (uint64_t)v : (uint64_t)v;
		b.neg = v < 0;
		while (u) { b.m.push_back((uint32_t)u); u >>= 32; }
		return b;
	}
	bool fits() const {
		if (m.size() > 2) return false;
		uint64_t u = 0;
		for (size_t i = m.size(); i-- > 0;) u = (u << 32) | m[i];
		return neg ? u <= (1ull << 63) : u < (1ull << 63);
	}
	int64_t toInt() const {
		uint64_t u = 0;
		for (size_t i = m.size(); i-- > 0;) u = (u << 32) | m[i];
		return neg ? (int64_t)(0 - u) : (int64_t)u;
	}
	size_t bits() const { return m.empty() ? 0 : m.size() * 32 - __builtin_clz(m.back()); }
};
static int cmpMag(const std::vector<uint32_t> &a, const std::vector<uint32_t> &b) {
	if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
	for (size_t i = a.size(); i-- > 0;) if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
	return 0;
}
static std::vector<uint32_t> addMag(const std::vector<uint32_t> &a, const std::vector<uint32_t> &b) {
	const auto &x = a.size() >= b.size() ? a : b; const auto &y = a.size() >= b.size() ? b : a;
	std::vector<uint32_t> r(x.size() + 1);
	uint64_t c = 0;
	for (size_t i = 0; i < x.size(); i++) { c += (uint64_t)x[i] + (i < y.size() ? y[i] : 0); r[i] = (uint32_t)c; c >>= 32; }
	r[x.size()] = (uint32_t)c;
	return r;
}
static std::vector<uint32_t> subMag(const std::vector<uint32_t> &a, const std::vector<uint32_t> &b) {
	std::vector<uint32_t> r(a.size());
	int64_t br = 0;
	for (size_t i = 0; i < a.size(); i++) {
		int64_t d = (int64_t)a[i] - (i < b.size() ? b[i] : 0) - br;
		br = d < 0; r[i] = (uint32_t)(d + (br ? (1ll << 32) : 0));
	}
	return r;
}
static Big bigAdd(const Big &a, const Big &b) {
	Big r;
	if (a.neg == b.neg) { r.m = addMag(a.m, b.m); r.neg = a.neg; }
	else {
		int c = cmpMag(a.m, b.m);
		if (c == 0) return r;
		if (c > 0) { r.m = subMag(a.m, b.m); r.neg = a.neg; } else { r.m = subMag(b.m, a.m); r.neg = b.neg; }
	}
	r.trim();
	return r;
}
static Big bigMul(const Big &a, const Big &b) {
	Big r;
	if (a.m.empty() || b.m.empty()) return r;
	r.m.assign(a.m.size() + b.m.size(), 0);
	for (size_t i = 0; i < a.m.size(); i++) {
		uint64_t c = 0, x = a.m[i];
		for (size_t j = 0; j < b.m.size(); j++) { c += x * b.m[j] + r.m[i + j]; r.m[i + j] = (uint32_t)c; c >>= 32; }
		r.m[i + b.m.size()] = (uint32_t)c;
	}
	r.neg = a.neg != b.neg;
	r.trim();
	return r;
}
static void divMag(const std::vector<uint32_t> &a, const std::vector<uint32_t> &b, std::vector<uint32_t> &q, std::vector<uint32_t> &r) {
	if (cmpMag(a, b) < 0) { q.clear(); r = a; return; }
	if (b.size() == 1) {
		q.assign(a.size(), 0);
		uint64_t rem = 0;
		for (size_t i = a.size(); i-- > 0;) { rem = (rem << 32) | a[i]; q[i] = (uint32_t)(rem / b[0]); rem %= b[0]; }
		r.clear(); if (rem) r.push_back((uint32_t)rem);
		while (!q.empty() && !q.back()) q.pop_back();
		return;
	}
	int s = __builtin_clz(b.back());
	size_t n = b.size(), mm = a.size() - n;
	std::vector<uint32_t> v(n), u(a.size() + 1);
	for (size_t i = n; i-- > 0;) v[i] = (b[i] << s) | (s && i ? (uint32_t)((uint64_t)b[i - 1] >> (32 - s)) : 0);
	u[a.size()] = s ? (uint32_t)((uint64_t)a.back() >> (32 - s)) : 0;
	for (size_t i = a.size(); i-- > 0;) u[i] = (a[i] << s) | (s && i ? (uint32_t)((uint64_t)a[i - 1] >> (32 - s)) : 0);
	q.assign(mm + 1, 0);
	for (size_t j = mm + 1; j-- > 0;) {
		uint64_t num = ((uint64_t)u[j + n] << 32) | u[j + n - 1];
		uint64_t qh = num / v[n - 1], rh = num % v[n - 1];
		while (qh >= (1ull << 32) || qh * v[n - 2] > ((rh << 32) | u[j + n - 2])) { qh--; rh += v[n - 1]; if (rh >= (1ull << 32)) break; }
		int64_t borrow = 0; uint64_t carry = 0;
		for (size_t i = 0; i < n; i++) {
			uint64_t p = qh * v[i] + carry; carry = p >> 32;
			int64_t t = (int64_t)u[i + j] - borrow - (int64_t)(uint32_t)p;
			u[i + j] = (uint32_t)t; borrow = t < 0;
		}
		int64_t t = (int64_t)u[j + n] - borrow - (int64_t)carry;
		u[j + n] = (uint32_t)t;
		if (t < 0) {
			qh--; uint64_t c = 0;
			for (size_t i = 0; i < n; i++) { c += (uint64_t)u[i + j] + v[i]; u[i + j] = (uint32_t)c; c >>= 32; }
			u[j + n] += (uint32_t)c;
		}
		q[j] = (uint32_t)qh;
	}
	r.assign(n, 0);
	for (size_t i = 0; i < n; i++) r[i] = (u[i] >> s) | (s ? (uint32_t)((uint64_t)u[i + 1] << (32 - s)) : 0);
	while (!q.empty() && !q.back()) q.pop_back();
	while (!r.empty() && !r.back()) r.pop_back();
}
static std::string bigStr(const Big &a) {
	if (a.m.empty()) return "0";
	std::vector<uint32_t> t = a.m;
	std::string out;
	while (!t.empty()) {
		uint64_t rem = 0;
		for (size_t i = t.size(); i-- > 0;) { rem = (rem << 32) | t[i]; t[i] = (uint32_t)(rem / 1000000000u); rem %= 1000000000u; }
		while (!t.empty() && !t.back()) t.pop_back();
		for (int k = 0; k < 9 && (rem || !t.empty()); k++) { out.push_back('0' + rem % 10); rem /= 10; }
	}
	if (a.neg) out.push_back('-');
	std::reverse(out.begin(), out.end());
	return out;
}
static double bigToDouble(const Big &a) {
	size_t L = a.bits();
	double d;
	if (L > 1024) d = INFINITY;
	else if (L <= 64) { uint64_t u = 0; for (size_t i = a.m.size(); i-- > 0;) u = (u << 32) | a.m[i]; d = (double)u; }
	else {
		size_t sh = L - 64; uint64_t top = 0; bool sticky = false;
		for (size_t bit = sh; bit < L; bit++) top |= (uint64_t)((a.m[bit / 32] >> (bit % 32)) & 1) << (bit - sh);
		for (size_t i = 0; i < sh / 32 && !sticky; i++) sticky = a.m[i] != 0;
		if (!sticky && sh % 32) sticky = (a.m[sh / 32] & ((1u << (sh % 32)) - 1)) != 0;
		if (sticky) top |= 1;
		d = std::ldexp((double)top, (int)sh);
	}
	return a.neg ? -d : d;
}

// an integer: int64 while it fits, the bigint above
struct BI {
	bool big = false;
	int64_t s = 0;
	Big b;
	BI() {}
	BI(int64_t v) : s(v) {}
	static BI of(Big x) { BI r; if (x.fits()) { r.s = x.toInt(); return r; } r.big = true; r.b = std::move(x); return r; }
	Big toBig() const { return big ? b : Big::from(s); }
	bool isZero() const { return !big && s == 0; }
	bool isNeg() const { return big ? b.neg : s < 0; }
};
static BI operator+(const BI &a, const BI &c) {
	int64_t r;
	if (!a.big && !c.big && !__builtin_add_overflow(a.s, c.s, &r)) return BI(r);
	return BI::of(bigAdd(a.toBig(), c.toBig()));
}
static BI operator-(const BI &a) {
	if (!a.big && a.s != INT64_MIN) return BI(-a.s);
	Big x = a.toBig(); if (!x.m.empty()) x.neg = !x.neg;
	return BI::of(std::move(x));
}
static BI operator-(const BI &a, const BI &c) {
	int64_t r;
	if (!a.big && !c.big && !__builtin_sub_overflow(a.s, c.s, &r)) return BI(r);
	return a + (-c);
}
static BI operator*(const BI &a, const BI &c) {
	int64_t r;
	if (!a.big && !c.big && !__builtin_mul_overflow(a.s, c.s, &r)) return BI(r);
	return BI::of(bigMul(a.toBig(), c.toBig()));
}
static int cmp(const BI &a, const BI &c) {
	if (!a.big && !c.big) return a.s < c.s ? -1 : a.s > c.s ? 1 : 0;
	Big x = a.toBig(), y = c.toBig();
	if (x.neg != y.neg) return x.neg ? -1 : 1;
	int m = cmpMag(x.m, y.m);
	return x.neg ? -m : m;
}
static BI magnitude(const BI &a) { return a.isNeg() ? -a : a; }
// a and c are not negative, c > 0
static void divmodPos(const BI &a, const BI &c, BI &q, BI &r) {
	if (!a.big && !c.big) { q = BI(a.s / c.s); r = BI(a.s % c.s); return; }
	Big x = a.toBig(), y = c.toBig(), qq, rr;
	divMag(x.m, y.m, qq.m, rr.m);
	q = BI::of(std::move(qq)); r = BI::of(std::move(rr));
}
static std::string str(const BI &a) { return a.big ? bigStr(a.b) : std::to_string(a.s); }
static BI fromDigits(const std::string &d) {
	if (d.size() <= 18) return BI(std::strtoll(d.c_str(), nullptr, 10));
	Big r;
	for (size_t i = 0; i < d.size(); i += 9) {
		size_t n = std::min<size_t>(9, d.size() - i);
		uint64_t chunk = std::stoull(d.substr(i, n)), mul = 1;
		for (size_t k = 0; k < n; k++) mul *= 10;
		uint64_t c = chunk;
		for (auto &w : r.m) { c += (uint64_t)w * mul; w = (uint32_t)c; c >>= 32; }
		if (c) r.m.push_back((uint32_t)c);
	}
	r.trim();
	return BI::of(std::move(r));
}
static double toDouble(const BI &a) { return a.big ? bigToDouble(a.b) : (double)a.s; }
static const BI &pow10(int64_t n) {
	static std::vector<BI> cache{BI(1)};
	while ((int64_t)cache.size() <= n) cache.push_back(cache.back() * BI(10));
	return cache[n];
}

// ---------------------------------------------------------------- decimal
struct Decimal {
	BI units;
	int64_t scale = 0;
	Decimal() {}
	Decimal(BI u, int64_t s = 0) : units(std::move(u)), scale(s) {}
	bool isZero() const { return units.isZero(); }
	bool isNegative() const { return units.isNeg(); }
	BI magnitude() const { return ::magnitude(units); }
	Decimal abs() const { return Decimal(magnitude(), scale); }
	// the same value with exactly `scale` digits; half goes to the even neighbour
	Decimal rounded(int64_t sc) const {
		if (sc >= scale) return Decimal(units * pow10(sc - scale), sc);
		const BI &step = pow10(scale - sc);
		BI mag = magnitude(), whole, rem;
		divmodPos(mag, step, whole, rem);
		BI twice = rem * BI(2);
		int c = cmp(twice, step);
		BI w2, w2r;
		divmodPos(whole, BI(2), w2, w2r);
		bool up = c > 0 || (c == 0 && cmp(w2r, BI(1)) == 0);
		BI r = up ? whole + BI(1) : whole;
		return Decimal(units.isNeg() ? -r : r, sc);
	}
	Decimal over(const Decimal &o, int64_t sc) const {
		if (o.isZero()) throw plainError("division of a decimal by zero");
		BI n = magnitude() * pow10(sc + 1 + o.scale);
		BI d = o.magnitude() * pow10(scale);
		BI qq, rr;
		divmodPos(n, d, qq, rr);
		BI q = qq * BI(10);
		if (!rr.isZero()) q = q + BI(1);
		bool negative = units.isNeg() != o.units.isNeg();
		return Decimal(negative ? -q : q, sc + 2).rounded(sc);
	}
	double toFloat() const { return toDouble(units) / toDouble(pow10(scale)); }
	int compare(const Decimal &o) const {
		int64_t sc = std::max(scale, o.scale);
		return cmp(units * pow10(sc - scale), o.units * pow10(sc - o.scale));
	}
	std::string text(bool grouped = false) const {
		std::string digits = str(magnitude());
		while ((int64_t)digits.size() <= scale) digits = "0" + digits;
		size_t cut = digits.size() - scale;
		std::string whole = digits.substr(0, cut);
		if (grouped) {
			std::string g;
			for (size_t i = 0; i < whole.size(); i++) { if (i && (whole.size() - i) % 3 == 0) g += ','; g += whole[i]; }
			whole = g;
		}
		return std::string(isNegative() ? "-" : "") + whole + (scale > 0 ? "." + digits.substr(cut) : "");
	}
};
static Decimal operator+(const Decimal &a, const Decimal &o) {
	int64_t sc = std::max(a.scale, o.scale);
	return Decimal(a.units * pow10(sc - a.scale) + o.units * pow10(sc - o.scale), sc);
}
static Decimal operator-(const Decimal &a) { return Decimal(-a.units, a.scale); }
static Decimal operator-(const Decimal &a, const Decimal &o) { return a + (-o); }
static Decimal operator*(const Decimal &a, const Decimal &o) { return Decimal(a.units * o.units, a.scale + o.scale); }
static Decimal zero() { return Decimal(BI(0)); }

// "1,234.50", "-3", ".5"
static Decimal parseDecimal(const std::string &text) {
	std::string s = replacedAll(text, ",", "");
	bool negative = !s.empty() && s[0] == '-';
	std::string body = negative || (!s.empty() && s[0] == '+') ? s.substr(1) : s;
	size_t dot = body.find('.');
	std::string whole = dot == std::string::npos ? body : body.substr(0, dot);
	std::string rest = dot == std::string::npos ? "" : body.substr(dot + 1);
	if ((whole + rest).empty() || !allDigits(whole + rest)) throw valueError("'" + text + "' is not a number");
	BI units = fromDigits(whole + rest);
	return Decimal(negative ? -units : units, (int64_t)rest.size());
}

// ---------------------------------------------------------------- money
struct Amount {
	Decimal n;
	std::string unit;
};
static std::string showAmount(const Decimal &n, const std::string &unit) {
	if (unit.empty()) return n.text(true);
	if (isAlphaStr(unit)) return n.text(true) + " " + unit;
	return std::string(n.isNegative() ? "-" : "") + unit + n.abs().text(true);
}
static std::string str(const Amount &a) { return showAmount(a.n, a.unit); }
struct Balance {
	std::map<std::string, Decimal> parts;
	Balance &add(const Amount &a) {
		auto it = parts.find(a.unit);
		if (it != parts.end()) it->second = it->second + a.n; else parts[a.unit] = a.n;
		return *this;
	}
	Balance &merge(const Balance &o) {
		std::map<std::string, Decimal> copy = o.parts; // `o` may be this
		for (auto &kv : copy) add(Amount{kv.second, kv.first});
		return *this;
	}
	std::vector<std::string> units() const {
		std::vector<std::string> u;
		for (auto &kv : parts) if (!kv.second.isZero()) u.push_back(kv.first);
		return u; // a map is sorted
	}
	std::vector<Amount> amounts() const {
		std::vector<Amount> r;
		for (auto &kv : parts) if (!kv.second.isZero()) r.push_back(Amount{kv.second, kv.first});
		return r;
	}
	Decimal of(const std::string &unit) const { auto it = parts.find(unit); return it == parts.end() ? zero() : it->second; }
	bool isZero() const { for (auto &kv : parts) if (!kv.second.isZero()) return false; return true; }
};
static Balance operator-(const Balance &b) { Balance r; for (auto &a : b.amounts()) r.add(Amount{-a.n, a.unit}); return r; }
static Balance operator+(const Balance &a, const Balance &o) { Balance r; r.merge(a).merge(o); return r; }
static std::string str(const Balance &b) {
	if (b.isZero()) return "0";
	std::string s;
	bool first = true;
	for (auto &a : b.amounts()) { if (!first) s += ", "; first = false; s += str(a); }
	return s;
}
static Amount parseAmount(const std::string &text) {
	static Re re("^([-+]?)([^\\s\\d.,;+-]*) *([-+]?)((?:\\d[\\d,]*)?\\.?\\d*) *([^\\s\\d.,;+-]*)$");
	auto m = re.search(trimmed(text));
	if (m.empty()) throw valueError("'" + text + "' is not an amount");
	const std::string &front = m[2], &back = m[5];
	if (!front.empty() && !back.empty()) throw valueError("'" + text + "' has two commodities");
	if (!m[1].empty() && !m[3].empty()) throw valueError("'" + text + "' has two signs");
	Decimal n = parseDecimal(m[4]);
	return Amount{m[1] + m[3] == "-" ? -n : n, front + back};
}

// ---------------------------------------------------------------- days
static bool isLeap(int64_t y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
static int64_t daysInMonth(int64_t y, int64_t m) { static const int d[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31}; return m == 2 && isLeap(y) ? 29 : d[m - 1]; }
static int64_t floorDiv(int64_t a, int64_t b) { int64_t q = a / b; return (a % b && ((a < 0) != (b < 0))) ? q - 1 : q; }
static int64_t daysFromCivil(int64_t y, int64_t m, int64_t d) {
	if (m <= 2) y -= 1;
	int64_t era = floorDiv(y, 400), yoe = y - era * 400;
	int64_t mp = m > 2 ? m - 3 : m + 9;
	int64_t doy = (153 * mp + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + doe - 719468;
}
static void civilFromDays(int64_t z, int64_t &y, int64_t &m, int64_t &d) {
	z += 719468;
	int64_t era = floorDiv(z, 146097), doe = z - era * 146097;
	int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	y = yoe + era * 400;
	int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
	d = doy - (153 * mp + 2) / 5 + 1;
	m = mp < 10 ? mp + 3 : mp - 9;
	if (m <= 2) y += 1;
}
static int64_t dateToDays(int64_t y, int64_t m, int64_t d) { // Time.Date(y, m, d).to_days()
	if (m < 1 || m > 12) throw valueError("Date: month must be 1..12, got " + std::to_string(m));
	if (d < 1 || d > daysInMonth(y, m)) throw valueError("Date: day " + std::to_string(d) + " is not in " + pad(y, 4) + "-" + pad(m, 2));
	return daysFromCivil(y, m, d);
}
static std::string showDay(int64_t day) {
	int64_t y, m, d;
	civilFromDays(day, y, m, d);
	return pad(y, 4) + "-" + pad(m, 2) + "-" + pad(d, 2);
}
static std::string monthOf(int64_t day) { return showDay(day).substr(0, 7); }
static int64_t parseDay(const std::string &text, int64_t baseYear = 0) {
	static Re re("^(?:(\\d{4})[-/.])?(\\d{1,2})[-/.](\\d{1,2})$");
	auto m = re.search(text);
	if (m.empty() || (m[1].empty() && baseYear == 0)) throw valueError("'" + text + "' is not a day (2026-01-31)");
	int64_t y = m[1].empty() ? baseYear : toInt(m[1]);
	try { return dateToDays(y, toInt(m[2]), toInt(m[3])); }
	catch (ValueError &e) { throw valueError("'" + text + "' is not a day: " + e.msg); }
}
// "2026", "2026-02", "2026-02-10": the first day and the day after the last
static std::pair<int64_t, int64_t> parseSpan(const std::string &text) {
	static Re four("^\\d{4}$"), ym("^(\\d{4})[-/](\\d{1,2})$");
	if (four.matches(text)) return {dateToDays(toInt(text), 1, 1), dateToDays(toInt(text) + 1, 1, 1)};
	auto m = ym.search(text);
	if (!m.empty()) {
		int64_t y = toInt(m[1]), mo = toInt(m[2]);
		int64_t first = dateToDays(y, mo, 1);
		int64_t total = y * 12 + (mo - 1) + 1, ny = floorDiv(total, 12), nm = total - ny * 12 + 1; // plus_months(1)
		return {first, dateToDays(ny, nm, 1)};
	}
	int64_t d = parseDay(text);
	return {d, d + 1};
}
static std::vector<std::string> months(int64_t first, int64_t last) {
	std::vector<std::string> out;
	std::string m = monthOf(first);
	const std::string stop = monthOf(last);
	while (m <= stop) {
		out.push_back(m);
		auto sp = parseSpan(m);
		m = monthOf(sp.second);
	}
	return out;
}

// ---------------------------------------------------------------- table
enum Align { LEFT = 0, RIGHT = 1 };
struct Column { std::string name; int align = LEFT; };
static std::string jstr(const std::string &s) {
	std::string r = "\"";
	for (unsigned char c : s) {
		if (c == '"') r += "\\\"";
		else if (c == '\\') r += "\\\\";
		else if (c == '\n') r += "\\n";
		else if (c == '\r') r += "\\r";
		else if (c == '\t') r += "\\t";
		else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); r += b; }
		else r += (char)c;
	}
	return r + "\"";
}
static std::string csvField(const std::string &f) {
	if (f.find_first_of("\"\r\n,") == std::string::npos) return f;
	std::string r = "\"";
	for (char ch : f) { if (ch == '"') r += '"'; r += ch; }
	return r + "\"";
}
static std::string escaped(const std::string &s) { return replacedAll(replacedAll(replacedAll(replacedAll(s, "&", "&amp;"), "<", "&lt;"), ">", "&gt;"), "\"", "&quot;"); }
struct Table {
	std::vector<Column> columns;
	std::vector<std::vector<std::string>> rows;
	std::set<size_t> lines; // a rule before these rows
	explicit Table(std::vector<Column> c) : columns(std::move(c)) {}
	Table &add(std::vector<std::string> cells) {
		if (cells.size() != columns.size()) throw valueError(std::to_string(cells.size()) + " cells for " + std::to_string(columns.size()) + " columns");
		rows.push_back(std::move(cells));
		return *this;
	}
	Table &rule() { lines.insert(rows.size()); return *this; }
	std::string render(const std::string &how) const {
		if (how == "text") return text();
		if (how == "csv") {
			std::string out;
			auto emit = [&](const std::vector<std::string> &f) {
				if (f.size() == 1 && f[0].empty()) out += "\"\"";
				for (size_t i = 0; i < f.size(); i++) out += (i ? "," : "") + csvField(f[i]);
				out += '\n';
			};
			std::vector<std::string> head;
			for (auto &c : columns) head.push_back(c.name);
			emit(head);
			for (auto &r : rows) emit(r);
			return trimmedRight(out);
		}
		if (how == "json") return json();
		if (how == "html") return html();
		throw valueError("unknown format '" + how + "': text, csv, json or html");
	}
	std::string line(const std::vector<std::string> &cells, const std::vector<size_t> &widths) const {
		std::string out;
		for (size_t i = 0; i < cells.size(); i++) {
			if (i) out += "  ";
			out += columns[i].align == RIGHT ? padLeft(cells[i], widths[i]) : padRight(cells[i], widths[i]);
		}
		return trimmedRight(out);
	}
	std::string text() const {
		std::vector<size_t> widths;
		for (size_t i = 0; i < columns.size(); i++) {
			size_t w = columns[i].name.size();
			for (auto &r : rows) w = std::max(w, r[i].size());
			widths.push_back(w);
		}
		std::string rule;
		for (size_t i = 0; i < widths.size(); i++) { if (i) rule += "  "; rule += std::string(widths[i], '-'); }
		std::vector<std::string> head;
		for (auto &c : columns) head.push_back(c.name);
		std::string out = line(head, widths) + "\n" + rule;
		for (size_t i = 0; i < rows.size(); i++) {
			if (lines.count(i)) out += "\n" + rule;
			out += "\n" + line(rows[i], widths);
		}
		return out;
	}
	std::string json() const {
		if (rows.empty()) return "[]";
		std::string out = "[";
		for (size_t r = 0; r < rows.size(); r++) {
			// a dict comprehension: a repeated column name keeps its first place and takes the last value
			std::vector<std::pair<std::string, std::string>> rec;
			for (size_t i = 0; i < columns.size(); i++) {
				bool found = false;
				for (auto &kv : rec) if (kv.first == columns[i].name) { kv.second = rows[r][i]; found = true; }
				if (!found) rec.push_back({columns[i].name, rows[r][i]});
			}
			out += r ? ",\n  {" : "\n  {";
			for (size_t i = 0; i < rec.size(); i++) out += (i ? ",\n    " : "\n    ") + jstr(rec[i].first) + ": " + jstr(rec[i].second);
			out += "\n  }";
		}
		return out + "\n]";
	}
	std::string html() const {
		std::string head;
		for (auto &c : columns) head += "<th>" + escaped(c.name) + "</th>";
		std::string body;
		for (size_t r = 0; r < rows.size(); r++) {
			if (r) body += "\n";
			body += "<tr>";
			for (size_t i = 0; i < rows[r].size(); i++) body += std::string("<td class=\"") + (columns[i].align == RIGHT ? "r" : "l") + "\">" + escaped(rows[r][i]) + "</td>";
			body += "</tr>";
		}
		return "<table>\n<tr>" + head + "</tr>\n" + body + "\n</table>";
	}
};

// ---------------------------------------------------------------- journal
struct Place {
	std::string file;
	int64_t line;
	std::string str() const { return file + ":" + std::to_string(line); }
};
static JournalError journalError(const Place &p, const std::string &what) { JournalError e; e.msg = p.str() + ": " + what; return e; }
struct Posting {
	std::string account;
	bool hasAmount = false, hasCost = false, hasExpected = false;
	Amount amount, cost, expected;
	std::string note;
	Place place;
	Posting(std::string a, Place p) : account(std::move(a)), place(std::move(p)) {}
	const Amount &value() const {
		if (hasAmount) return amount;
		throw journalError(place, "the amount is missing");
	}
	const Amount &weight() const { return hasCost ? cost : value(); }
};
typedef std::shared_ptr<Posting> PostingP;
struct Entry {
	int64_t day;
	std::string state, code, payee;
	Place place;
	std::vector<PostingP> postings;
	std::vector<std::pair<std::string, std::string>> tags; // a dict: insertion order, a repeated key keeps its place
	std::string *tag(const std::string &k) { for (auto &kv : tags) if (kv.first == k) return &kv.second; return nullptr; }
	void setTag(const std::string &k, const std::string &v) { if (auto *t = tag(k)) *t = v; else tags.push_back({k, v}); }
	// fills the one posting without an amount; an entry that does not add up is an error
	void settle() {
		Balance sum;
		Posting *open = nullptr;
		for (auto &p : postings) {
			if (!p->hasAmount) {
				if (open) throw journalError(p->place, "two postings without an amount");
				open = p.get();
			} else sum.add(p->weight());
		}
		if (postings.empty()) throw journalError(place, "an entry without postings");
		if (open) {
			std::vector<Amount> rest = (-sum).amounts();
			if (rest.empty()) throw journalError(open->place, "nothing is left for the posting without an amount");
			open->amount = rest[0];
			open->hasAmount = true;
			std::string acct = open->account;
			Place pl = open->place;
			for (size_t i = 1; i < rest.size(); i++) {
				auto np = std::make_shared<Posting>(acct, pl);
				np->amount = rest[i];
				np->hasAmount = true;
				postings.push_back(np);
			}
		} else if (!sum.isZero()) throw journalError(place, "the entry does not add up: " + str(sum) + " too much");
	}
};
typedef std::shared_ptr<Entry> EntryP;
struct Price { int64_t day; std::string unit; Amount each; };
struct Journal {
	std::vector<EntryP> entries;
	std::vector<Price> prices;
	std::map<std::string, Balance> budget; // per month
	std::set<std::string> declared;
	std::unordered_map<std::string, int64_t> places; // the most digits seen for a commodity
	void see(const Amount &a) { auto &p = places[a.unit]; p = std::max(p, a.n.scale); }
	int64_t placesOf(const std::string &u, int64_t dflt) const { auto it = places.find(u); return it == places.end() ? dflt : it->second; }
	// the amount with the digits this commodity is written with
	Amount tidy(const Amount &a) const { return Amount{a.n.rounded(placesOf(a.unit, 2)), a.unit}; }
	Balance tidyAll(const Balance &b) const { Balance r; for (auto &a : b.amounts()) r.add(tidy(a)); return r; }
	std::vector<std::string> accounts() const {
		std::set<std::string> seen;
		for (auto &e : entries) for (auto &p : e->postings) seen.insert(p->account);
		return {seen.begin(), seen.end()};
	}
	void finish() { std::stable_sort(entries.begin(), entries.end(), [](const EntryP &a, const EntryP &b) { return a->day < b->day; }); }
	// the price of one `unit` in `into` on a day: the last one before or on it, also through the reverse price
	bool rate(const std::string &unit, const std::string &into, int64_t day, Decimal &out) const {
		const Price *best = nullptr, *turned = nullptr;
		for (auto &p : prices) {
			if (p.day > day) continue;
			if (p.unit == unit && p.each.unit == into) { if (!best || p.day >= best->day) best = &p; }
			else if (p.unit == into && p.each.unit == unit) { if (!turned || p.day >= turned->day) turned = &p; }
		}
		if (best) { out = best->each.n; return true; }
		if (turned) { out = Decimal(BI(1)).over(turned->each.n, 8); return true; }
		return false;
	}
	Balance convert(const Balance &b, const std::string &into, int64_t day) const {
		Balance r;
		for (auto &a : b.amounts()) {
			Decimal rate;
			bool has = a.unit != into && this->rate(a.unit, into, day, rate);
			if (!has) r.add(a); else r.add(Amount{a.n * rate, into});
		}
		return tidyAll(r);
	}
};

// ---------------------------------------------------------------- reader
static std::string readFileText(const std::string &path) {
	std::ifstream f(path, std::ios::binary);
	if (!f) { IOError e; e.msg = "Cannot find or open file: " + path; throw e; }
	return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}
static std::string beside(const std::string &file, const std::string &other) {
	size_t cut = file.rfind('/');
	return cut == std::string::npos || (!other.empty() && other[0] == '/') ? other : file.substr(0, cut + 1) + other;
}
static void tagsOf(const std::string &note, Entry &entry) {
	static Re re("([\\w-]+):([^,]*)");
	for (auto &m : re.findIter(note)) entry.setTag(m[1], trimmed(m[2]));
}
class Reader {
public:
	Journal journal;
	std::map<std::string, std::string> aliases;
	std::vector<std::string> openFiles;
	int64_t year = 0;

	Reader &readFile(const std::string &path) {
		if (std::find(openFiles.begin(), openFiles.end(), path) != openFiles.end()) throw valueError(path + " includes itself");
		std::string text = readFileText(path);
		openFiles.push_back(path);
		read(text, path);
		openFiles.pop_back();
		return *this;
	}
	void read(const std::string &text, const std::string &name) {
		EntryP entry;
		int64_t i = 0;
		size_t from = 0;
		for (;;) {
			size_t at = text.find('\n', from);
			std::string raw = text.substr(from, at == std::string::npos ? std::string::npos : at - from);
			Place place{name, ++i};
			std::string line = raw;
			if (line.find('\t') != std::string::npos) line = replacedAll(line, "\t", "    ");
			line = trimmedRight(line);
			if (line.empty()) { close(entry); entry.reset(); }
			else if (line[0] == ';' || line[0] == '#') {}
			else if (line[0] == ' ') {
				if (!entry) throw journalError(place, "a posting outside an entry");
				try { body(*entry, trimmed(line), place); } catch (ValueError &e) { throw journalError(place, e.msg); }
			} else {
				close(entry);
				entry.reset();
				try { entry = head(line, place); } catch (ValueError &e) { throw journalError(place, e.msg); }
			}
			if (at == std::string::npos) break;
			from = at + 1;
		}
		close(entry);
	}
	Journal &done() { journal.finish(); return journal; }

private:
	void close(const EntryP &entry) {
		if (entry) { entry->settle(); journal.entries.push_back(entry); }
	}
	std::string nameOf(const std::string &word) const { auto it = aliases.find(word); return it == aliases.end() ? word : it->second; }
	Amount amount(const std::string &text) {
		Amount a = parseAmount(text);
		journal.see(a);
		return a;
	}
	// a line in the first column: a directive (no entry) or the head of an entry
	EntryP head(const std::string &line, const Place &place) {
		size_t cut = line.find(' ');
		std::string word = cut == std::string::npos ? line : line.substr(0, cut);
		std::string rest = cut == std::string::npos ? "" : trimmed(line.substr(cut + 1));
		if (word == "account") { journal.declared.insert(rest); return nullptr; }
		if (word == "year") { year = toInt(rest); return nullptr; }
		if (word == "include") { readFile(beside(place.file, rest)); return nullptr; }
		if (word == "alias") {
			static Re re("^(\\S+) *= *(.+)$");
			auto m = re.search(rest);
			if (m.empty()) throw valueError("alias NAME = ACCOUNT");
			aliases[m[1]] = m[2];
			return nullptr;
		}
		if (word == "price") {
			std::vector<std::string> w = splitOn(rest, " ");
			if (w.size() < 3) throw valueError("price DAY COMMODITY AMOUNT");
			int64_t day = parseDay(w[0], year);
			Amount a = parseAmount(joinWith(w, " ", 2));
			journal.prices.push_back(Price{day, w[1], a});
			return nullptr;
		}
		if (word == "budget") {
			static Re re("^(.+?)  *(\\S+(?: [A-Za-z]+)?)$");
			auto m = re.search(rest);
			if (m.empty()) throw valueError("budget ACCOUNT AMOUNT");
			std::string account = nameOf(m[1]);
			journal.budget[account].add(amount(m[2]));
			return nullptr;
		}
		if (!(word[0] >= '0' && word[0] <= '9')) throw valueError("unknown directive '" + word + "'");
		static Re re("^(?:([!*]) *)?(?:\\(([^)]*)\\) *)?([^;]*)(?:;(.*))?$");
		auto m = re.search(rest);
		auto entry = std::make_shared<Entry>();
		entry->day = parseDay(word, year);
		entry->state = m[1]; entry->code = m[2]; entry->payee = trimmed(m[3]); entry->place = place;
		tagsOf(m[4], *entry);
		return entry;
	}
	void body(Entry &entry, const std::string &text, const Place &place) {
		size_t semi = text.find(';');
		std::string note = semi == std::string::npos ? "" : trimmed(text.substr(semi + 1));
		std::string main = semi == std::string::npos ? text : trimmed(text.substr(0, semi));
		if (main.empty()) { tagsOf(note, entry); return; }
		// two spaces end the name of the account
		static Re re("^(.+?)(?: {2,}(.*))?$");
		auto m = re.search(main);
		auto p = std::make_shared<Posting>(nameOf(m[1]), place);
		p->note = note;
		std::string rest = m[2];
		size_t eq = rest.find('=');
		if (eq != std::string::npos) {
			p->expected = amount(rest.substr(eq + 1));
			p->hasExpected = true;
			rest = trimmed(rest.substr(0, eq));
		}
		size_t at = rest.find('@');
		if (at != std::string::npos) {
			bool total = rest.compare(at, 2, "@@") == 0;
			Amount price = amount(rest.substr(at + (total ? 2 : 1)));
			Amount a = amount(rest.substr(0, at));
			p->amount = a;
			p->hasAmount = true;
			p->cost = total ? (a.n.isNegative() ? Amount{-price.n, price.unit} : price) : Amount{price.n * a.n, price.unit};
			p->hasCost = true;
		} else if (!rest.empty()) { p->amount = amount(rest); p->hasAmount = true; }
		entry.postings.push_back(p);
	}
};
static Journal readJournal(Reader &r, const std::string &path) { r.readFile(path); return r.done(); }

// ---------------------------------------------------------------- query
typedef std::function<bool(const Entry &, const Posting &)> Test;
struct Word { std::string text; int64_t at; };
static QueryError queryError(const std::string &what, int64_t at) { QueryError e; e.msg = "query, column " + std::to_string(at + 1) + ": " + what; return e; }
static std::vector<Word> splitQuery(const std::string &text) {
	std::vector<Word> out;
	size_t i = 0;
	while (i < text.size()) {
		if (text[i] == ' ') { i++; continue; }
		size_t start = i;
		if (text[i] == '(' || text[i] == ')') i++;
		else {
			bool quoted = false;
			while (i < text.size() && (quoted || (text[i] != ' ' && text[i] != '(' && text[i] != ')'))) {
				if (text[i] == '"') quoted = !quoted;
				i++;
			}
			if (quoted) throw queryError("a \" is not closed", start);
		}
		out.push_back(Word{replacedAll(text.substr(start, i - start), "\"", ""), (int64_t)start});
	}
	return out;
}
static bool holds(const std::string &text, const std::string &part) { return lowered(text).find(lowered(part)) != std::string::npos; }
static bool compared(const std::string &op, int c) {
	if (op == "<") return c < 0;
	if (op == "<=") return c <= 0;
	if (op == ">") return c > 0;
	if (op == ">=") return c >= 0;
	return c == 0;
}
static Test amountTest(const std::string &op, const std::string &text, int64_t at) {
	Decimal limit = parseDecimal("0");
	try { limit = parseDecimal(text); } catch (ValueError &e) { throw queryError(e.msg, at); }
	return [op, limit](const Entry &, const Posting &p) { return compared(op, p.value().n.compare(limit)); };
}
static Test dateTest(const std::string &op, const std::string &text, int64_t at) {
	int64_t first = 0, stop = 0;
	try { auto sp = parseSpan(text); first = sp.first; stop = sp.second; } catch (ValueError &e) { throw queryError(e.msg, at); }
	// `date>2026-01` starts after January, `date<=2026-01` ends with it
	return [op, first, stop](const Entry &e, const Posting &) { return compared(op, e.day < first ? -1 : e.day >= stop ? 1 : 0); };
}
static Test term(const Word &w) {
	static Re re("^(amt|date)(<=|>=|<|>|=)(.+)$");
	auto m = re.search(w.text);
	if (!m.empty() && m[1] == "amt") return amountTest(m[2], m[3], w.at);
	if (!m.empty()) return dateTest(m[2], m[3], w.at);
	size_t cut = w.text.find(':');
	std::string key = cut == std::string::npos ? "" : w.text.substr(0, cut);
	std::string rest = cut == std::string::npos ? w.text : w.text.substr(cut + 1);
	if (key == "acct") return [rest](const Entry &, const Posting &p) { return holds(p.account, rest); };
	if (key == "payee") return [rest](const Entry &e, const Posting &) { return holds(e.payee, rest); };
	if (key == "note") return [rest](const Entry &, const Posting &p) { return holds(p.note, rest); };
	if (key == "code") return [rest](const Entry &e, const Posting &) { return e.code == rest; };
	if (key == "cur") return [rest](const Entry &, const Posting &p) { return p.value().unit == rest; };
	if (key == "date") return dateTest("=", rest, w.at);
	if (key == "is") {
		std::string wanted = rest == "cleared" ? "*" : rest == "pending" ? "!" : "";
		return [wanted](const Entry &e, const Posting &) { return e.state == wanted; };
	}
	if (key == "tag") {
		size_t eq = rest.find('=');
		std::string name = eq == std::string::npos ? rest : rest.substr(0, eq);
		std::string value = eq == std::string::npos ? "" : rest.substr(eq + 1);
		bool noValue = eq == std::string::npos;
		return [name, value, noValue](const Entry &e, const Posting &) {
			for (auto &kv : e.tags) if (kv.first == name) return noValue || kv.second == value;
			return false;
		};
	}
	std::string all = w.text;
	return [all](const Entry &, const Posting &p) { return holds(p.account, all); };
}
class Query {
public:
	explicit Query(const std::string &t) : text(t) {
		words = splitQuery(t);
		test = [](const Entry &, const Posting &) { return true; };
		if (!words.empty()) {
			test = anyOf();
			if (at < words.size()) throw queryError("'" + words[at].text + "' is not expected here", words[at].at);
		}
	}
	bool takes(const Entry &e, const Posting &p) const { return test(e, p); }

private:
	std::string text;
	std::vector<Word> words;
	size_t at = 0;
	Test test;
	bool nextIs(const char *word) {
		if (at < words.size() && lowered(words[at].text) == word) { at++; return true; }
		return false;
	}
	Test anyOf() {
		Test left = allOf();
		while (nextIs("or")) {
			Test a = left, b = allOf();
			left = [a, b](const Entry &e, const Posting &p) { return a(e, p) || b(e, p); };
		}
		return left;
	}
	Test allOf() {
		Test left = one();
		while (at < words.size() && words[at].text != ")" && lowered(words[at].text) != "or") {
			nextIs("and");
			Test a = left, b = one();
			left = [a, b](const Entry &e, const Posting &p) { return a(e, p) && b(e, p); };
		}
		return left;
	}
	Test one() {
		if (at >= words.size()) throw queryError("something is missing at the end", (int64_t)text.size());
		if (nextIs("not")) {
			Test a = one();
			return [a](const Entry &e, const Posting &p) { return !a(e, p); };
		}
		const Word w = words[at];
		at++;
		if (w.text == "(") {
			Test inner = anyOf();
			if (!nextIs(")")) throw queryError("a ) is missing", w.at);
			return inner;
		}
		if (w.text == ")") throw queryError("nothing between the parentheses", w.at);
		return term(w);
	}
};

// ---------------------------------------------------------------- reports
struct Options {
	std::string into, format = "text", query;
	int64_t depth = 99;
	bool flat = false, empty = false;
};
static bool within(const std::string &account, const std::string &parent) { return account == parent || account.compare(0, parent.size() + 1, parent + ":") == 0; }
static int64_t lastDay(const Journal &j) { return j.entries.empty() ? 0 : j.entries.back()->day; }
static std::string valueText(const Journal &j, const Balance &b, const Options &o, int64_t day) { return str(o.into.empty() ? j.tidyAll(b) : j.convert(b, o.into, day)); }
static void row(Table &t, const std::string &value, const std::string &name, const Balance &b, const Options &o) { if (o.empty || !b.isZero()) t.add({value, name}); }
static std::string cut(const std::string &s, size_t n) { return s.size() <= n ? s : s.substr(0, n - 2) + ".."; }
static Decimal total(const std::vector<Decimal> &ns) { Decimal t = zero(); for (auto &n : ns) t = t + n; return t; }
static std::string plain(const Decimal &n) { return n.isZero() ? "." : n.rounded(2).text(true); }

// a tree of accounts; `V` is what is added up in it
struct Node {
	std::string name;
	Balance own, total;
	std::vector<std::unique_ptr<Node>> kids;
	Node *kid(const std::string &n) { for (auto &k : kids) if (k->name == n) return k.get(); return nullptr; }
};
static void walkTree(const Node &n, int64_t depth, const std::function<void(const Node &, int64_t)> &visit) {
	std::vector<const Node *> ks;
	for (auto &k : n.kids) ks.push_back(k.get());
	std::stable_sort(ks.begin(), ks.end(), [](const Node *a, const Node *b) { return a->name < b->name; });
	for (const Node *k : ks) { visit(*k, depth); walkTree(*k, depth + 1, visit); }
}
static Table balanceReport(const Journal &j, const Options &o) {
	Query q(o.query);
	std::vector<std::pair<std::string, Balance>> sums; // a dict in insertion order
	std::unordered_map<std::string, size_t> where;
	Balance all;
	for (auto &e : j.entries)
		for (auto &p : e->postings) {
			if (!q.takes(*e, *p)) continue;
			auto it = where.find(p->account);
			if (it == where.end()) { it = where.emplace(p->account, sums.size()).first; sums.push_back({p->account, Balance()}); }
			sums[it->second].second.add(p->value());
			all.add(p->value());
		}
	int64_t last = lastDay(j);
	Table table({{"Balance", RIGHT}, {"Account", LEFT}});
	if (o.flat) {
		std::vector<size_t> order(sums.size());
		for (size_t i = 0; i < order.size(); i++) order[i] = i;
		std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return sums[a].first < sums[b].first; });
		for (size_t i : order) row(table, valueText(j, sums[i].second, o, last), sums[i].first, sums[i].second, o);
	} else {
		Node root;
		for (auto &kv : sums) {
			Node *at = &root;
			for (auto &name : splitOn(kv.first, ":")) {
				Node *next = at->kid(name);
				if (!next) { at->kids.push_back(std::make_unique<Node>()); next = at->kids.back().get(); next->name = name; }
				next->total = next->total + kv.second;
				at = next;
			}
			at->own = kv.second;
		}
		walkTree(root, 0, [&](const Node &n, int64_t depth) {
			if (depth < o.depth) row(table, valueText(j, n.total, o, last), std::string(2 * depth, ' ') + n.name, n.total, o);
		});
	}
	table.rule();
	return table.add({valueText(j, all, o, last), ""});
}
static Table registerReport(const Journal &j, const Options &o) {
	Query q(o.query);
	Balance run;
	Table table({{"Date", LEFT}, {"Payee", LEFT}, {"Account", LEFT}, {"Amount", RIGHT}, {"Total", RIGHT}});
	for (auto &e : j.entries) {
		bool first = true;
		for (auto &p : e->postings) {
			if (!q.takes(*e, *p)) continue;
			Balance part;
			part.add(p->value());
			Balance value = o.into.empty() ? j.tidyAll(part) : j.convert(part, o.into, e->day);
			run.merge(value);
			table.add({first ? showDay(e->day) : "", first ? cut(e->payee, 24) : "", cut(p->account, 28), str(value), str(run)});
			first = false;
		}
	}
	return table;
}
static std::string mainUnit(const Journal &j) {
	std::vector<std::pair<std::string, int64_t>> counts; // insertion order
	for (auto &e : j.entries)
		for (auto &p : e->postings) {
			const std::string &u = p->value().unit;
			bool found = false;
			for (auto &kv : counts) if (kv.first == u) { kv.second++; found = true; break; }
			if (!found) counts.push_back({u, 1});
		}
	std::string best;
	auto countOf = [&](const std::string &u) { for (auto &kv : counts) if (kv.first == u) return kv.second; return (int64_t)0; };
	for (auto &kv : counts) if (best.empty() || kv.second > countOf(best) || (kv.second == countOf(best) && kv.first < best)) best = kv.first;
	return best;
}
// one row for each account, one column for each month; `into` or the commodity used most
static Table monthlyReport(const Journal &j, const Options &o) {
	Query q(o.query);
	if (j.entries.empty()) return Table({{"Account", LEFT}});
	std::string unit = o.into.empty() ? mainUnit(j) : o.into;
	std::vector<std::string> names = months(j.entries[0]->day, lastDay(j));
	std::map<std::string, std::map<std::string, Decimal>> cells;
	for (auto &e : j.entries)
		for (auto &p : e->postings) {
			if (!q.takes(*e, *p)) continue;
			Balance one;
			one.add(p->value());
			Decimal n = j.convert(one, unit, e->day).of(unit);
			std::string month = monthOf(e->day);
			auto &cell = cells[p->account];
			auto it = cell.find(month);
			if (it == cell.end()) cell[month] = zero() + n; else it->second = it->second + n;
		}
	std::vector<Column> cols{{"Account", LEFT}};
	for (auto &m : names) cols.push_back({m, RIGHT});
	cols.push_back({"Total", RIGHT});
	Table table(cols);
	std::vector<Decimal> sums(names.size(), zero());
	for (auto &kv : cells) {
		std::vector<Decimal> r;
		for (auto &m : names) { auto it = kv.second.find(m); r.push_back(it == kv.second.end() ? zero() : it->second); }
		for (size_t i = 0; i < r.size(); i++) sums[i] = sums[i] + r[i];
		std::vector<std::string> cellsText{kv.first};
		for (auto &n : r) cellsText.push_back(plain(n));
		cellsText.push_back(plain(total(r)));
		table.add(cellsText);
	}
	table.rule();
	std::vector<std::string> last{unit};
	for (auto &n : sums) last.push_back(plain(n));
	last.push_back(plain(total(sums)));
	return table.add(last);
}
static Table budgetReport(const Journal &j, const std::string &month) {
	auto sp = parseSpan(month);
	int64_t first = sp.first, stop = sp.second;
	Table table({{"Account", LEFT}, {"Budget", RIGHT}, {"Spent", RIGHT}, {"Left", RIGHT}, {"Used", RIGHT}, {"", LEFT}});
	for (auto &kv : j.budget) {
		for (auto &planned : kv.second.amounts()) {
			Decimal spent = zero();
			for (auto &e : j.entries) {
				if (e->day < first || e->day >= stop) continue;
				for (auto &p : e->postings)
					if (within(p->account, kv.first)) {
						Balance one;
						one.add(p->value());
						spent = spent + j.convert(one, planned.unit, e->day).of(planned.unit);
					}
			}
			Decimal left = planned.n - spent;
			int64_t used = !planned.n.isZero() ? (int64_t)std::round((spent.toFloat() / planned.n.toFloat()) * 100.0) : 0;
			int64_t bars = std::min(floorDiv(used, 10), (int64_t)10);
			table.add({kv.first, showAmount(planned.n, planned.unit), showAmount(spent, planned.unit), showAmount(left, planned.unit), std::to_string(used) + "%",
					   left.isNegative() ? "over" : std::string(bars > 0 ? bars : 0, '#')});
		}
	}
	return table;
}
// what is owned at the end of every month
static Table worthReport(const Journal &j, const Options &o) {
	std::string unit = o.into.empty() ? mainUnit(j) : o.into;
	Table table({{"Month", LEFT}, {"Assets", RIGHT}, {"Liabilities", RIGHT}, {"Net", RIGHT}});
	if (j.entries.empty()) return table;
	Balance have, owe;
	size_t i = 0;
	for (auto &month : months(j.entries[0]->day, lastDay(j))) {
		int64_t stop = parseSpan(month).second;
		while (i < j.entries.size() && j.entries[i]->day < stop) {
			for (auto &p : j.entries[i]->postings) {
				if (within(p->account, "Assets")) have.add(p->value());
				if (within(p->account, "Liabilities")) owe.add(p->value());
			}
			i++;
		}
		Balance a = j.convert(have, unit, stop - 1), l = j.convert(owe, unit, stop - 1);
		table.add({month, str(a), str(l), str(a + l)});
	}
	return table;
}
static Table statsReport(const Journal &j) {
	std::set<std::string> payees;
	int64_t postings = 0;
	for (auto &e : j.entries) { payees.insert(e->payee); postings += (int64_t)e->postings.size(); }
	Table table({{"What", LEFT}, {"Count", RIGHT}});
	table.add({"entries", std::to_string(j.entries.size())}).add({"postings", std::to_string(postings)}).add({"payees", std::to_string(payees.size())});
	table.add({"accounts", std::to_string(j.accounts().size())}).add({"prices", std::to_string(j.prices.size())});
	if (!j.entries.empty()) table.add({"days", std::to_string(lastDay(j) - j.entries[0]->day + 1)});
	return table;
}

// ---------------------------------------------------------------- check
struct Problem { std::string where, what; std::string str() const { return where + ": " + what; } };
static std::vector<Problem> checkJournal(const Journal &j) {
	std::vector<Problem> out;
	if (!j.declared.empty()) { // Declared
		std::set<std::string> told;
		for (auto &e : j.entries)
			for (auto &p : e->postings) {
				if (j.declared.count(p->account) || told.count(p->account)) continue;
				told.insert(p->account);
				out.push_back({p->place.str(), "account " + p->account + " is not declared"});
			}
	}
	{ // Expected
		std::map<std::string, Balance> sums;
		for (auto &e : j.entries)
			for (auto &p : e->postings) {
				sums[p->account].add(p->value());
				if (p->hasExpected) {
					Decimal have = sums[p->account].of(p->expected.unit);
					if (have.compare(p->expected.n) != 0) out.push_back({p->place.str(), p->account + " should hold " + str(p->expected) + ", it holds " + have.text(true)});
				}
			}
	}
	{ // Doubles
		std::unordered_map<std::string, const Entry *> seen;
		for (auto &e : j.entries) {
			std::vector<std::string> parts;
			for (auto &p : e->postings) parts.push_back(p->account + str(p->value()));
			std::sort(parts.begin(), parts.end());
			std::string key = std::to_string(e->day) + "|" + e->payee + "|" + joinWith(parts, "|");
			auto it = seen.find(key);
			if (it != seen.end()) out.push_back({e->place.str(), "looks like " + it->second->place.str() + " (" + showDay(e->day) + " " + e->payee + ")"});
			else seen[key] = e.get();
		}
	}
	return out;
}

// ---------------------------------------------------------------- import
static std::vector<std::vector<std::string>> csvParse(const std::string &text) {
	std::vector<std::vector<std::string>> rows;
	std::vector<std::string> row;
	std::string field;
	bool inQ = false, any = false;
	for (size_t i = 0; i < text.size(); i++) {
		char ch = text[i];
		if (inQ) {
			if (ch == '"') {
				if (i + 1 < text.size() && text[i + 1] == '"') { field += '"'; i++; }
				else inQ = false;
			} else field += ch;
		} else if (ch == '"' && field.empty()) { inQ = true; any = true; }
		else if (ch == ',') { row.push_back(field); field.clear(); any = true; }
		else if (ch == '\n' || ch == '\r') {
			if (ch == '\r' && i + 1 < text.size() && text[i + 1] == '\n') i++;
			if (any || !field.empty() || !row.empty()) { row.push_back(field); rows.push_back(row); }
			row.clear(); field.clear(); any = false;
		} else { field += ch; any = true; }
	}
	if (inQ) throw valueError("Csv.parse: a quoted field is not closed");
	if (any || !field.empty() || !row.empty()) { row.push_back(field); rows.push_back(row); }
	return rows;
}
static std::string sha256hex(const std::string &msg) {
	static const uint32_t K[64] = {0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
								   0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
								   0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
								   0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
	uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
	std::string m = msg;
	uint64_t bitlen = (uint64_t)msg.size() * 8;
	m += (char)0x80;
	while (m.size() % 64 != 56) m += (char)0;
	for (int i = 7; i >= 0; i--) m += (char)(bitlen >> (8 * i));
	auto rotr = [](uint32_t x, int n) { return (x >> n) | (x << (32 - n)); };
	for (size_t off = 0; off < m.size(); off += 64) {
		uint32_t w[64];
		for (int i = 0; i < 16; i++) w[i] = ((uint32_t)(uint8_t)m[off + 4 * i] << 24) | ((uint32_t)(uint8_t)m[off + 4 * i + 1] << 16) | ((uint32_t)(uint8_t)m[off + 4 * i + 2] << 8) | (uint8_t)m[off + 4 * i + 3];
		for (int i = 16; i < 64; i++) {
			uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3), s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
			w[i] = w[i - 16] + s0 + w[i - 7] + s1;
		}
		uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
		for (int i = 0; i < 64; i++) {
			uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25), ch = (e & f) ^ (~e & g), t1 = hh + S1 + ch + K[i] + w[i];
			uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22), mj = (a & b) ^ (a & c) ^ (b & c), t2 = S0 + mj;
			hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
		}
		h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
	}
	char buf[65];
	for (int i = 0; i < 8; i++) std::snprintf(buf + 8 * i, 9, "%08x", h[i]);
	return buf;
}
struct Rule {
	std::string pattern, account, payee;
	int64_t used = 0;
	std::unique_ptr<Re> re;
	bool fits(const std::string &text) {
		if (!re) re = std::make_unique<Re>(pattern);
		return re->found(text);
	}
};
struct Rules {
	std::vector<std::string> columns{"date", "text", "amount"};
	std::string unit = "$", account = "Assets:Bank", other = "Expenses:Unknown";
	std::vector<std::unique_ptr<Rule>> rules;
	Rules(const std::string &text, const std::string &file) {
		static Re re("^/(.+)/(i?) +(\\S+)(?: +(.+))?$");
		int64_t i = 0;
		for (auto &raw : splitOn(text, "\n")) {
			i++;
			std::string line = trimmed(raw);
			if (line.empty() || line[0] == '#') continue;
			auto m = re.search(line);
			if (!m.empty()) {
				auto r = std::make_unique<Rule>();
				r->pattern = (m[2] == "i" ? "(?i)" : "") + m[1]; r->account = m[3]; r->payee = m[4];
				rules.push_back(std::move(r));
				continue;
			}
			size_t cut = line.find(' ');
			std::string word = cut == std::string::npos ? line : line.substr(0, cut);
			std::string rest = cut == std::string::npos ? "" : trimmed(line.substr(cut));
			if (word == "columns") { columns.clear(); for (auto &c : splitOn(rest, ",")) columns.push_back(trimmed(c)); }
			else if (word == "unit") unit = rest;
			else if (word == "account") account = rest;
			else if (word == "other") other = rest;
			else throw valueError(file + ":" + std::to_string(i) + ": unknown rule '" + word + "'");
		}
		for (const char *need : {"date", "text", "amount"})
			if (std::find(columns.begin(), columns.end(), need) == columns.end()) throw valueError(file + ": no column '" + need + "'");
	}
	Rule *find(const std::string &text) { for (auto &r : rules) if (r->fits(text)) return r.get(); return nullptr; }
};
struct ImportResult { std::vector<EntryP> entries; int64_t known = 0, unknown = 0; };
static ImportResult importCsv(const std::string &csv, const std::string &file, Rules &rules, const Journal &j) {
	ImportResult out;
	std::unordered_set<std::string> seen;
	for (auto &e : j.entries) if (auto *t = e->tag("import")) seen.insert(*t);
	std::unordered_map<std::string, int64_t> counts;
	int64_t i = -1;
	for (auto &row : csvParse(csv)) {
		i++;
		Place place{file, i + 1};
		if (row.size() == 1 && row[0].empty()) continue;
		if (row.size() != rules.columns.size()) throw valueError(place.str() + ": " + std::to_string(row.size()) + " columns, not " + std::to_string(rules.columns.size()));
		std::map<std::string, std::string> cell;
		for (size_t k = 0; k < rules.columns.size(); k++) cell[rules.columns[k]] = row[k];
		if (i == 0) {
			const std::string &d = cell["date"];
			if (d.empty()) throw plainError("String index out of bounds");
			if (!(d[0] >= '0' && d[0] <= '9')) continue; // a head line
		}
		try {
			int64_t day = parseDay(cell["date"]);
			Amount amount{parseDecimal(cell["amount"]), rules.unit};
			// the same line twice in one file is two payments: the count is part of the mark
			std::string key = showDay(day) + "|" + cell["text"] + "|" + str(amount);
			int64_t n = ++counts[key];
			std::string mark = sha256hex(key + "|" + std::to_string(n)).substr(0, 12);
			if (seen.count(mark)) { out.known++; continue; }
			std::string account = rules.other, payee = cell["text"];
			Rule *hit = rules.find(cell["text"]);
			if (hit) {
				account = hit->account;
				if (!hit->payee.empty()) payee = hit->payee;
				hit->used++;
			} else out.unknown++;
			auto entry = std::make_shared<Entry>();
			entry->day = day; entry->state = ""; entry->code = ""; entry->payee = payee; entry->place = place;
			entry->setTag("import", mark);
			auto p1 = std::make_shared<Posting>(rules.account, place);
			p1->amount = amount; p1->hasAmount = true;
			auto p2 = std::make_shared<Posting>(account, place);
			p2->amount = Amount{-amount.n, amount.unit}; p2->hasAmount = true;
			entry->postings.push_back(p1);
			entry->postings.push_back(p2);
			out.entries.push_back(entry);
		} catch (QueryError &) { throw; }
		catch (ValueError &e) { throw valueError(place.str() + ": " + e.msg); }
	}
	return out;
}
// entries in the format that the reader reads
static std::string written(const std::vector<EntryP> &entries) {
	std::vector<std::string> out;
	for (auto &e : entries) {
		std::string tags;
		for (auto &kv : e->tags) { if (!tags.empty()) tags += ", "; tags += kv.first + ": " + kv.second; }
		std::string state = e->state != "" ? e->state + " " : "";
		std::string code = e->code != "" ? "(" + e->code + ") " : "";
		out.push_back(showDay(e->day) + " " + state + code + e->payee + (!tags.empty() ? "  ; " + tags : ""));
		for (auto &p : e->postings) out.push_back("   " + padRight(p->account, 30) + " " + padLeft(str(p->value()), 14));
		out.push_back("");
	}
	return joinWith(out, "\n");
}

// ---------------------------------------------------------------- main
static std::string outText;
static void println(const std::string &s) { outText += s; outText += '\n'; }
static double now() { return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count(); }
static double lap(const std::string &what, double since) {
	double n = now();
	std::fprintf(stderr, "%s: %.3f s\n", what.c_str(), n - since);
	return n;
}
static std::string value(const std::vector<std::string> &words, size_t i, const std::string &option) {
	if (i >= words.size()) throw Usage{option + " needs a value"};
	return words[i];
}
static Options options(const std::vector<std::string> &words) {
	Options o;
	std::vector<std::string> query;
	size_t i = 0;
	while (i < words.size()) {
		const std::string &w = words[i];
		if (w == "--flat") o.flat = true;
		else if (w == "--empty") o.empty = true;
		else if (w == "--in") { i++; o.into = value(words, i, w); }
		else if (w == "--format") { i++; o.format = value(words, i, w); }
		else if (w == "--depth") { i++; o.depth = toInt(value(words, i, w)); }
		else {
			if (w.compare(0, 2, "--") == 0) throw Usage{"unknown option " + w};
			query.push_back(w);
		}
		i++;
	}
	o.query = joinWith(query, " ");
	return o;
}
static std::string lastLine(const std::string &s) {
	size_t at = s.rfind('\n');
	return at == std::string::npos ? s : s.substr(at + 1);
}
// a made-up journal of COUNT entries, read, checked and reported
static int bench(int64_t count, int64_t seed) {
	static const char *shops[] = {"Corner shop", "Bakery", "Fuel", "Books & more", "Cinema", "Pharmacy"};
	static const char *kinds[] = {"Food", "Food:Bread", "Car:Fuel", "Books", "Fun", "Health"};
	std::string text = "2020-01-01 Opening\n   Assets:Bank   $100000.00\n   Equity:Opening\n";
	char buf[256];
	for (int64_t i = 0; i < count; i++) {
		int64_t k = floorDiv(i * 7 + seed, 1) % 6;
		k = ((i * 7 + seed) % 6 + 6) % 6;
		int64_t cents = ((i * 7919 + seed * 31) % 9000 + 9000) % 9000 + 100;
		std::snprintf(buf, sizeof buf, "\n20%lld-%02lld-%02lld * %s  ; n: %lld\n   Expenses:%s   $%lld.%02lld\n", (long long)(20 + i * 5 / count), (long long)(i % 12 + 1), (long long)(i % 28 + 1), shops[k],
					  (long long)i, kinds[k], (long long)(cents / 100), (long long)(cents % 100));
		text += buf;
		text += i % 3 > 0 ? "   Assets:Bank\n" : "   Assets:Cash\n";
	}
	// the program joins its lines with "\n": no newline after the last one
	if (!text.empty() && text.back() == '\n') text.pop_back();
	// the program starts with the lines "...", "" (a blank line after the opening entry)
	double t = now();
	Reader reader;
	reader.read(text, "bench");
	Journal &j = reader.done();
	t = lap("read", t);
	println(statsReport(j).text());
	println(std::to_string(checkJournal(j).size()));
	t = lap("check", t);
	println(balanceReport(j, options({"--depth", "2"})).text());
	t = lap("balance", t);
	println(lastLine(registerReport(j, options({"acct:food", "and", "(date:2021", "or", "amt>90)", "and", "not", "payee:bak"})).text()));
	t = lap("register", t);
	println(lastLine(monthlyReport(j, options({"Expenses"})).text()));
	lap("monthly", t);
	return 0;
}

static int run(const std::vector<std::string> &argv) {
	if (argv.size() == 3 && argv[0] == "bench") { int64_t c = toInt(argv[1]); return bench(c, toInt(argv[2])); }
	if (argv.size() < 2) throw Usage{"ledger FILE COMMAND ... | ledger bench COUNT SEED"};
	Reader reader;
	reader.readFile(argv[0]);
	Journal &j = reader.done();
	std::vector<std::string> rest(argv.begin() + 2, argv.end());
	Options o = options(rest);
	const std::string &cmd = argv[1];
	if (cmd == "balance") println(balanceReport(j, o).render(o.format));
	else if (cmd == "register") println(registerReport(j, o).render(o.format));
	else if (cmd == "monthly") println(monthlyReport(j, o).render(o.format));
	else if (cmd == "budget") {
		if (o.query.empty()) throw Usage{"budget needs a month"};
		println(budgetReport(j, o.query).render(o.format));
	} else if (cmd == "worth") println(worthReport(j, o).render(o.format));
	else if (cmd == "stats") println(statsReport(j).render(o.format));
	else if (cmd == "accounts") { for (auto &a : j.accounts()) println(a); }
	else if (cmd == "check") {
		auto problems = checkJournal(j);
		for (auto &p : problems) println(p.str());
		println(std::to_string(problems.size()) + " problem(s)");
		return problems.empty() ? 0 : 3;
	} else if (cmd == "import") {
		if (rest.size() != 2) throw Usage{"import CSV RULES"};
		std::string csv = readFileText(rest[0]);
		std::string rtext = readFileText(rest[1]);
		Rules rules(rtext, rest[1]);
		ImportResult r = importCsv(csv, rest[0], rules, j);
		println(written(r.entries));
		std::fflush(stdout);
		std::fwrite(outText.data(), 1, outText.size(), stdout);
		outText.clear();
		std::fprintf(stderr, "%zu new, %lld known, %lld without a rule\n", r.entries.size(), (long long)r.known, (long long)r.unknown);
	} else throw Usage{"unknown command '" + cmd + "'"};
	return 0;
}

int main(int argc, char **argv) {
	std::vector<std::string> args(argv + 1, argv + argc);
	int status = 0;
	try { status = run(args); }
	catch (Usage &e) { std::fwrite(outText.data(), 1, outText.size(), stdout); outText.clear(); std::fflush(stdout); std::fprintf(stderr, "usage: %s\n", e.msg.c_str()); status = 2; }
	catch (Err &e) { std::fwrite(outText.data(), 1, outText.size(), stdout); outText.clear(); std::fflush(stdout); std::fprintf(stderr, "ledger: %s\n", e.msg.c_str()); status = 1; }
	std::fwrite(outText.data(), 1, outText.size(), stdout);
	return status;
}
