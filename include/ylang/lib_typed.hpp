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

// ---- Random: one generator, seeded from std::random_device (the library has no seed function)
double RandFloat();
} // namespace ylt
