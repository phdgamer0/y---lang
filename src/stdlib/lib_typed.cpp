#include "ylang/int128.hpp"
// Typed entry points of the built-in libraries; see include/ylang/lib_typed.hpp.
#include "ylang/lib_typed.hpp"
#include "ylang/errors.hpp"
#include "ylang/objects.hpp"
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <regex>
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
std::mt19937 &rng() {
	static std::random_device rd;
	static std::mt19937 gen(rd());
	return gen;
}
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
double RadToDeg(double x) { return x * (long double)180 / 3.141592653589793; }
double DegToRad(double x) { return x * 3.141592653589793 / (long double)180; }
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
		if (v >= 0 && v <= 9) return v + '0';
		return v - 10 + 'A';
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
double TimeClock() { return std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now().time_since_epoch()).count(); }
void TimeSleep(double ms, int l, int c) {
	if (ms < 0) fail("ValueError", "Sleep() cannot wait a negative time", l, c);
	std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(ms));
}
std::string TimeFormat(double ts, const std::string &fmt, int l, int c) {
	time_t rawTime = (time_t)ts;
	struct tm *timeInfo = std::localtime(&rawTime);
	if (!timeInfo) fail("ValueError", "Format() timestamp is out of range", l, c);
	std::string buffer(fmt.size() * 8 + 64, '\0');
	size_t n = std::strftime(&buffer[0], buffer.size(), fmt.c_str(), timeInfo);
	buffer.resize(n);
	return buffer;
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
	if (!fullPath.empty() && fullPath.back() != '/' && fullPath.back() != '\\') fullPath += "/";
	fullPath += name;
	std::ifstream f(fullPath);
	return f.good();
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
#elif __APPLE__
	return "macos";
#elif __linux__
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

// ---- Regex
// libstdc++ sometimes reports the wrong reason (a leading '*' says "Mismatched '(' and ')'"): trust only what the pattern shows
static std::string regexMessage(const std::string &pattern, const std::regex_error &e) {
	if ((e.code() == std::regex_constants::error_paren && pattern.find_first_of("()") == std::string::npos) || (e.code() == std::regex_constants::error_badrepeat && !pattern.empty() && std::string("*+?{").find(pattern[0]) != std::string::npos)) // libc++ names this one correctly
		return "Regex error: invalid pattern '" + pattern + "' (for example nothing before a repeat like '*')";
	for (size_t i = pattern.find("(?"); i != std::string::npos; i = pattern.find("(?", i + 1))
		if (i + 2 < pattern.size() && std::string(":=!<").find(pattern[i + 2]) == std::string::npos)
			return "Regex error: unsupported syntax '(?" + std::string(1, pattern[i + 2]) + "...' in '" + pattern + "' (inline flags such as (?i) are not supported; only (?: (?= (?! groups are)";
	return std::string("Regex error: ") + e.what();
}
bool RegexMatch(const std::string &pattern, const std::string &subject, int l, int c) {
	try {
		std::regex re(pattern);
		return std::regex_match(subject, re);
	} catch (const std::regex_error &e) {
		fail("RuntimeError", regexMessage(pattern, e), l, c);
	}
}
std::vector<std::string> RegexSearch(const std::string &pattern, const std::string &subject, int l, int c) {
	try {
		std::regex re(pattern);
		std::smatch m;
		std::vector<std::string> results;
		if (std::regex_search(subject, m, re))
			for (auto &match : m) results.push_back(match.str());
		return results;
	} catch (const std::regex_error &e) {
		fail("RuntimeError", regexMessage(pattern, e), l, c);
	}
}
std::vector<std::string> RegexFindAll(const std::string &pattern, const std::string &subject, int l, int c) {
	try {
		std::regex re(pattern);
		std::sregex_iterator next(subject.begin(), subject.end(), re), end;
		std::vector<std::string> results;
		for (; next != end; ++next) results.push_back(next->str());
		return results;
	} catch (const std::regex_error &e) {
		fail("RuntimeError", regexMessage(pattern, e), l, c);
	}
}
std::string RegexReplace(const std::string &pattern, const std::string &subject, const std::string &repl, int l, int c) {
	try {
		std::regex re(pattern);
		return std::regex_replace(subject, re, repl);
	} catch (const std::regex_error &e) {
		fail("RuntimeError", regexMessage(pattern, e), l, c);
	}
}
} // namespace ylt
