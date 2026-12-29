#include "methods_ext.hpp"
#include <cctype>

// string methods work on bytes (ASCII); a mutating one changes the receiver and returns it
#define XF(...) [](XCtx &x) -> Value { __VA_ARGS__ }
static bool isSp(char c) { return std::isspace((unsigned char)c); }
static Value S(const string &s) { return Value::String(s); }
static Value self(XCtx &x, const string &s) {
	x.mut();
	x.str() = s;
	return x.self;
}
static char padChar(XCtx &x, size_t i) {
	if (x.a.size() <= i)
		return ' ';
	const string &c = x.strArg(i, "fill");
	if (c.size() != 1)
		x.fail<ValueError>(x.recv() + " fill must be one character, got " + std::to_string(c.size()));
	return c[0];
}
static Value pad(XCtx &x, int where) { // 0 left, 1 right
	x.argc(1, 2);
	long long n = x.intArg(0, "width");
	char c = padChar(x, 1);
	string s = x.str();
	x.sizeCap(n);
	if (n > (long long)s.size())
		s = where == 0 ? string(n - s.size(), c) + s : s + string(n - s.size(), c);
	return self(x, s);
}
static Value is_all(XCtx &x, int (*pred)(int)) {
	x.argc(0, 0);
	const string &s = x.str();
	if (s.empty())
		return Value::Bool(false);
	for (unsigned char c : s)
		if (!pred(c))
			return Value::Bool(false);
	return Value::Bool(true);
}
static Value caseTest(XCtx &x, bool upper) { // has a cased letter, and none of the other case
	x.argc(0, 0);
	bool cased = false;
	for (unsigned char c : x.str()) {
		if (upper ? std::islower(c) : std::isupper(c))
			return Value::Bool(false);
		if (std::isalpha(c))
			cased = true;
	}
	return Value::Bool(cased);
}
static Value isNumeric(XCtx &x) {
	x.argc(0, 0);
	const string &s = x.str();
	size_t i = (!s.empty() && (s[0] == '-' || s[0] == '+')) ? 1 : 0;
	bool digit = false, dot = false;
	for (; i < s.size(); i++) {
		if (std::isdigit((unsigned char)s[i]))
			digit = true;
		else if (s[i] == '.' && !dot)
			dot = true;
		else
			return Value::Bool(false);
	}
	return Value::Bool(digit);
}
static string trimWith(XCtx &x, bool l, bool r) {
	x.argc(0, 1);
	string chars = x.a.empty() ? string(" \t\n\r\v\f") : x.strArg(0, "chars");
	string s = x.str();
	size_t b = 0, e = s.size();
	if (l)
		while (b < e && chars.find(s[b]) != string::npos) b++;
	if (r)
		while (e > b && chars.find(s[e - 1]) != string::npos) e--;
	return s.substr(b, e - b);
}
static Value findSub(XCtx &x, bool last) {
	if (!x.a.empty() && (x.a[0].type == ValueType::FUNCTION || x.a[0].type == ValueType::NATIVE_FUNCTION)) { // older find(lambda)
		x.declined = true;
		return Value::None();
	}
	x.argc(1, last ? 1 : 2);
	const string &sub = x.strArg(0, "sub");
	const string &s = x.str();
	long long start = x.a.size() > 1 ? x.intArg(1, "start") : 0;
	if (start < 0)
		start = std::max<long long>(0, (long long)s.size() + start);
	if (start > (long long)s.size())
		return Value::Int(-1);
	size_t p = last ? s.rfind(sub) : s.find(sub, start);
	return Value::Int(p == string::npos ? -1 : (long long)p);
}
static Value replaceN(XCtx &x, int mode) { // 0 all, 1 first, 2 last
	x.argc(2, 2);
	const string &from = x.strArg(0, "old");
	const string &to = x.strArg(1, "new");
	if (from.empty())
		x.fail<ValueError>(x.recv() + " cannot replace an empty string");
	string s = x.str();
	if (mode == 2) {
		size_t p = s.rfind(from);
		if (p != string::npos)
			s.replace(p, from.size(), to);
		return self(x, s);
	}
	string out;
	size_t at = 0;
	for (size_t p; (p = s.find(from, at)) != string::npos;) {
		out += s.substr(at, p - at) + to;
		at = p + from.size();
		if (mode == 1)
			break;
	}
	return self(x, out + s.substr(at));
}
static vector<string> wordsOf(const string &s, bool humps) { // split at non-alphanumerics and (humps) at camelCase boundaries
	vector<string> out;
	string cur;
	for (size_t i = 0; i < s.size(); i++) {
		unsigned char c = s[i];
		if (!std::isalnum(c)) {
			if (!cur.empty()) out.push_back(cur);
			cur.clear();
			continue;
		}
		if (humps && std::isupper(c) && !cur.empty()) {
			unsigned char p = cur.back();
			bool nextLower = i + 1 < s.size() && std::islower((unsigned char)s[i + 1]);
			if (std::islower(p) || std::isdigit(p) || (std::isupper(p) && nextLower)) {
				out.push_back(cur);
				cur.clear();
			}
		}
		cur += (char)c;
	}
	if (!cur.empty()) out.push_back(cur);
	return out;
}
static string lowerS(string s) { for (auto &c : s) c = (char)std::tolower((unsigned char)c); return s; }
static string joinCase(const string &s, const char *sep, bool camel) {
	string out;
	bool first = true;
	for (auto &w : wordsOf(s, true)) {
		string l = lowerS(w);
		if (camel && !first)
			l[0] = (char)std::toupper((unsigned char)l[0]);
		if (!camel && !first)
			out += sep;
		out += l;
		first = false;
	}
	return out;
}
static Value partitionBy(XCtx &x, bool last) {
	if (!x.a.empty() && (x.a[0].type == ValueType::FUNCTION || x.a[0].type == ValueType::NATIVE_FUNCTION)) { // older partition(lambda)
		x.declined = true;
		return Value::None();
	}
	x.argc(1, 1);
	const string &sep = x.strArg(0, "sep");
	if (sep.empty())
		x.fail<ValueError>(x.recv() + " needs a non-empty separator");
	const string &s = x.str();
	size_t p = last ? s.rfind(sep) : s.find(sep);
	if (p == string::npos)
		return Value::Tuple(last ? vector<Value>{S(""), S(""), S(s)} : vector<Value>{S(s), S(""), S("")});
	return Value::Tuple({S(s.substr(0, p)), S(sep), S(s.substr(p + sep.size()))});
}
// before(sub) / after(sub) / between(a, b): None when the marker is missing
static Value cut(XCtx &x, int kind) {
	x.argc(kind == 2 ? 2 : 1, kind == 2 ? 2 : 1);
	const string &s = x.str();
	const string &a = x.strArg(0, kind == 2 ? "start" : "sub");
	size_t p = s.find(a);
	if (p == string::npos)
		return Value::None();
	if (kind == 0)
		return S(s.substr(0, p));
	if (kind == 1)
		return S(s.substr(p + a.size()));
	const string &b = x.strArg(1, "end");
	size_t from = p + a.size(), q = s.find(b, from);
	return q == string::npos ? Value::None() : S(s.substr(from, q - from));
}
static Value toInt(XCtx &x) {
	x.argc(0, 1);
	long long base = x.a.empty() ? 10 : x.intArg(0, "base");
	if (base < 2 || base > 36)
		x.fail<ValueError>(x.recv() + " base must be between 2 and 36, got " + std::to_string(base));
	const string &s = x.str();
	auto bad = [&]() { x.fail<ValueError>("cannot convert " + reprOf(S(s)) + " to an int"); };
	if (s.empty() || isSp(s[0]) || isSp(s.back()))
		bad();
	errno = 0;
	char *end = nullptr;
	long long v = std::strtoll(s.c_str(), &end, (int)base);
	if (end != s.c_str() + s.size()) // also a NUL inside the text
		bad();
	if (errno == ERANGE) {
		if (base != 10)
			bad();
		return Value::BigInt(s[0] == '+' ? s.substr(1) : s);
	}
	return Value::Int(v);
}
static Value toFloat(XCtx &x) {
	x.argc(0, 0);
	const string &s = x.str();
	char *end = nullptr;
	double v = s.empty() || isSp(s[0]) ? 0 : std::strtod(s.c_str(), &end);
	if (s.empty() || isSp(s[0]) || end != s.c_str() + s.size() || isSp(s.back()))
		x.fail<ValueError>("cannot convert " + reprOf(S(s)) + " to a float");
	return Value::Float(v);
}
static Value levenshtein(XCtx &x) {
	x.argc(1, 1);
	const string &p = x.str(), &q = x.strArg(0, "other");
	vector<long long> prev(q.size() + 1), cur(q.size() + 1);
	for (size_t j = 0; j <= q.size(); j++) prev[j] = j;
	for (size_t i = 1; i <= p.size(); i++) {
		cur[0] = i;
		for (size_t j = 1; j <= q.size(); j++)
			cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + (p[i - 1] != q[j - 1])});
		prev = cur;
	}
	return Value::Int(prev[q.size()]);
}
static Value wrapText(XCtx &x) {
	x.argc(1, 1);
	long long w = x.intArg(0, "width");
	if (w <= 0)
		x.fail<ValueError>(x.recv() + " needs width > 0, got " + std::to_string(w));
	string out, line;
	std::istringstream in(x.str());
	for (string word; in >> word;) {
		if (!line.empty() && (long long)(line.size() + 1 + word.size()) > w) {
			out += line + "\n";
			line.clear();
		}
		line += (line.empty() ? "" : " ") + word;
	}
	return self(x, out + line);
}
static vector<string> splitLines(const string &s) {
	vector<string> out;
	size_t at = 0;
	while (at < s.size()) {
		size_t p = s.find('\n', at);
		string l = s.substr(at, p == string::npos ? string::npos : p - at);
		if (!l.empty() && l.back() == '\r')
			l.pop_back();
		out.push_back(l);
		if (p == string::npos)
			break;
		at = p + 1;
	}
	return out;
}
static Value unescape(XCtx &x) {
	x.argc(0, 0);
	const string &s = x.str();
	string out;
	for (size_t i = 0; i < s.size(); i++) {
		if (s[i] != '\\' || i + 1 == s.size()) {
			out += s[i];
			continue;
		}
		char c = s[++i];
		switch (c) {
		case 'n': out += '\n'; break;
		case 't': out += '\t'; break;
		case 'r': out += '\r'; break;
		case '0': out += '\0'; break;
		case 'x':
			if (i + 2 < s.size() + 0 && std::isxdigit((unsigned char)s[i + 1]) && std::isxdigit((unsigned char)s[i + 2])) {
				out += (char)std::stoi(s.substr(i + 1, 2), nullptr, 16);
				i += 2;
				break;
			}
			out += "\\x";
			break;
		case '\\': case '"': case '\'': out += c; break;
		default: out += '\\'; out += c;
		}
	}
	return self(x, out);
}

const XTable &extStringTable() {
	static const XTable t = {
		{"startswith", XF(x.argc(1, 1); return Value::Bool(x.str().rfind(x.strArg(0, "prefix"), 0) == 0);)},
		{"starts_with", XF(x.argc(1, 1); return Value::Bool(x.str().rfind(x.strArg(0, "prefix"), 0) == 0);)},
		{"ends_with", XF(x.argc(1, 1); const string &p = x.strArg(0, "suffix"); const string &s = x.str(); return Value::Bool(s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0);)},
		{"contains", XF(x.argc(1, 1); return Value::Bool(x.str().find(x.strArg(0, "sub")) != string::npos);)},
		{"pad_left", XF(return pad(x, 0);)},
		{"pad_right", XF(return pad(x, 1);)},
		{"zfill", XF(x.argc(1, 1); long long n = x.intArg(0, "width"); string s = x.str(); x.sizeCap(n); size_t sign = (!s.empty() && (s[0] == '-' || s[0] == '+')) ? 1 : 0;
			if (n > (long long)s.size()) s.insert(sign, string(n - s.size(), '0')); return self(x, s);)},
		{"repeat", XF(x.argc(1, 1); long long n = x.intArg(0, "n"); if (n < 0) x.fail<ValueError>(x.recv() + " needs n >= 0, got " + std::to_string(n));
			string s, o = x.str(); x.sizeCap(n, o.size()); for (long long i = 0; !o.empty() && i < n; i++) s += o; return self(x, s);)},
		{"isdigit", XF(return is_all(x, std::isdigit);)},
		{"is_digit", XF(return is_all(x, std::isdigit);)},
		{"is_alpha", XF(return is_all(x, std::isalpha);)},
		{"is_alnum", XF(return is_all(x, std::isalnum);)},
		{"isspace", XF(return is_all(x, std::isspace);)},
		{"is_space", XF(return is_all(x, std::isspace);)},
		{"is_upper", XF(return caseTest(x, true);)},
		{"is_lower", XF(return caseTest(x, false);)},
		{"isnumeric", XF(return isNumeric(x);)},
		{"is_numeric", XF(return isNumeric(x);)},
		{"title", XF(x.argc(0, 0); string s = x.str(); bool start = true; for (auto &c : s) { c = (char)(start ? std::toupper((unsigned char)c) : std::tolower((unsigned char)c)); start = !std::isalnum((unsigned char)c); } return self(x, s);)},
		{"swapcase", XF(x.argc(0, 0); string s = x.str(); for (auto &c : s) c = (char)(std::isupper((unsigned char)c) ? std::tolower((unsigned char)c) : std::toupper((unsigned char)c)); return self(x, s);)},
		{"trim", XF(return self(x, trimWith(x, true, true));)},
		{"trim_left", XF(return self(x, trimWith(x, true, false));)},
		{"trim_right", XF(return self(x, trimWith(x, false, true));)},
		{"remove_prefix", XF(x.argc(1, 1); const string &p = x.strArg(0, "prefix"); string s = x.str(); if (s.rfind(p, 0) == 0) s = s.substr(p.size()); return self(x, s);)},
		{"remove_suffix", XF(x.argc(1, 1); const string &p = x.strArg(0, "suffix"); string s = x.str(); if (s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0) s.resize(s.size() - p.size()); return self(x, s);)},
		{"find", XF(return findSub(x, false);)},
		{"rfind", XF(return findSub(x, true);)},
		{"replace", XF(return replaceN(x, 0);)},
		{"replace_first", XF(return replaceN(x, 1);)},
		{"replace_last", XF(return replaceN(x, 2);)},
		{"lines", XF(x.argc(0, 0); vector<Value> out; for (auto &l : splitLines(x.str())) out.push_back(S(l)); return Value::List(out);)},
		{"words", XF(x.argc(0, 0); vector<Value> out; std::istringstream in(x.str()); for (string w; in >> w;) out.push_back(S(w)); return Value::List(out);)},
		{"char_codes", XF(x.argc(0, 0); vector<Value> out; for (unsigned char c : x.str()) out.push_back(Value::Int(c)); return Value::List(out);)},
		{"bytes", XF(x.argc(0, 0); vector<Value> out; for (unsigned char c : x.str()) out.push_back(Value::Int(c)); return Value::List(out);)},
		{"insert", XF(x.argc(2, 2); long long i = x.intArg(0, "index"); const string &piece = x.strArg(1, "text"); string s = x.str(); long long n = s.size();
			if (i < 0) i += n; if (i < 0 || i > n) x.fail<IndexError>(x.recv() + " index " + std::to_string(x.a[0].iVal) + " is out of range for a string of " + std::to_string(n)); s.insert(i, piece); return self(x, s);)},
		{"remove", XF(x.argc(1, 1); const string &sub = x.strArg(0, "sub"); string s = x.str(); size_t p = s.find(sub);
			if (p == string::npos) x.fail<ValueError>("string.remove(sub): " + reprOf(x.a[0]) + " not in string"); s.erase(p, sub.size()); return self(x, s);)},
		{"truncate", XF(x.argc(1, 2); long long n = x.intArg(0, "n"); if (n < 0) x.fail<ValueError>(x.recv() + " needs n >= 0, got " + std::to_string(n));
			string e = x.a.size() > 1 ? x.strArg(1, "ellipsis") : "..."; string s = x.str();
			if ((long long)s.size() > n) s = n < (long long)e.size() ? e.substr(0, n) : s.substr(0, n - e.size()) + e; return self(x, s);)},
		{"wrap", XF(return wrapText(x);)},
		{"indent", XF(x.argc(1, 2); long long n = x.intArg(0, "n"); if (n < 0) x.fail<ValueError>(x.recv() + " needs n >= 0, got " + std::to_string(n));
			x.sizeCap(n);
			string pre(n, padChar(x, 1)), out; for (auto &l : splitLines(x.str())) out += (l.empty() ? "" : pre) + l + "\n"; if (!x.str().empty() && x.str().back() != '\n') out.pop_back(); return self(x, out);)},
		{"dedent", XF(x.argc(0, 0); auto ls = splitLines(x.str()); size_t common = string::npos;
			for (auto &l : ls) { size_t k = l.find_first_not_of(" \t"); if (k != string::npos) common = std::min(common, k); }
			string out; for (size_t i = 0; i < ls.size(); i++) { out += ls[i].size() >= common && common != string::npos ? ls[i].substr(common) : (common == string::npos ? "" : ls[i]); if (i + 1 < ls.size()) out += '\n'; }
			if (!x.str().empty() && x.str().back() == '\n') out += '\n'; return self(x, out);)},
		{"squeeze", XF(x.argc(0, 0); string out; bool sp = false; for (char c : x.str()) { if (isSp(c)) { if (!sp) out += ' '; sp = true; } else { out += c; sp = false; } } return self(x, out);)},
		{"is_palindrome", XF(x.argc(0, 0); string piece; for (unsigned char c : x.str()) if (std::isalnum(c)) piece += (char)std::tolower(c); return Value::Bool(std::equal(piece.begin(), piece.begin() + piece.size() / 2, piece.rbegin()));)},
		{"common_prefix", XF(x.argc(1, 1); const string &o = x.strArg(0, "other"); const string &s = x.str(); size_t i = 0; while (i < s.size() && i < o.size() && s[i] == o[i]) i++; return S(s.substr(0, i));)},
		{"levenshtein", XF(return levenshtein(x);)},
		{"to_int", XF(return toInt(x);)},
		{"to_float", XF(return toFloat(x);)},
		{"between", XF(return cut(x, 2);)},
		{"before", XF(return cut(x, 0);)},
		{"after", XF(return cut(x, 1);)},
		{"partition", XF(return partitionBy(x, false);)},
		{"rpartition", XF(return partitionBy(x, true);)},
		{"split_at", XF(x.argc(1, 1); long long i = x.intArg(0, "index"); const string &s = x.str(); long long n = s.size(); long long k = i < 0 ? i + n : i;
			if (k < 0 || k > n) x.fail<IndexError>(x.recv() + " index " + std::to_string(i) + " is out of range for a string of " + std::to_string(n)); return Value::Tuple({S(s.substr(0, k)), S(s.substr(k))});)},
		{"snake_case", XF(x.argc(0, 0); return self(x, joinCase(x.str(), "_", false));)},
		{"kebab_case", XF(x.argc(0, 0); return self(x, joinCase(x.str(), "-", false));)},
		{"camel_case", XF(x.argc(0, 0); return self(x, joinCase(x.str(), "", true));)},
		{"slug", XF(x.argc(0, 0); string out; for (auto &w : wordsOf(x.str(), false)) out += (out.empty() ? "" : "-") + lowerS(w); return self(x, out);)},
		{"escape", XF(x.argc(0, 0); string out; for (char c : x.str()) { switch (c) { case '\n': out += "\\n"; break; case '\t': out += "\\t"; break; case '\r': out += "\\r"; break; case '\\': out += "\\\\"; break; case '"': out += "\\\""; break; default: out += c; } } return self(x, out);)},
		{"unescape", XF(return unescape(x);)},
	};
	return t;
}
