// Typed entry points of the built-in libraries (strict mode, stage S21).
// The VM's library functions (src/stdlib/*.cpp) and the native strict backend call the same code here, so both give
// the same results and the same error texts. No VM types: this header is included by native programs.
#pragma once
#ifdef YLANG_HOST_TABLE
#error "not for libraries: the entry points of the built-in libraries, for ymm and native programs"
#endif
#include <cmath>
#include <ctime>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ylt {
// An error raised by a typed entry. The VM throws its own LangError (lib_typed.cpp); a native program installs a hook
// (ys::run_main) that raises a ys::Error instead.
using FailHook = void (*)(const char *type, const std::string &msg, int line, int col);
extern FailHook fail_hook;
[[noreturn]] void fail(const char *type, const std::string &msg, int line, int col);

// ---- Math: plain C++ for everything that is one libm call
inline double Sin(double x) { return std::sin(x); }
inline double Cos(double x) { return std::cos(x); }
inline double Tan(double x) { return std::tan(x); }
inline double Sinh(double x) { return std::sinh(x); }
inline double Cosh(double x) { return std::cosh(x); }
inline double Tanh(double x) { return std::tanh(x); }
inline double Arcsin(double x) { return std::asin(x); }
inline double Arccos(double x) { return std::acos(x); }
inline double Arctan(double x) { return std::atan(x); }
inline double Arcsinh(double x) { return std::asinh(x); }
inline double Arccosh(double x) { return std::acosh(x); }
inline double Arctanh(double x) { return std::atanh(x); }
inline double Atan2(double y, double x) { return std::atan2(y, x); }
inline double Exp(double x) { return std::exp(x); }
inline double Hypot(double x, double y) { return std::hypot(x, y); }
inline double Sqrt(double x, int l, int c) {
	if (x < 0.0) fail("ValueError", "Math.Sqrt() argument cannot be negative", l, c);
	return std::sqrt(x);
}
inline double Log(double x, int l, int c) {
	if (x < 0.0) fail("ValueError", "Math.Log() argument cannot be negative", l, c);
	return std::log(x);
}
inline double Log2(double x, int l, int c) {
	if (x < 0.0) fail("ValueError", "Math.Log2() argument cannot be negative", l, c);
	return std::log2(x);
}
inline double Log10(double x, int l, int c) {
	if (x < 0.0) fail("ValueError", "Math.Log10() argument cannot be negative", l, c);
	return std::log10(x);
}
inline long long Sign(double v) { return v > 0 ? 1 : v < 0 ? -1 : 0; }
inline long long Sgn(double v, int l, int c) {
	if (std::isnan(v)) fail("ValueError", "Math.Sgn() needs a number that is not NaN", l, c);
	return Sign(v);
}
// compiled once (lib_typed.cpp), so the VM and a native program round the same way
double Cbrt(double x);
double RadToDeg(double x);
double DegToRad(double x);
double Lerp(double a, double b, double t);
double MapRange(double num, double in_min, double in_max, double out_min, double out_max);
double RoundToPower(double num, double power);
long long ClampI(long long x, long long lo, long long hi, int l, int c);
double ClampF(double x, double lo, double hi, int l, int c);
bool IsPrime(long long n);
std::string ConvertToBase(const std::string &num, long long n, long long m, int l, int c);

// ---- Time
double TimeNow();
double TimeClock();
void TimeSleep(double ms, int l, int c);
bool LocalTime(double ts, std::tm &out); // false: out of range
std::string TimeFormat(double ts, const std::string &fmt, int l, int c);
double TimeParse(const std::string &text, const std::string &fmt, int l, int c);

// ---- Os
bool OsExistsPath(const std::string &path);
bool OsExists(const std::string &path, const std::string &name);
bool OsIsDir(const std::string &path);
bool OsIsFile(const std::string &path);
long long OsFileSize(const std::string &path, int l, int c);
std::string OsCwd();
[[noreturn]] void io_fail(int err, const std::string &what, const std::string &path, int l, int c);

// ---- System
long long SysProcessId();
std::string SysPlatform();
std::string SysColor(const std::string &text, const std::string &color, int l, int c);

// ---- Regex (subject given as text)
bool RegexMatch(const std::string &pattern, const std::string &subject, int l, int c);
std::string RegexReplace(const std::string &pattern, const std::string &subject, const std::string &repl, int l, int c);
std::vector<std::string> RegexSearch(const std::string &pattern, const std::string &subject, int l, int c);
std::vector<std::string> RegexFindAll(const std::string &pattern, const std::string &subject, int l, int c);
std::vector<std::vector<std::string>> RegexFindIter(const std::string &pattern, const std::string &subject, int l, int c); // every match: the match, then its groups
std::vector<long long> RegexSpan(const std::string &pattern, const std::string &subject, long long from, int l, int c); // [start0, end0, start1, end1, ...] of the first match at or after `from` (-1 for a group that did not take part); [] = none
std::vector<std::vector<long long>> RegexSpans(const std::string &pattern, const std::string &subject, int l, int c);
std::vector<std::string> RegexNamed(const std::string &pattern, const std::string &subject, int l, int c); // [name, text, name, text, ...] of the first match
long long RegexCount(const std::string &pattern, const std::string &subject, int l, int c);
std::vector<std::string> RegexSplit(const std::string &pattern, const std::string &subject, long long maxsplit, int l, int c);
std::string RegexReplaceWith(const std::string &pattern, const std::string &subject, const std::function<std::string(const std::vector<std::string> &)> &f, int l, int c);
std::string RegexEscape(const std::string &s);

// A call site of Regex.match / search / replace / find_all: it keeps the compiled pattern (one per site and thread) while the pattern text is the same.
struct RxSite { std::shared_ptr<void> code; };
template <int N> inline RxSite &rxSite() { static thread_local RxSite s; return s; }
// The first match of Regex.search read in place: the offsets of the groups into a copy of the subject (nothing else is built).
struct RxM {
	static constexpr size_t Inline = 192, MaxG = 16;
	size_t n = 0; // groups + 1 of the match; 0: no match
	size_t ov[2 * MaxG];
	const char *base = nullptr;
	char buf[Inline];
	std::string heap; // the subject when it is longer than buf
	bool spill = false; // a pattern with MaxG groups or more: the texts are in `all`
	std::vector<std::string> all;
	RxM() = default;
	RxM(const RxM &) = delete;
	RxM &operator=(const RxM &) = delete;
	size_t size() const { return spill ? all.size() : n; }
	// the index of m[i] (a negative one counts from the end), -1 when it is out of range
	long long idx(long long i) const { const size_t k = size(); return (unsigned long long)i < k ? i : i < 0 && (unsigned long long)(i + (long long)k) < k ? i + (long long)k : -1; }
	std::string at(long long i, int l, int c) const {
		const long long k = idx(i);
		if (k < 0) fail("IndexError", "List index out of range", l, c);
		return spill ? all[(size_t)k] : std::string(base + ov[2 * k], ov[2 * k + 1] - ov[2 * k]);
	}
};
bool RegexMatchAt(RxSite &s, const std::string &pattern, const std::string &subject, int l, int c);
std::string RegexReplaceAt(RxSite &s, const std::string &pattern, const std::string &subject, const std::string &repl, int l, int c);
std::vector<std::vector<std::string>> RegexFindIterAt(RxSite &s, const std::string &pattern, const std::string &subject, int l, int c);
std::vector<std::string> RegexFindAllAt(RxSite &s, const std::string &pattern, const std::string &subject, int l, int c);
void RegexSearchAt(RxSite &s, const std::string &pattern, const std::string &subject, RxM &out, int l, int c);
std::vector<long long> RegexSpanAt(RxSite &s, const std::string &pattern, const std::string &subject, long long from, int l, int c); // Regex.span with the compiled pattern kept at the call site
size_t RegexSpanLenAt(RxSite &s, const std::string &pattern, const std::string &subject, long long from, int l, int c); // length(Regex.span(...)) without the list
long long RegexCountAt(RxSite &s, const std::string &pattern, const std::string &subject, int l, int c);
bool RegexFoundAt(RxSite &s, const std::string &pattern, const std::string &subject, int l, int c); // Regex.span(pattern, subject) is not empty: nothing is built

// A pattern the strict emitter turned into a scanner (src/transpiler/strict_emit_rxscan.cpp): a struct S with S::groups, S::bol (the pattern starts with ^), S::pattern /
// S::patternLen, S::first(c) (a byte a match can start with) and S::at(s, n, p, ov): the match at p, its offsets in ov (RxUnset for a group that took no part).
// Such a pattern cannot match the empty text and is read without backtracking, so the answers are those of PCRE2.
constexpr size_t RxUnset = (size_t)-1;
// the leftmost match at or after `from`
template <class S> bool rxFind(const std::string &str, size_t from, size_t *ov) {
	const unsigned char *s = (const unsigned char *)str.data();
	const size_t n = str.size();
	if (S::bol) return from == 0 && S::at(s, n, 0, ov);
	for (size_t p = from; p < n; p++)
		if (S::first(s[p]) && S::at(s, n, p, ov)) return true;
	return false;
}
// Regex.span(p, s, from): [start0, end0, start1, end1, ...] of the first match at or after `from` (-1 for a group that took no part); [] = none
template <class S> std::vector<long long> rxSpan(const std::string &str, long long from) {
	std::vector<long long> r;
	if (from < 0) from += (long long)str.size();
	if (from < 0 || from > (long long)str.size()) return r;
	size_t ov[2 * S::groups + 2];
	if (!rxFind<S>(str, (size_t)from, ov)) return r;
	r.resize(2 * (size_t)S::groups + 2);
	for (size_t i = 0; i < r.size(); i++) r[i] = ov[i] == RxUnset ? -1 : (long long)ov[i];
	return r;
}
template <class S> bool rxFound(const std::string &str) { size_t ov[2 * S::groups + 2]; return rxFind<S>(str, 0, ov); }
template <class S> long long rxCount(const std::string &str) {
	size_t ov[2 * S::groups + 2];
	long long n = 0;
	for (size_t pos = 0; rxFind<S>(str, pos, ov); pos = ov[1]) n++;
	return n;
}
template <class S> std::string rxGroup(const std::string &str, const size_t *ov, size_t g) { return ov[2 * g] == RxUnset ? std::string() : str.substr(ov[2 * g], ov[2 * g + 1] - ov[2 * g]); }
template <class S> bool rxMatch(const std::string &str) { // the whole text
	size_t ov[2 * S::groups + 2];
	return S::at((const unsigned char *)str.data(), str.size(), 0, ov) && ov[1] == str.size();
}
template <class S> std::vector<std::string> rxSearch(const std::string &str) {
	size_t ov[2 * S::groups + 2];
	std::vector<std::string> r;
	if (!rxFind<S>(str, 0, ov)) return r;
	for (size_t g = 0; g <= S::groups; g++) r.push_back(rxGroup<S>(str, ov, g));
	return r;
}
template <class S> void rxSearchM(const std::string &str, RxM &out) { // as RegexSearchAt: the groups stay offsets into a copy of the text
	out.n = 0;
	out.spill = false;
	if (!rxFind<S>(str, 0, out.ov)) return;
	out.n = S::groups + 1;
	for (size_t i = 0; i < 2 * out.n; i++) if (out.ov[i] == RxUnset) out.ov[i] = 0; // a group that took no part reads as ""
	if (str.size() <= RxM::Inline) { memcpy(out.buf, str.data(), str.size()); out.base = out.buf; }
	else { out.heap = str; out.base = out.heap.data(); }
}
template <class S> std::vector<std::string> rxFindAll(const std::string &str) {
	size_t ov[2 * S::groups + 2];
	std::vector<std::string> r;
	for (size_t pos = 0; rxFind<S>(str, pos, ov); pos = ov[1]) r.push_back(str.substr(ov[0], ov[1] - ov[0]));
	return r;
}
template <class S> std::vector<std::vector<std::string>> rxFindIter(const std::string &str) {
	size_t ov[2 * S::groups + 2];
	std::vector<std::vector<std::string>> r;
	for (size_t pos = 0; rxFind<S>(str, pos, ov); pos = ov[1]) {
		r.emplace_back();
		for (size_t g = 0; g <= S::groups; g++) r.back().push_back(rxGroup<S>(str, ov, g));
	}
	return r;
}
template <class S> std::string rxReplace(RxSite &site, const std::string &str, const std::string &repl, int l, int c) {
	if (repl.find('$') != std::string::npos) return RegexReplaceAt(site, std::string(S::pattern, S::patternLen), str, repl, l, c); // $1, $& ...: the library expands them
	size_t ov[2 * S::groups + 2];
	std::string out;
	size_t last = 0;
	for (size_t pos = 0; rxFind<S>(str, pos, ov); pos = ov[1]) {
		out.append(str, last, ov[0] - last);
		out += repl;
		last = ov[1];
	}
	if (last == 0) return str;
	out.append(str, last, std::string::npos);
	return out;
}

// ---- Random: one generator, seeded from std::random_device (the library has no seed function)
double RandFloat();
} // namespace ylt
