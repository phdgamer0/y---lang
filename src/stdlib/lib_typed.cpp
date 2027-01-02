#include "ylang/int128.hpp"
// Typed entry points of the built-in libraries; see include/ylang/lib_typed.hpp.
#include "ylang/lib_typed.hpp"
#include "ylang/conc.hpp"
#include "ylang/errors.hpp"
#include "ylang/objects.hpp"
#include <algorithm>
#include <cctype>
#include <functional>
#include <cerrno>
#include <cmath>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <thread>
#ifndef _WIN32
#include <unistd.h>
#else
#include <windows.h>
#endif

bool isPrime64(unsigned long long n); // methods_ext_misc.cpp

namespace fs = std::filesystem;
namespace ylt {
FailHook fail_hook = nullptr;
[[noreturn]] void fail(const char *type, const std::string &msg, int line, int col) {
	if (fail_hook) fail_hook(type, msg, line, col);
	throw makeError(type, msg, line, col);
}
std::mt19937 &rng() { return taskCtx().rng(); } // not in lib_typed.hpp: a native program that includes it would also parse <random>
double RandFloat() {
	std::uniform_real_distribution<> dis(0.0, 1.0);
	return dis(rng());
}

// ---- Math
double Cbrt(double x) {
	double r = std::cbrt(x);
	double n = std::nearbyint(r); // glibc's cbrt(27) is 3.0000000000000004: snap exact cubes
	return n * n * n == x ? n : r;
}
double RadToDeg(double x) { return (double)(x * (long double)180 / 3.141592653589793); }
double DegToRad(double x) { return (double)(x * 3.141592653589793 / (long double)180); }
double Lerp(double a, double b, double t) { return a + (b - a) * t; }
double MapRange(double num, double in_min, double in_max, double out_min, double out_max) {
	double in_range = in_max - in_min;
	if (in_range == 0.0) return out_min;
	return out_min + ((num - in_min) * (out_max - out_min)) / in_range;
}
double RoundToPower(double num, double power) {
	double scale = std::pow(10.0, power);
	return std::isinf(scale) ? (power > 0 ? 0.0 : num) : std::round(num / scale) * scale;
}
long long ClampI(long long x, long long lo, long long hi, int l, int c) {
	if (lo > hi) fail("ValueError", "Math.Clamp() needs lo <= hi, got " + std::to_string(lo) + " and " + std::to_string(hi), l, c);
	return x < lo ? lo : x > hi ? hi : x;
}
double ClampF(double x, double lo, double hi, int l, int c) {
	if (lo > hi) fail("ValueError", "Math.Clamp() needs lo <= hi, got " + valueToString(Value::Float(lo)) + " and " + valueToString(Value::Float(hi)), l, c);
	return x < lo ? lo : x > hi ? hi : x;
}
bool IsPrime(long long n) { return n > 1 && isPrime64(n); }
std::string ConvertToBase(const std::string &num, long long n, long long m, int l, int c) {
	auto CharToVal = [](char ch) -> int {
		if (ch >= '0' && ch <= '9') return ch - '0';
		if (ch >= 'A' && ch <= 'Z') return ch - 'A' + 10;
		if (ch >= 'a' && ch <= 'z') return ch - 'a' + 10;
		return -1;
	};
	auto ValToChar = [](long long v) -> char {
		if (v >= 0 && v <= 9) return (char)(v + '0');
		return (char)(v - 10 + 'A');
	};
	if (n < 2 || n > 36 || m < 2 || m > 36) fail("ValueError", "ConvertToBase(): bases must be between 2 and 36", l, c);
	y_u128 decimalVal = 0;
	for (size_t i = 0; i < num.length(); i++) {
		int val = CharToVal(num[i]);
		if (val < 0 || val >= n) fail("ValueError", "ConvertToBase(): '" + num + "' is not a valid base-" + std::to_string(n) + " number", l, c);
		if (decimalVal > (~(y_u128)0 - val) / n) fail("OverflowError", "ConvertToBase(): '" + num + "' is too large (limit 2**128)", l, c);
		decimalVal = decimalVal * n + val;
	}
	if (decimalVal == 0) return "0";
	std::string result;
	while (decimalVal > 0) {
		result += ValToChar((long long)(decimalVal % m));
		decimalVal /= m;
	}
	std::reverse(result.begin(), result.end());
	return result;
}

// ---- Time
double TimeNow() { return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count(); }
double TimeClock() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
void TimeSleep(double ms, int l, int c) {
	if (!(ms >= 0)) fail("ValueError", ms < 0 ? "Sleep() cannot wait a negative time" : "Sleep() cannot wait NaN milliseconds", l, c);
	ms = std::min(ms, 3e12); // 95 years: a longer wait overflows the clock and would return at once
	std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(ms));
	concTurnDue();
}
// not std::localtime: its result is one buffer for all threads. The second a moment lies in is the floor, also before 1970.
bool LocalTime(double ts, std::tm &out) {
	if (!(std::fabs(ts) < 1e17)) return false;
	const time_t t = (time_t)std::floor(ts);
#ifdef _WIN32
	_tzset();
	return localtime_s(&out, &t) == 0;
#else
	tzset(); // localtime_r need not look at a changed TZ variable, localtime did
	return localtime_r(&t, &out) != nullptr;
#endif
}
std::string TimeFormat(double ts, const std::string &fmt, int l, int c) {
	std::tm timeInfo;
	if (!LocalTime(ts, timeInfo)) fail("ValueError", "Format() timestamp is out of range", l, c);
	std::string buffer(fmt.size() * 32 + 64, '\0'); // %c is 24 characters long; strftime gives nothing at all when the text does not fit
	size_t n = std::strftime(&buffer[0], buffer.size(), fmt.c_str(), &timeInfo);
	buffer.resize(n);
	return buffer;
}

// Time.Parse: one reader for every platform (std::get_time and strptime differ between glibc, libc++ and MSVC). The text must match the whole format:
// text left over, a missing part and a date that does not exist (31 February, hour 25) are a ValueError.
static long long daysFromCivil(long long y, unsigned m, unsigned d) {
	y -= m <= 2;
	long long era = (y >= 0 ? y : y - 399) / 400;
	unsigned yoe = (unsigned)(y - era * 400);
	unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
	unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + (long long)doe - 719468;
}
static int monthDays(long long y, int m) {
	static const int dm[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
	return m == 2 && leap ? 29 : dm[m - 1];
}
double TimeParse(const std::string &text, const std::string &fmt, int l, int c) {
	auto bad = [&](const std::string &why) {
		fail("ValueError", "Time.Parse: '" + text + "' does not match the format '" + fmt + "'" + (why.empty() ? "" : " (" + why + ")"), l, c);
	};
	static const char *months[] = {"january", "february", "march", "april", "may", "june", "july", "august", "september", "october", "november", "december"};
	static const char *days[] = {"sunday", "monday", "tuesday", "wednesday", "thursday", "friday", "saturday"};
	size_t ti = 0;
	long long year = 1970;
	int mon = 1, mday = 1, hour = 0, min = 0, sec = 0, yday = -1, ampm = -1;
	bool hour12 = false, haveMon = false, haveDay = false;
	auto isSpace = [](char ch) { return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\v' || ch == '\f'; };
	auto num = [&](int maxDigits, int lo, int hi, const char *what) {
		size_t st = ti;
		long long v = 0;
		while (ti < text.size() && (int)(ti - st) < maxDigits && text[ti] >= '0' && text[ti] <= '9') v = v * 10 + (text[ti++] - '0');
		if (ti == st) bad(std::string("expected digits for ") + what);
		if (v < lo || v > hi) bad(std::string(what) + " " + std::to_string(v) + " is out of range");
		return (int)v;
	};
	auto name = [&](const char *const *names, int n, const char *what) {
		for (int i = 0; i < n; i++) {
			std::string full = names[i];
			for (size_t len : {full.size(), (size_t)3}) {
				if (ti + len > text.size()) continue;
				bool ok = true;
				for (size_t k = 0; k < len && ok; k++) ok = std::tolower((unsigned char)text[ti + k]) == full[k];
				if (ok) { ti += len; return i; }
			}
		}
		bad(std::string("expected ") + what);
		return 0;
	};
	std::function<void(const std::string &)> run = [&](const std::string &f) {
		for (size_t fi = 0; fi < f.size(); fi++) {
			char ch = f[fi];
			if (isSpace(ch)) {
				while (ti < text.size() && isSpace(text[ti])) ti++;
				continue;
			}
			if (ch != '%') {
				if (ti >= text.size() || text[ti] != ch) bad(ti >= text.size() ? "text ends too early" : "unexpected text at position " + std::to_string(ti));
				ti++;
				continue;
			}
			if (++fi >= f.size()) bad("format ends with a lone %");
			switch (f[fi]) {
			case '%': if (ti >= text.size() || text[ti] != '%') bad("expected %"); ti++; break;
			case 'Y': year = num(4, 0, 9999, "year"); break;
			case 'y': { int v = num(2, 0, 99, "year"); year = v < 69 ? 2000 + v : 1900 + v; break; }
			case 'm': mon = num(2, 1, 12, "month"); haveMon = true; break;
			case 'd': case 'e': while (f[fi] == 'e' && ti < text.size() && text[ti] == ' ') ti++; mday = num(2, 1, 31, "day"); haveDay = true; break;
			case 'H': hour = num(2, 0, 23, "hour"); hour12 = false; break;
			case 'I': hour = num(2, 1, 12, "hour"); hour12 = true; break;
			case 'M': min = num(2, 0, 59, "minute"); break;
			case 'S': sec = num(2, 0, 59, "second"); break;
			case 'j': yday = num(3, 1, 366, "day of the year"); break;
			case 'b': case 'B': case 'h': mon = name(months, 12, "a month name") + 1; haveMon = true; break;
			case 'a': case 'A': name(days, 7, "a weekday name"); break;
			case 'p': {
				if (ti + 2 > text.size()) bad("expected AM or PM");
				char a = (char)std::toupper((unsigned char)text[ti]), b = (char)std::toupper((unsigned char)text[ti + 1]);
				if (b != 'M' || (a != 'A' && a != 'P')) bad("expected AM or PM");
				ampm = a == 'P';
				ti += 2;
				break;
			}
			case 'T': run("%H:%M:%S"); break;
			case 'R': run("%H:%M"); break;
			case 'F': run("%Y-%m-%d"); break;
			case 'D': run("%m/%d/%y"); break;
			case 'n': case 't': while (ti < text.size() && isSpace(text[ti])) ti++; break;
			default: bad(std::string("unsupported code %") + f[fi]);
			}
		}
	};
	run(fmt);
	if (ti < text.size()) bad("text left over at position " + std::to_string(ti));
	if (ampm >= 0) {
		if (!hour12) bad("%p needs %I");
		hour = hour % 12 + (ampm ? 12 : 0);
	} else if (hour12) hour = hour % 12;
	if (yday > 0 && !haveMon && !haveDay) {
		if (yday > 365 + (monthDays(year, 2) == 29)) bad("day of the year out of range");
		mon = 1;
		while (yday > monthDays(year, mon)) yday -= monthDays(year, mon++);
		mday = yday;
	}
	if (mday > monthDays(year, mon)) bad("that day does not exist in the month");
	long long dayCount = daysFromCivil(year, (unsigned)mon, (unsigned)mday);
	return (double)(dayCount * 86400 + hour * 3600 + min * 60 + sec);
}

// ---- Os
[[noreturn]] void io_fail(int err, const std::string &what, const std::string &path, int l, int c) {
	std::string msg = what + " '" + path + "': " + std::strerror(err);
	if (err == ENOENT || err == ENOTDIR) fail("FileNotFoundError", msg, l, c);
	if (err == EACCES || err == EPERM || err == EROFS) fail("PermissionError", msg, l, c);
	fail("IOError", msg, l, c);
}
bool OsExists(const std::string &loc, const std::string &name) {
	std::string fullPath = loc;
	if (!fullPath.empty() && fullPath.back() != '/' && fullPath.back() != '\\') fullPath += '/';
	fullPath += name;
	return OsExistsPath(fullPath); // (opening it instead waits forever on a fifo, and misses a file that may not be read)
}
bool OsExistsPath(const std::string &path) {
	std::error_code ec;
	return fs::exists(path, ec);
}
bool OsIsDir(const std::string &path) {
	std::error_code ec;
	return fs::is_directory(path, ec);
}
bool OsIsFile(const std::string &path) {
	std::error_code ec;
	return fs::is_regular_file(path, ec);
}
long long OsFileSize(const std::string &path, int l, int c) {
	try {
		return (long long)fs::file_size(path);
	} catch (const fs::filesystem_error &e) { // the VM's Os wrapper does the same for every library call
		io_fail(e.code().default_error_condition().value(), "cannot access", e.path1().string(), l, c);
	}
}
std::string OsCwd() { return fs::current_path().string(); }

// ---- System
long long SysProcessId() {
#ifdef _WIN32
	return (int)GetCurrentProcessId();
#else
	return (int)getpid();
#endif
}
std::string SysPlatform() {
#ifdef _WIN32
	return "windows";
#elif defined(__APPLE__)
	return "macos";
#elif defined(__linux__)
	return "linux";
#else
	return "unknown";
#endif
}
std::string SysColor(const std::string &text, const std::string &color, int l, int c) {
	std::string code = "37";
	if (color == "red") code = "31";
	else if (color == "green") code = "32";
	else if (color == "yellow") code = "33";
	else if (color == "blue") code = "34";
	else if (color == "magenta") code = "35";
	else if (color == "cyan") code = "36";
	else if (color == "white") code = "37";
	else if (color == "reset") code = "0";
	else {
		LangError e = makeError("ValueError", "invalid color '" + color + "'", l, c);
		e.help("use one of: red, green, yellow, blue, magenta, cyan, white, reset");
		if (fail_hook) fail_hook("ValueError", e.message, l, c);
		throw e;
	}
	return "\033[" + code + "m" + text + "\033[0m";
}

} // namespace ylt
