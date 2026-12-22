#pragma once
// int(str) / float(str): the text rules, shared by the VM's built-ins (src/stdlib/builtins.cpp) and the strict native runtime (N9, report D206).
#include <cstdlib>
#include <string>
namespace ycv {
// 0 the whole text is not one integer (blanks around it are allowed), 1 it is and fits 64 bits (out), 2 it is one integer beyond 64 bits (`digits` holds the digits, `neg` the sign)
inline int parse_int(const std::string &text, long long &out, std::string *digits = nullptr, bool *neg = nullptr) {
	size_t b = text.find_first_not_of(" \t\n\r\v\f");
	if (b == std::string::npos) return 0;
	size_t e = text.find_last_not_of(" \t\n\r\v\f") + 1;
	std::string t = text.substr(b, e - b);
	bool n = t[0] == '-';
	if (t[0] == '-' || t[0] == '+') t.erase(0, 1);
	if (t.empty() || t.find_first_not_of("0123456789") != std::string::npos) return 0;
	try {
		out = std::stoll((n ? "-" : "") + t);
		return 1;
	} catch (...) {
	}
	if (digits) *digits = t;
	if (neg) *neg = n;
	return 2;
}
// the whole text (blanks around it allowed) is one decimal float; no hex floats
inline bool parse_float(const std::string &text, double &out) {
	size_t b = text.find_first_not_of(" \t\n\r\v\f");
	if (b == std::string::npos) return false;
	size_t e = text.find_last_not_of(" \t\n\r\v\f") + 1;
	std::string t = text.substr(b, e - b);
	if (t.find_first_of("xXpP") != std::string::npos) return false;
	char *end = nullptr;
	out = std::strtod(t.c_str(), &end);
	return end == t.c_str() + t.size();
}
} // namespace ycv
