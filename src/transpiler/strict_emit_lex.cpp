#include "strict_emit_lex.hpp"

namespace ysemit {

bool idStart(char c) { return isalpha((unsigned char)c) || c == '_'; }
bool idChar(char c) { return isalnum((unsigned char)c) || c == '_'; }

// splits the text into tokens
std::vector<CTok> lexCpp(const std::string &s) {
	std::vector<CTok> v;
	size_t i = 0, n = s.size();
	bool lineStart = true;
	while (i < n) {
		char c = s[i];
		size_t a = i;
		if (c == '\n') { v.push_back({CTK::Space, a, ++i}); lineStart = true; continue; }
		if (c == ' ' || c == '\t' || c == '\r') { while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r')) i++; v.push_back({CTK::Space, a, i}); continue; }
		if (c == '#' && lineStart) { // a preprocessor line (with its continuation lines)
			while (i < n && s[i] != '\n') { if (s[i] == '\\' && i + 1 < n && s[i + 1] == '\n') i++; i++; }
			v.push_back({CTK::Pre, a, i});
			continue;
		}
		lineStart = false;
		if (c == '/' && i + 1 < n && s[i + 1] == '/') { while (i < n && s[i] != '\n') i++; v.push_back({CTK::Comment, a, i}); continue; }
		if (c == '/' && i + 1 < n && s[i + 1] == '*') { size_t e = s.find("*/", i + 2); i = e == std::string::npos ? n : e + 2; v.push_back({CTK::Comment, a, i}); continue; }
		if (idStart(c)) {
			while (i < n && idChar(s[i])) i++;
			std::string w = s.substr(a, i - a);
			if (i < n && s[i] == '"' && (w == "R" || w == "LR" || w == "uR" || w == "UR" || w == "u8R")) { // R"delim( ... )delim"
				size_t p = s.find('(', i);
				std::string d = ")" + s.substr(i + 1, p - i - 1) + "\"";
				size_t e = p == std::string::npos ? std::string::npos : s.find(d, p);
				i = e == std::string::npos ? n : e + d.size();
				v.push_back({CTK::Str, a, i});
			} else if (i < n && (s[i] == '"' || s[i] == '\'') && (w == "L" || w == "u" || w == "U" || w == "u8")) { // an encoding prefix: one token with its literal
				char q = s[i++];
				while (i < n && s[i] != q) i += s[i] == '\\' ? 2 : 1;
				i = std::min(n, i + 1);
				v.push_back({q == '"' ? CTK::Str : CTK::Chr, a, i});
			} else v.push_back({CTK::Id, a, i});
			continue;
		}
		if (isdigit((unsigned char)c) || (c == '.' && i + 1 < n && isdigit((unsigned char)s[i + 1]))) { // a number: `0x1p+0`, `1e-3`, `1'000`, `5LL`
			i++;
			while (i < n) {
				if (idChar(s[i]) || s[i] == '.' || s[i] == '\'') i++;
				else if ((s[i] == '+' || s[i] == '-') && (s[i - 1] == 'e' || s[i - 1] == 'E' || s[i - 1] == 'p' || s[i - 1] == 'P')) i++;
				else break;
			}
			v.push_back({CTK::Num, a, i});
			continue;
		}
		if (c == '"' || c == '\'') {
			i++;
			while (i < n && s[i] != c) i += s[i] == '\\' ? 2 : 1;
			i = std::min(n, i + 1);
			v.push_back({c == '"' ? CTK::Str : CTK::Chr, a, i});
			continue;
		}
		static const char *const ops3[] = {"<<=", ">>=", "<=>", "->*", "..."};
		static const char *const ops2[] = {"::", "->", "++", "--", "<<", ">>", "<=", ">=", "==", "!=", "&&", "||", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", ".*"};
		size_t len = 1;
		for (const char *o : ops3) if (s.compare(i, 3, o) == 0) len = 3;
		if (len == 1) for (const char *o : ops2) if (s.compare(i, 2, o) == 0) len = 2;
		i += len;
		v.push_back({CTK::Punct, a, i});
	}
	return v;
}

} // namespace ysemit
