// The same patterns with C++ std::regex (the engine the Regex module used before Stdlib 2).
// Build: c++ -O2 -std=c++17 scripts/bench/regex_std.cpp -o /tmp/regex_std && /tmp/regex_std
#include <chrono>
#include <iostream>
#include <regex>
#include <string>
int main() {
	std::string text;
	for (int i = 0; i < 20000; i++)
		text += "2026-12-" + std::to_string(10 + i % 20) + " 12:" + std::to_string(10 + i % 50) + ":07 INFO user" + std::to_string(i % 977) + "@example.com GET /api/v1/items/" + std::to_string(i) + " 200 " + std::to_string(i % 4000) + "ms\n";
	std::cout << "input bytes " << text.size() << "\n";
	auto ms = [](auto a) { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count(); };
	auto bench = [&](const char *name, const char *p) {
		auto t0 = std::chrono::steady_clock::now();
		std::regex re(p);
		long n = 0;
		for (std::sregex_iterator it(text.begin(), text.end(), re), end; it != end; ++it) n++;
		std::cout << name << " " << n << " matches " << ms(t0) << " ms\n";
	};
	bench("literal", "ERROR");
	bench("digits", "\\d+");
	bench("email", "[a-z0-9]+@[a-z]+\\.com");
	bench("date-time", "\\d{4}-\\d\\d-\\d\\d \\d\\d:\\d\\d:\\d\\d");
	bench("alternation", "GET|POST|PUT|DELETE");
	bench("groups", "(\\w+)@(\\w+)\\.com");
	bench("path", "/api/v1/items/\\d+");
	auto t0 = std::chrono::steady_clock::now();
	std::string r = std::regex_replace(text, std::regex("\\d+ms"), "Nms");
	std::cout << "replace " << r.size() << " " << ms(t0) << " ms\n";
	t0 = std::chrono::steady_clock::now();
	long k = 0;
	for (int i = 0; i < 20000; i++) {
		std::regex re("[a-z]+[0-9]+@example\\.com"); // the old module compiled on every call
		if (std::regex_match("user" + std::to_string(i) + "@example.com", re)) k++;
	}
	std::cout << "20000 matches of one pattern (compile each call) " << k << " " << ms(t0) << " ms\n";
}
