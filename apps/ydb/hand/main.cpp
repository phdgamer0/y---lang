// Hand-written C++17 version of apps/ydb/src/*.ymm: the same small SQL database (lexer, recursive-descent parser, planner with index
// lookups and hash joins, grouping, stable merge sort, undo log, JSON-lines save files, dot commands, `--bench N`).
// Differs from the program:
//  * Values are a tagged struct (NULL, INT as int64, REAL, TEXT, BOOL). Where the program's int results would be a bigint they are
//    promoted to the nearest REAL (the VM does this when a bigint goes into the union `int | float | str | bool | None`, so `9223372036854775807 + 1`
//    is 9.223372036854776e+18); where the program puts a bigint into a typed `int` (SUM overflow, LIMIT/OFFSET beyond int64, SUBSTR
//    bounds, ROUND digits) the program dies with a TypeError, and this version dies the same way: stdout so far, a one-line message
//    on stderr, status 1. Other uncaught errors of the program (ValueError for REPLACE(x, '', y), int() of inf or nan, IndexError of
//    `.save` without a file, a Json.stringify of nan or inf, malformed JSON in `.open`) are imitated in the same way; the text
//    of those stderr messages is short, not the VM's report.
//  * The keys of indexes, groups and DISTINCT are a small struct (kind, int64, bits of a double, text) instead of the program's
//    text; the two are equal for the same pairs of values (1 and 1.0 are one key). Rows of a single-table SELECT are pointers to
//    the stored rows, not copies.
//  * The recursion limit of the VM (20000 nested calls: an expression nested about 2400 parentheses deep) is not imitated.
//  * Json.stringify / Json.parse for the save files are small own versions that write and read the same text.
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <iostream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <unistd.h>

using std::string;
using std::vector;

// ---------------------------------------------------------------- errors, output
struct SqlError { string message; };
struct Crash { string cls, message; };
[[noreturn]] static void sqlErr(string m) { throw SqlError{std::move(m)}; }
[[noreturn]] static void crash(string cls, string m) { throw Crash{std::move(cls), std::move(m)}; }

static string outText;
static void flushOut() { if (!outText.empty()) { std::fwrite(outText.data(), 1, outText.size(), stdout); outText.clear(); } std::fflush(stdout); }
static void println(const string &s) { outText += s; outText += '\n'; if (outText.size() > (1u << 16)) flushOut(); }

// ---------------------------------------------------------------- Random.Generator (as in apps/bourse/hand)
class Generator {
	uint32_t s0, s1, s2, s3;
	static uint32_t mix(uint64_t v) {
		uint32_t x = (uint32_t)v;
		x = ((x >> 16) ^ x) * 73244475u;
		x = ((x >> 16) ^ x) * 73244475u;
		return (x >> 16) ^ x;
	}
	static uint32_t rotl(uint32_t x, int k) { return (x << k) | (x >> (32 - k)); }

public:
	explicit Generator(int64_t seed) {
		uint64_t lo = (uint64_t)seed % 4294967296ull, hi = ((uint64_t)seed / 4294967296ull) % 4294967296ull;
		s0 = mix(lo + 1640531527ull);
		s1 = mix(hi + 3281063054ull + s0);
		s2 = mix(lo + hi + 4921594581ull + s1);
		s3 = mix(lo + 2 * hi + 6562126108ull + s2);
		if (!s0 && !s1 && !s2 && !s3) s0 = 1;
	}
	uint32_t next_u32() {
		uint32_t result = rotl(s1 * 5, 7) * 9;
		uint32_t t = s1 << 9;
		s2 ^= s0; s3 ^= s1; s1 ^= s2; s0 ^= s3; s2 ^= t;
		s3 = rotl(s3, 11);
		return result;
	}
	int64_t below(int64_t n) {
		uint64_t limit = 4294967296ull - 4294967296ull % n;
		uint32_t u = next_u32();
		while (u >= limit) u = next_u32();
		return u % n;
	}
};

// ---------------------------------------------------------------- text helpers
static bool isSp(char c) { return c == ' ' || (c >= 9 && c <= 13); }
static bool isDigitC(char c) { return c >= '0' && c <= '9'; }
static bool isAlphaC(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static string trimmed(const string &s) {
	size_t b = 0, e = s.size();
	while (b < e && isSp(s[b])) b++;
	while (e > b && isSp(s[e - 1])) e--;
	return s.substr(b, e - b);
}
static string trimmedRight(const string &s) {
	size_t e = s.size();
	while (e > 0 && isSp(s[e - 1])) e--;
	return s.substr(0, e);
}
static string lowered(string s) { for (auto &c : s) if (c >= 'A' && c <= 'Z') c += 32; return s; }
static string uppered(string s) { for (auto &c : s) if (c >= 'a' && c <= 'z') c -= 32; return s; }
static string padLeft(const string &s, size_t w) { return s.size() >= w ? s : string(w - s.size(), ' ') + s; }
static string padRight(const string &s, size_t w) { return s.size() >= w ? s : s + string(w - s.size(), ' '); }
static string joinWith(const vector<string> &v, const string &sep) {
	string r;
	for (size_t i = 0; i < v.size(); i++) { if (i) r += sep; r += v[i]; }
	return r;
}
static vector<string> splitWords(const string &s) {
	vector<string> v;
	size_t i = 0;
	while (i < s.size()) {
		while (i < s.size() && isSp(s[i])) i++;
		size_t b = i;
		while (i < s.size() && !isSp(s[i])) i++;
		if (i > b) v.push_back(s.substr(b, i - b));
	}
	return v;
}
static string replacedAll(const string &s, const string &from, const string &to) {
	string r;
	size_t i = 0, at;
	while ((at = s.find(from, i)) != string::npos) { r += s.substr(i, at - i); r += to; i = at + from.size(); }
	return r + s.substr(i);
}
static vector<string> readLines(std::istream &in) { // the text up to each "\n"; a last line without one counts
	string all((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	vector<string> v;
	size_t from = 0;
	while (from < all.size()) {
		size_t at = all.find('\n', from);
		if (at == string::npos) { v.push_back(all.substr(from)); break; }
		v.push_back(all.substr(from, at - from));
		from = at + 1;
	}
	return v;
}
// int(str) / float(str) of the runtime (include/ylang/conv_parse.hpp)
static int parseInt(const string &text, long long &out, string *digits = nullptr, bool *neg = nullptr) {
	size_t b = text.find_first_not_of(" \t\n\r\v\f");
	if (b == string::npos) return 0;
	size_t e = text.find_last_not_of(" \t\n\r\v\f") + 1;
	string t = text.substr(b, e - b);
	bool n = t[0] == '-';
	if (t[0] == '-' || t[0] == '+') t.erase(0, 1);
	if (t.empty() || t.find_first_not_of("0123456789") != string::npos) return 0;
	try { out = std::stoll((n ? "-" : "") + t); return 1; } catch (...) {}
	if (digits) *digits = t;
	if (neg) *neg = n;
	return 2;
}
static bool parseFloat(const string &text, double &out) {
	size_t b = text.find_first_not_of(" \t\n\r\v\f");
	if (b == string::npos) return false;
	size_t e = text.find_last_not_of(" \t\n\r\v\f") + 1;
	string t = text.substr(b, e - b);
	if (t.find_first_of("xXpP") != string::npos) return false;
	char *end = nullptr;
	out = std::strtod(t.c_str(), &end);
	return end == t.c_str() + t.size();
}
// the shortest text that reads back as the same double; whole numbers keep ".0"
static string formatNumber(double val) {
	if (std::isnan(val)) return "nan";
	if (std::isinf(val)) return val < 0 ? "-inf" : "inf";
	char sb[40];
	auto r = std::to_chars(sb, sb + sizeof sb, val, std::chars_format::scientific);
	const char *q = sb;
	bool neg = *q == '-';
	if (neg) q++;
	char dg[24];
	int nd = 0;
	for (; q < r.ptr && *q != 'e'; q++) if (*q >= '0' && *q <= '9' && nd < 20) dg[nd++] = *q;
	int e10 = 0;
	if (q < r.ptr && *q == 'e') e10 = std::atoi(string(q + 1, (size_t)(r.ptr - (q + 1))).c_str());
	string out;
	if (neg) out += '-';
	if (e10 >= -5 && e10 < 16) {
		if (e10 >= 0) {
			if (nd <= e10 + 1) { out.append(dg, nd); out.append(e10 + 1 - nd, '0'); out += ".0"; }
			else { out.append(dg, e10 + 1); out += '.'; out.append(dg + e10 + 1, nd - e10 - 1); }
		} else { out += "0."; out.append(-e10 - 1, '0'); out.append(dg, nd); }
	} else {
		out += dg[0];
		if (nd > 1) { out += '.'; out.append(dg + 1, nd - 1); }
		out += 'e';
		out += e10 < 0 ? '-' : '+';
		int ae = e10 < 0 ? -e10 : e10;
		if (ae < 10) out += '0';
		out += std::to_string(ae);
	}
	return out;
}

// ---------------------------------------------------------------- values
struct Value {
	enum Kind : uint8_t { NUL, INT, REAL, TEXT, BOOL } k = NUL;
	union { int64_t i; double d; bool b; };
	string s;
	Value() : i(0) {}
	static Value Int(int64_t v) { Value x; x.k = INT; x.i = v; return x; }
	static Value Real(double v) { Value x; x.k = REAL; x.d = v; return x; }
	static Value Text(string v) { Value x; x.k = TEXT; x.s = std::move(v); return x; }
	static Value Bool(bool v) { Value x; x.k = BOOL; x.b = v; return x; }
};
// an int result of 128 bits: an int64, or (where the program would hold a bigint) the nearest REAL
static Value fromWide(__int128 v) { return v >= INT64_MIN && v <= INT64_MAX ? Value::Int((int64_t)v) : Value::Real((double)v); }
static const char *typeName(const Value &v) {
	switch (v.k) { case Value::INT: return "INT"; case Value::REAL: return "REAL"; case Value::TEXT: return "TEXT"; case Value::BOOL: return "BOOL"; default: return "NULL"; }
}
static string show(const Value &v) {
	switch (v.k) {
	case Value::TEXT: return v.s;
	case Value::BOOL: return v.b ? "true" : "false";
	case Value::NUL: return "NULL";
	case Value::INT: return std::to_string(v.i);
	default: return formatNumber(v.d);
	}
}
// int(f) of a float: the int64, or a REAL again where the program would hold a bigint; inf and nan are errors
static Value intOfFloat(double f) {
	if (std::isnan(f)) crash("ValueError", "Cannot convert nan to int");
	if (std::isinf(f)) crash("OverflowError", string("Cannot convert ") + (f < 0 ? "-inf" : "inf") + " to int");
	if (f >= -9223372036854775808.0 && f < 9223372036854775808.0) return Value::Int((int64_t)f);
	return Value::Real(std::trunc(f));
}
// the same int, as an int64 for a typed place; a bigint there is the program's TypeError
static int64_t intOfFloatTyped(double f, const char *what) {
	Value v = intOfFloat(f);
	if (v.k != Value::INT) crash("TypeError", what);
	return v.i;
}
static double number(const Value &v, const string &what) {
	if (v.k == Value::INT) return (double)v.i;
	if (v.k == Value::REAL) return v.d;
	sqlErr(what + " needs a number, got " + typeName(v));
}
// the key of indexes, groups and DISTINCT: equal for equal values (1 and 1.0 are the same number)
struct Key {
	uint8_t k = 0;
	int64_t i = 0;
	string s;
	bool operator==(const Key &o) const { return k == o.k && i == o.i && s == o.s; }
};
struct KeyHash {
	size_t operator()(const Key &x) const {
		size_t h = std::hash<int64_t>()(x.i * 31 + x.k);
		if (!x.s.empty()) h ^= std::hash<string>()(x.s) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
		return h;
	}
};
typedef vector<Key> Keys;
struct KeysHash {
	size_t operator()(const Keys &v) const {
		size_t h = 1469598103934665603ull;
		for (auto &x : v) h = (h ^ KeyHash()(x)) * 1099511628211ull;
		return h;
	}
};
static Key keyOf(const Value &v) {
	Key x;
	switch (v.k) {
	case Value::INT: x.k = 2; x.i = v.i; break;
	case Value::REAL: {
		double f = v.d;
		if (std::isnan(f)) crash("ValueError", "Cannot convert nan to int");
		if (std::isinf(f)) crash("OverflowError", string("Cannot convert ") + (f < 0 ? "-inf" : "inf") + " to int");
		if (f >= -9223372036854775808.0 && f < 9223372036854775808.0 && f == std::trunc(f)) { x.k = 2; x.i = (int64_t)f; }
		else { x.k = 3; std::memcpy(&x.i, &f, 8); }
		break;
	}
	case Value::TEXT: x.k = 4; x.s = v.s; break;
	case Value::BOOL: x.k = 1; x.i = v.b; break;
	default: break;
	}
	return x;
}
static int rank(const Value &v) {
	switch (v.k) { case Value::NUL: return 0; case Value::BOOL: return 1; case Value::TEXT: return 3; default: return 2; }
}
static int compare(const Value &a, const Value &b) {
	int ra = rank(a), rb = rank(b);
	if (ra != rb) return ra < rb ? -1 : 1;
	if (a.k == Value::INT && b.k == Value::INT) return a.i < b.i ? -1 : (a.i > b.i ? 1 : 0);
	if (a.k == Value::TEXT) { int c = a.s.compare(b.s); return c < 0 ? -1 : (c > 0 ? 1 : 0); }
	if (a.k == Value::BOOL) return (int)a.b - (int)b.b;
	if (a.k == Value::NUL) return 0;
	double x = number(a, "comparison"), y = number(b, "comparison");
	return x < y ? -1 : (x > y ? 1 : 0);
}
static bool truth(const Value &v) {
	if (v.k == Value::BOOL) return v.b;
	if (v.k == Value::NUL) return false;
	if (v.k == Value::INT) return v.i != 0;
	sqlErr(string("a condition must be BOOL, got ") + typeName(v));
}
static Value castTo(const Value &v, const string &kind) {
	if (v.k == Value::NUL) return Value();
	if (kind == "TEXT") return Value::Text(show(v));
	if (kind == "INT") {
		if (v.k == Value::INT) return v;
		if (v.k == Value::REAL) return intOfFloat(v.d);
		if (v.k == Value::BOOL) return Value::Int(v.b);
		long long n;
		string digits;
		bool neg;
		int r = parseInt(trimmed(v.s), n, &digits, &neg);
		if (r == 0) sqlErr("cannot turn '" + v.s + "' into INT");
		if (r == 1) return Value::Int(n);
		return Value::Real(std::strtod(((neg ? "-" : "") + digits).c_str(), nullptr));
	}
	if (kind == "REAL") {
		if (v.k == Value::TEXT) {
			double d;
			if (!parseFloat(trimmed(v.s), d)) sqlErr("cannot turn '" + v.s + "' into REAL");
			return Value::Real(d);
		}
		if (v.k == Value::BOOL) return Value::Real(v.b ? 1.0 : 0.0);
		return Value::Real(number(v, "CAST"));
	}
	if (kind == "BOOL") {
		if (v.k == Value::BOOL) return v;
		if (v.k == Value::TEXT) {
			string l = lowered(v.s);
			if (l == "true" || l == "t" || l == "yes" || l == "1") return Value::Bool(true);
			if (l == "false" || l == "f" || l == "no" || l == "0") return Value::Bool(false);
			sqlErr("cannot turn '" + v.s + "' into BOOL");
		}
		return Value::Bool(number(v, "CAST") != 0.0);
	}
	sqlErr("unknown type " + kind);
}
// a value stored in a column: an INT fits a REAL column, everything else must match
static Value storeAs(Value v, const string &kind, const string &column) {
	if (v.k == Value::NUL) return v;
	if (kind == "REAL" && v.k == Value::INT) return Value::Real((double)v.i);
	if (kind != typeName(v)) sqlErr("column " + column + " is " + kind + ", got " + typeName(v) + " " + show(v));
	return v;
}
static bool like(const string &text, const string &pattern) {
	size_t i = 0, j = 0, mark = 0;
	long star = -1;
	size_t n = text.size(), m = pattern.size();
	while (i < n) {
		if (j < m && pattern[j] == '%') { star = (long)j; mark = i; j++; }
		else if (j < m && (pattern[j] == '_' || pattern[j] == text[i])) { i++; j++; }
		else if (star >= 0) { j = star + 1; mark++; i = mark; }
		else return false;
	}
	while (j < m && pattern[j] == '%') j++;
	return j == m;
}
// round() of the runtime: digits given and >= 0 is a float, below 0 an int while it fits
static Value roundHalfAway(double v, int64_t digits) {
	if (!std::isfinite(v)) crash("ValueError", "round() needs a finite number");
	if (digits >= 0) {
		double p = std::pow(10.0, (double)std::min<int64_t>(digits, 300)), scaled = v * p;
		return Value::Real(std::fabs(scaled) < 4503599627370496.0 ? std::round(scaled) / p : v);
	}
	double p = std::pow(10.0, (double)std::min<int64_t>(std::max<int64_t>(-digits, 0), 300));
	double r = std::round(v / p) * p;
	if (std::fabs(r) < 9.2e18) return Value::Int((int64_t)r);
	return Value::Real(r);
}

// ---------------------------------------------------------------- lexer
enum TK { WORD, NAME, NUMBER, TEXTT, OP, END };
struct Token {
	TK kind;
	string text, upper;
	int64_t at;
	string describe() const { return kind == END ? "the end" : "'" + text + "'"; }
};
static vector<Token> tokenize(const string &sql) {
	vector<Token> out;
	size_t i = 0, n = sql.size();
	while (i < n) {
		char c = sql[i];
		if (isSp(c)) { i++; continue; }
		if (c == '-' && i + 1 < n && sql[i + 1] == '-') { while (i < n && sql[i] != '\n') i++; continue; }
		size_t start = i;
		if (isAlphaC(c) || c == '_') {
			while (i < n && (isAlphaC(sql[i]) || isDigitC(sql[i]) || sql[i] == '_')) i++;
			string t = sql.substr(start, i - start);
			out.push_back(Token{WORD, t, uppered(t), (int64_t)start});
		} else if (isDigitC(c) || (c == '.' && i + 1 < n && isDigitC(sql[i + 1]))) {
			while (i < n && (isDigitC(sql[i]) || sql[i] == '.')) i++;
			if (i < n && (sql[i] == 'e' || sql[i] == 'E')) {
				i++;
				if (i < n && (sql[i] == '+' || sql[i] == '-')) i++;
				while (i < n && isDigitC(sql[i])) i++;
			}
			out.push_back(Token{NUMBER, sql.substr(start, i - start), "", (int64_t)start});
		} else if (c == '\'') {
			string text;
			i++;
			for (;;) {
				if (i >= n) sqlErr("unterminated text at " + std::to_string(start + 1));
				if (sql[i] == '\'') {
					if (i + 1 < n && sql[i + 1] == '\'') { text += '\''; i += 2; continue; }
					break;
				}
				text += sql[i];
				i++;
			}
			i++;
			out.push_back(Token{TEXTT, text, "", (int64_t)start});
		} else if (c == '"') {
			size_t end = sql.find('"', i + 1);
			if (end == string::npos) sqlErr("unterminated name at " + std::to_string(start + 1));
			out.push_back(Token{NAME, sql.substr(i + 1, end - i - 1), "", (int64_t)start});
			i = end + 1;
		} else {
			string two = sql.substr(i, 2);
			if (two == "<=" || two == ">=" || two == "<>" || two == "!=" || two == "||") { i += 2; out.push_back(Token{OP, two, "", (int64_t)start}); }
			else if (std::strchr("+-*/%(),.;=<>", c) && c != 0) { i++; out.push_back(Token{OP, string(1, c), "", (int64_t)start}); }
			else sqlErr("unexpected character '" + string(1, c) + "' at " + std::to_string(start + 1));
		}
	}
	out.push_back(Token{END, "", "", (int64_t)n});
	return out;
}

// ---------------------------------------------------------------- expressions
struct Scope {
	vector<std::pair<string, string>> names;
	void add(const string &t, const string &c) { names.push_back({t, c}); }
	int find(const string &table, const string &column) const {
		int hit = -1;
		for (size_t i = 0; i < names.size(); i++)
			if (names[i].second == column && (table.empty() || names[i].first == table)) {
				if (hit >= 0) sqlErr("column " + column + " is ambiguous");
				hit = (int)i;
			}
		if (hit < 0) sqlErr(table.empty() ? "no column " + column : "no column " + table + "." + column);
		return hit;
	}
};
struct Aggregate;
struct Expr;
typedef std::shared_ptr<Expr> ExprP;
enum EK { E_EXPR, E_LITERAL, E_COLUMN, E_UNARY, E_BINARY, E_INLIST, E_CASE, E_CAST, E_CALL, E_AGG, E_STAR };
struct Expr {
	EK kind = E_EXPR;
	virtual ~Expr() {}
	virtual Value eval(const Value *row) = 0;
	virtual vector<Expr *> kids() { return {}; }
	virtual void bind(const Scope &scope) { for (Expr *k : kids()) k->bind(scope); }
	virtual string sql() { return "?"; }
	virtual void aggregates(vector<Aggregate *> &into) { for (Expr *k : kids()) k->aggregates(into); }
};
struct Literal : Expr {
	Value value;
	explicit Literal(Value v) : value(std::move(v)) { kind = E_LITERAL; }
	Value eval(const Value *) override { return value; }
	string sql() override { return value.k == Value::TEXT ? "'" + show(value) + "'" : show(value); }
};
struct Column : Expr {
	string table, name;
	int slot = -1;
	Column(string t, string n) : table(std::move(t)), name(std::move(n)) { kind = E_COLUMN; }
	void bind(const Scope &scope) override { slot = scope.find(table, name); }
	Value eval(const Value *row) override { return row[slot]; }
	string sql() override { return table.empty() ? name : table + "." + name; }
};
struct Star : Expr {
	string table;
	explicit Star(string t) : table(std::move(t)) { kind = E_STAR; }
	Value eval(const Value *) override { crash("NotImplementedError", "eval"); }
};
struct Unary : Expr {
	string op;
	ExprP arg;
	enum { NOT, ISNULL, ISNOTNULL, NEG } code;
	Unary(string o, ExprP a) : op(std::move(o)), arg(std::move(a)) {
		kind = E_UNARY;
		code = op == "NOT" ? NOT : op == "IS NULL" ? ISNULL : op == "IS NOT NULL" ? ISNOTNULL : NEG;
	}
	vector<Expr *> kids() override { return {arg.get()}; }
	string sql() override { return "(" + op + " " + arg->sql() + ")"; }
	Value eval(const Value *row) override {
		Value v = arg->eval(row);
		if (code == ISNULL) return Value::Bool(v.k == Value::NUL);
		if (code == ISNOTNULL) return Value::Bool(v.k != Value::NUL);
		if (v.k == Value::NUL) return Value();
		if (code == NOT) return Value::Bool(!truth(v));
		if (v.k == Value::INT) return fromWide(-(__int128)v.i);
		return Value::Real(-number(v, "-"));
	}
};
static Value arithmetic(char op, const Value &a, const Value &b) {
	if (a.k == Value::INT && b.k == Value::INT) {
		switch (op) {
		case '+': return fromWide((__int128)a.i + b.i);
		case '-': return fromWide((__int128)a.i - b.i);
		case '*': return fromWide((__int128)a.i * b.i);
		case '/': {
			if (b.i == 0) sqlErr("division by zero");
			__int128 q = (__int128)a.i / b.i;
			if (((__int128)a.i % b.i != 0) && ((a.i < 0) != (b.i < 0))) q--;
			return fromWide(q);
		}
		default: {
			if (b.i == 0) sqlErr("division by zero");
			if (b.i == -1) return Value::Int(0);
			int64_t r = a.i % b.i;
			if (r != 0 && ((r < 0) != (b.i < 0))) r += b.i;
			return Value::Int(r);
		}
		}
	}
	double x = number(a, string(1, op)), y = number(b, string(1, op));
	switch (op) {
	case '+': return Value::Real(x + y);
	case '-': return Value::Real(x - y);
	case '*': return Value::Real(x * y);
	case '/':
		if (y == 0.0) sqlErr("division by zero");
		return Value::Real(x / y);
	default: sqlErr(string(1, op) + " needs INT operands");
	}
}
struct Binary : Expr {
	string op;
	ExprP left, right;
	enum { AND, OR, EQ, NE, LT, LE, GT, GE, CONCAT, LIKE, ARITH } code;
	Binary(string o, ExprP l, ExprP r) : op(std::move(o)), left(std::move(l)), right(std::move(r)) {
		kind = E_BINARY;
		code = op == "AND" ? AND : op == "OR" ? OR : op == "=" ? EQ : op == "<>" ? NE : op == "<" ? LT : op == "<=" ? LE : op == ">" ? GT : op == ">=" ? GE : op == "||" ? CONCAT : op == "LIKE" ? LIKE : ARITH;
	}
	vector<Expr *> kids() override { return {left.get(), right.get()}; }
	string sql() override { return "(" + left->sql() + " " + op + " " + right->sql() + ")"; }
	Value eval(const Value *row) override {
		Value a = left->eval(row);
		if (code == AND) {
			if (a.k != Value::NUL && !truth(a)) return Value::Bool(false);
			Value b = right->eval(row);
			if (b.k != Value::NUL && !truth(b)) return Value::Bool(false);
			return a.k == Value::NUL || b.k == Value::NUL ? Value() : Value::Bool(true);
		}
		if (code == OR) {
			if (a.k != Value::NUL && truth(a)) return Value::Bool(true);
			Value b = right->eval(row);
			if (b.k != Value::NUL && truth(b)) return Value::Bool(true);
			return a.k == Value::NUL || b.k == Value::NUL ? Value() : Value::Bool(false);
		}
		Value b = right->eval(row);
		if (a.k == Value::NUL || b.k == Value::NUL) return Value();
		switch (code) {
		case EQ: return Value::Bool(compare(a, b) == 0);
		case NE: return Value::Bool(compare(a, b) != 0);
		case LT: return Value::Bool(compare(a, b) < 0);
		case LE: return Value::Bool(compare(a, b) <= 0);
		case GT: return Value::Bool(compare(a, b) > 0);
		case GE: return Value::Bool(compare(a, b) >= 0);
		case CONCAT: return Value::Text(show(a) + show(b));
		case LIKE: return Value::Bool(like(lowered(show(a)), lowered(show(b))));
		default: return arithmetic(op[0], a, b);
		}
	}
};
struct InList : Expr {
	ExprP arg;
	vector<ExprP> items;
	bool negated;
	InList(ExprP a, vector<ExprP> i, bool n) : arg(std::move(a)), items(std::move(i)), negated(n) { kind = E_INLIST; }
	vector<Expr *> kids() override { vector<Expr *> k{arg.get()}; for (auto &i : items) k.push_back(i.get()); return k; }
	string sql() override {
		vector<string> parts;
		for (auto &e : items) parts.push_back(e->sql());
		return "(" + arg->sql() + " " + (negated ? "NOT IN" : "IN") + " (" + joinWith(parts, ", ") + "))";
	}
	Value eval(const Value *row) override {
		Value v = arg->eval(row);
		if (v.k == Value::NUL) return Value();
		bool unknown = false;
		for (auto &item : items) {
			Value w = item->eval(row);
			if (w.k == Value::NUL) { unknown = true; continue; }
			if (compare(v, w) == 0) return Value::Bool(!negated);
		}
		return unknown ? Value() : Value::Bool(negated);
	}
};
struct Case : Expr {
	vector<ExprP> whens, thens;
	ExprP other;
	Case(vector<ExprP> w, vector<ExprP> t, ExprP o) : whens(std::move(w)), thens(std::move(t)), other(std::move(o)) { kind = E_CASE; }
	vector<Expr *> kids() override {
		vector<Expr *> k;
		for (auto &e : whens) k.push_back(e.get());
		for (auto &e : thens) k.push_back(e.get());
		k.push_back(other.get());
		return k;
	}
	string sql() override { return "CASE"; }
	Value eval(const Value *row) override {
		for (size_t i = 0; i < whens.size(); i++) if (truth(whens[i]->eval(row))) return thens[i]->eval(row);
		return other->eval(row);
	}
};
struct Cast : Expr {
	ExprP arg;
	string to;
	Cast(ExprP a, string k) : arg(std::move(a)), to(std::move(k)) { kind = E_CAST; }
	vector<Expr *> kids() override { return {arg.get()}; }
	string sql() override { return "CAST(" + arg->sql() + " AS " + to + ")"; }
	Value eval(const Value *row) override { return castTo(arg->eval(row), to); }
};
struct Arity { int lo, hi; };
static const std::map<string, Arity> &arityTable() {
	static const std::map<string, Arity> t = {{"LENGTH", {1, 1}}, {"UPPER", {1, 1}}, {"LOWER", {1, 1}}, {"TRIM", {1, 1}}, {"ABS", {1, 1}}, {"ROUND", {1, 2}}, {"SUBSTR", {2, 3}},
											  {"REPLACE", {3, 3}}, {"NULLIF", {2, 2}}, {"COALESCE", {1, 20}}, {"TYPEOF", {1, 1}}};
	return t;
}
struct Call : Expr {
	string name;
	vector<ExprP> args;
	Call(string n, vector<ExprP> a) : name(std::move(n)), args(std::move(a)) {
		kind = E_CALL;
		auto it = arityTable().find(name);
		if (it == arityTable().end()) sqlErr("no function " + name);
		if ((int)args.size() < it->second.lo || (int)args.size() > it->second.hi)
			sqlErr(name + " takes " + std::to_string(it->second.lo) + " to " + std::to_string(it->second.hi) + " arguments, got " + std::to_string(args.size()));
	}
	vector<Expr *> kids() override { vector<Expr *> k; for (auto &a : args) k.push_back(a.get()); return k; }
	string sql() override {
		vector<string> parts;
		for (auto &a : args) parts.push_back(a->sql());
		return name + "(" + joinWith(parts, ", ") + ")";
	}
	Value eval(const Value *row) override {
		vector<Value> vals;
		vals.reserve(args.size());
		for (auto &a : args) vals.push_back(a->eval(row));
		if (name == "COALESCE") {
			for (auto &v : vals) if (v.k != Value::NUL) return v;
			return Value();
		}
		for (auto &v : vals) if (v.k == Value::NUL) return Value();
		if (name == "LENGTH") return Value::Int((int64_t)show(vals[0]).size());
		if (name == "UPPER") return Value::Text(uppered(show(vals[0])));
		if (name == "LOWER") return Value::Text(lowered(show(vals[0])));
		if (name == "TRIM") return Value::Text(trimmed(show(vals[0])));
		if (name == "ABS") {
			if (vals[0].k == Value::INT) return fromWide(vals[0].i < 0 ? -(__int128)vals[0].i : (__int128)vals[0].i);
			return Value::Real(std::fabs(number(vals[0], "ABS")));
		}
		if (name == "ROUND") {
			double x = number(vals[0], "ROUND");
			int64_t digits = 0;
			if (vals.size() > 1) digits = intOfFloatTyped(number(vals[1], "ROUND"), "round() needs an integer for 'digits', got a value of another type");
			return roundHalfAway(x, digits);
		}
		if (name == "SUBSTR") {
			string s = show(vals[0]);
			Value f = intOfFloat(number(vals[1], "SUBSTR")); // int(...) - 1, then max(0, ...)
			int64_t from;
			if (f.k == Value::INT) from = f.i <= 1 ? 0 : f.i - 1;
			else if (f.d < 0) from = 0;
			else crash("TypeError", "Slice bounds and steps must be int, got bigint()");
			int64_t n = (int64_t)s.size();
			if (vals.size() < 3) return Value::Text(from >= n ? "" : s.substr(from));
			Value len = intOfFloat(number(vals[2], "SUBSTR"));
			if (len.k != Value::INT) crash("TypeError", "Slice bounds and steps must be int, got bigint()");
			__int128 end = (__int128)from + len.i;
			if (end > INT64_MAX) crash("TypeError", "Slice bounds and steps must be int, got bigint()");
			int64_t e = (int64_t)end;
			if (e < 0) e = std::max<int64_t>(0, e + n);
			if (e > n) e = n;
			if (from >= e) return Value::Text("");
			return Value::Text(s.substr(from, e - from));
		}
		if (name == "REPLACE") {
			string from = show(vals[1]);
			if (from.empty()) crash("ValueError", "string.replace() cannot replace an empty string");
			return Value::Text(replacedAll(show(vals[0]), from, show(vals[2])));
		}
		if (name == "NULLIF") return compare(vals[0], vals[1]) == 0 ? Value() : vals[0];
		return Value::Text(typeName(vals[0]));
	}
};
struct Aggregate : Expr {
	string name;
	ExprP arg;
	bool distinct;
	std::unordered_set<Key, KeyHash> seen;
	int64_t count = 0, ints = 0;
	double reals = 0.0;
	bool isReal = false;
	Value best;
	Aggregate(string n, ExprP a, bool d) : name(std::move(n)), arg(std::move(a)), distinct(d) { kind = E_AGG; }
	void reset() { seen.clear(); count = 0; ints = 0; reals = 0.0; isReal = false; best = Value(); }
	vector<Expr *> kids() override { return arg ? vector<Expr *>{arg.get()} : vector<Expr *>{}; }
	void aggregates(vector<Aggregate *> &into) override { into.push_back(this); }
	string sql() override {
		string inner = arg ? arg->sql() : "";
		return name + "(" + (distinct ? "DISTINCT " : "") + (inner.empty() ? "*" : inner) + ")";
	}
	void feed(const Value *row) {
		if (arg) {
			Value v = arg->eval(row);
			if (v.k == Value::NUL) return;
			if (distinct) {
				if (!seen.insert(keyOf(v)).second) return;
			}
			count++;
			if (name == "SUM" || name == "AVG") {
				if (v.k == Value::INT) {
					if (__builtin_add_overflow(ints, v.i, &ints)) crash("TypeError", "Cannot change type of locked field 'ints': it holds int(), got bigint()");
				} else { reals += number(v, name); isReal = true; }
			} else if (name == "MIN") { if (best.k == Value::NUL || compare(v, best) < 0) best = v; }
			else if (name == "MAX") { if (best.k == Value::NUL || compare(v, best) > 0) best = v; }
		} else count++;
	}
	Value eval(const Value *) override {
		if (name == "COUNT") return Value::Int(count);
		if (name == "SUM") {
			if (count == 0) return Value();
			return isReal ? Value::Real(reals + (double)ints) : Value::Int(ints);
		}
		if (name == "AVG") return count == 0 ? Value() : Value::Real((reals + (double)ints) / (double)count);
		return best;
	}
};

// ---------------------------------------------------------------- parser
struct ColumnDef {
	string name, kind;
	bool notNull = false, unique = false, primary = false;
	ExprP fallback;
};
typedef std::shared_ptr<ColumnDef> ColumnDefP;
enum SK { S_CREATE_TABLE, S_CREATE_INDEX, S_DROP, S_SELECT, S_INSERT, S_UPDATE, S_DELETE, S_TXN, S_EXPLAIN };
struct Statement { SK kind; virtual ~Statement() {} };
typedef std::shared_ptr<Statement> StatementP;
struct CreateTable : Statement { string name; bool ifMissing = false; vector<ColumnDefP> columns; CreateTable() { kind = S_CREATE_TABLE; } };
struct CreateIndex : Statement { string name, table, column; bool unique = false; CreateIndex() { kind = S_CREATE_INDEX; } };
struct Drop : Statement { string name; Drop() { kind = S_DROP; } };
struct TableRef { string table, alias; bool outer = false; ExprP on; };
struct OutColumn { ExprP expr; string name; };
struct OrderKey { ExprP expr; bool descending = false; };
struct Select : Statement {
	bool distinct = false;
	vector<OutColumn> columns;
	vector<TableRef> sources;
	ExprP where, having;
	vector<ExprP> groups;
	vector<OrderKey> order;
	int64_t limit = -1, offset = 0;
	Select() { kind = S_SELECT; }
};
typedef std::shared_ptr<Select> SelectP;
struct Insert : Statement { string table; vector<string> columns; vector<vector<ExprP>> rows; SelectP query; Insert() { kind = S_INSERT; } };
struct Update : Statement { string table; vector<string> names; vector<ExprP> values; ExprP where; Update() { kind = S_UPDATE; } };
struct Delete : Statement { string table; ExprP where; Delete() { kind = S_DELETE; } };
struct Transaction : Statement { string verb; Transaction() { kind = S_TXN; } };
struct Explain : Statement { SelectP query; Explain() { kind = S_EXPLAIN; } };

static bool reserved(const string &u) {
	static const std::unordered_set<string> r = {"SELECT", "FROM", "WHERE", "GROUP", "HAVING", "ORDER", "LIMIT", "OFFSET", "JOIN", "LEFT", "INNER", "ON", "AS", "AND", "OR", "NOT", "SET", "VALUES", "UNION", "WHEN", "THEN", "ELSE", "END", "BY", "ASC", "DESC", "IS", "IN", "LIKE", "BETWEEN"};
	return r.count(u) > 0;
}
static const char *typeOfWord(const string &u) {
	static const std::map<string, const char *> t = {{"INT", "INT"}, {"INTEGER", "INT"}, {"BIGINT", "INT"}, {"REAL", "REAL"}, {"FLOAT", "REAL"}, {"DOUBLE", "REAL"}, {"TEXT", "TEXT"},
													  {"VARCHAR", "TEXT"}, {"STRING", "TEXT"}, {"BOOL", "BOOL"}, {"BOOLEAN", "BOOL"}};
	auto it = t.find(u);
	return it == t.end() ? nullptr : it->second;
}
static bool isAggregateName(const string &n) { return n == "COUNT" || n == "SUM" || n == "AVG" || n == "MIN" || n == "MAX"; }
template <class T, class... A> static std::shared_ptr<T> mk(A &&...a) { return std::make_shared<T>(std::forward<A>(a)...); }

class Parser {
	vector<Token> tokens;
	size_t at = 0;
	const Token &peek() const { return tokens[at]; }
	const Token &next() { const Token &t = tokens[at]; if (t.kind != END) at++; return t; }
	bool looks(const string &text) const {
		const Token &t = peek();
		return (t.kind == WORD && t.upper == text) || (t.kind == OP && t.text == text);
	}
	bool accept(const string &text) { if (looks(text)) { at++; return true; } return false; }
	void expect(const string &text) { if (!accept(text)) fail("expected " + text); }
	[[noreturn]] void fail(const string &what) { sqlErr(what + " before " + peek().describe() + " at " + std::to_string(peek().at + 1)); }
	string name(const string &what) {
		const Token &t = peek();
		if (t.kind == NAME) { at++; return t.text; }
		if (t.kind != WORD || reserved(t.upper)) fail("expected " + what);
		at++;
		return lowered(t.text);
	}
	int64_t whole(const string &what) {
		const Token &t = next();
		bool digits = !t.text.empty();
		for (char c : t.text) if (!isDigitC(c)) digits = false;
		if (t.kind != NUMBER || !digits) sqlErr("expected " + what + ", got " + t.describe());
		long long n;
		if (parseInt(t.text, n) != 1) crash("TypeError", "Return type mismatch in 'whole': expected int(), got bigint()");
		return n;
	}

public:
	explicit Parser(const string &sql) : tokens(tokenize(sql)) {}
	vector<StatementP> script() {
		vector<StatementP> out;
		for (;;) {
			while (accept(";")) {}
			if (peek().kind == END) return out;
			out.push_back(statement());
			if (peek().kind != END) expect(";");
		}
	}

private:
	StatementP statement() {
		Token t = next();
		const string &u = t.upper;
		if (u == "SELECT") return select();
		if (u == "INSERT") return insert();
		if (u == "UPDATE") return update();
		if (u == "DELETE") {
			expect("FROM");
			auto d = mk<Delete>();
			d->table = name("a table name");
			d->where = where();
			return d;
		}
		if (u == "CREATE") return create();
		if (u == "DROP") { expect("TABLE"); auto d = mk<Drop>(); d->name = name("a table name"); return d; }
		if (u == "BEGIN") { accept("TRANSACTION"); auto x = mk<Transaction>(); x->verb = "BEGIN"; return x; }
		if (u == "COMMIT") { auto x = mk<Transaction>(); x->verb = "COMMIT"; return x; }
		if (u == "ROLLBACK") { auto x = mk<Transaction>(); x->verb = "ROLLBACK"; return x; }
		if (u == "EXPLAIN") { expect("SELECT"); auto e = mk<Explain>(); e->query = select(); return e; }
		sqlErr("unknown statement " + t.describe());
	}
	ExprP where() { return accept("WHERE") ? expr() : nullptr; }
	StatementP create() {
		bool unique = accept("UNIQUE");
		if (unique || looks("INDEX")) {
			expect("INDEX");
			auto x = mk<CreateIndex>();
			x->name = name("an index name");
			expect("ON");
			x->table = name("a table name");
			expect("(");
			x->column = name("a column name");
			expect(")");
			x->unique = unique;
			return x;
		}
		expect("TABLE");
		bool missing = false;
		if (accept("IF")) { expect("NOT"); expect("EXISTS"); missing = true; }
		auto out = mk<CreateTable>();
		out->name = name("a table name");
		out->ifMissing = missing;
		expect("(");
		do {
			string column = name("a column name");
			Token kind = next();
			const char *ty = typeOfWord(kind.upper);
			if (!ty) sqlErr("unknown type " + kind.describe() + " of column " + column);
			auto def = mk<ColumnDef>();
			def->name = column;
			def->kind = ty;
			for (;;) {
				if (accept("PRIMARY")) { expect("KEY"); def->primary = def->unique = def->notNull = true; }
				else if (accept("NOT")) { expect("NULL"); def->notNull = true; }
				else if (accept("UNIQUE")) def->unique = true;
				else if (accept("DEFAULT")) def->fallback = primary();
				else break;
			}
			out->columns.push_back(def);
		} while (accept(","));
		expect(")");
		return out;
	}
	StatementP insert() {
		expect("INTO");
		auto out = mk<Insert>();
		out->table = name("a table name");
		if (accept("(")) {
			do { out->columns.push_back(name("a column name")); } while (accept(","));
			expect(")");
		}
		if (accept("SELECT")) { out->query = select(); return out; }
		expect("VALUES");
		do {
			expect("(");
			vector<ExprP> row;
			do { row.push_back(expr()); } while (accept(","));
			expect(")");
			out->rows.push_back(std::move(row));
		} while (accept(","));
		return out;
	}
	StatementP update() {
		auto out = mk<Update>();
		out->table = name("a table name");
		expect("SET");
		do {
			out->names.push_back(name("a column name"));
			expect("=");
			out->values.push_back(expr());
		} while (accept(","));
		out->where = where();
		return out;
	}
	SelectP select() {
		auto out = mk<Select>();
		out->distinct = accept("DISTINCT");
		do { out->columns.push_back(outColumn()); } while (accept(","));
		if (accept("FROM")) {
			out->sources.push_back(source(false, false));
			for (;;) {
				if (accept(",")) { out->sources.push_back(source(false, false)); continue; }
				bool outer = accept("LEFT");
				if (outer) accept("OUTER"); else accept("INNER");
				if (!accept("JOIN")) break;
				out->sources.push_back(source(outer, true));
			}
		}
		out->where = where();
		if (accept("GROUP")) {
			expect("BY");
			do { out->groups.push_back(expr()); } while (accept(","));
			if (accept("HAVING")) out->having = expr();
		}
		if (accept("ORDER")) {
			expect("BY");
			do {
				OrderKey k;
				k.expr = expr();
				k.descending = accept("DESC");
				if (!k.descending) accept("ASC");
				out->order.push_back(k);
			} while (accept(","));
		}
		if (accept("LIMIT")) out->limit = whole("a limit");
		if (accept("OFFSET")) out->offset = whole("an offset");
		return out;
	}
	OutColumn outColumn() {
		if (accept("*")) return OutColumn{mk<Star>(""), "*"};
		if (peek().kind == WORD && at + 2 < tokens.size() && tokens[at + 1].text == "." && tokens[at + 2].text == "*") {
			string table = name("a table name");
			at += 2;
			return OutColumn{mk<Star>(table), "*"};
		}
		ExprP e = expr();
		string label = e->sql();
		if (accept("AS")) label = name("a column label");
		else if (peek().kind == NAME || (peek().kind == WORD && !reserved(peek().upper))) label = name("a column label");
		return OutColumn{e, label};
	}
	TableRef source(bool outer, bool joined) {
		TableRef r;
		r.table = name("a table name");
		r.alias = r.table;
		accept("AS");
		if (peek().kind == NAME || (peek().kind == WORD && !reserved(peek().upper))) r.alias = name("an alias");
		r.outer = outer;
		if (joined) { expect("ON"); r.on = expr(); }
		return r;
	}
	ExprP expr() {
		ExprP left = conjunction();
		while (accept("OR")) left = mk<Binary>("OR", left, conjunction());
		return left;
	}
	ExprP conjunction() {
		ExprP left = negation();
		while (accept("AND")) left = mk<Binary>("AND", left, negation());
		return left;
	}
	ExprP negation() {
		if (accept("NOT")) return mk<Unary>("NOT", negation());
		return comparison();
	}
	ExprP comparison() {
		ExprP left = additive();
		static const char *ops[] = {"=", "<>", "!=", "<=", ">=", "<", ">"};
		for (const char *op : ops)
			if (accept(op)) return mk<Binary>(string(op) == "!=" ? "<>" : op, left, additive());
		if (accept("IS")) {
			bool negated = accept("NOT");
			expect("NULL");
			return mk<Unary>(negated ? "IS NOT NULL" : "IS NULL", left);
		}
		bool negated = accept("NOT");
		ExprP out;
		if (accept("LIKE")) out = mk<Binary>("LIKE", left, additive());
		else if (accept("BETWEEN")) {
			ExprP low = additive();
			expect("AND");
			out = mk<Binary>("AND", mk<Binary>(">=", left, low), mk<Binary>("<=", left, additive()));
		} else if (accept("IN")) {
			expect("(");
			vector<ExprP> items;
			do { items.push_back(expr()); } while (accept(","));
			expect(")");
			return mk<InList>(left, items, negated);
		}
		if (out) return negated ? mk<Unary>("NOT", out) : out;
		if (negated) fail("expected LIKE, BETWEEN or IN");
		return left;
	}
	ExprP additive() {
		ExprP left = term();
		for (;;) {
			const string &op = peek().text;
			if (peek().kind != OP || (op != "+" && op != "-" && op != "||")) return left;
			string o = op;
			at++;
			left = mk<Binary>(o, left, term());
		}
	}
	ExprP term() {
		ExprP left = factor();
		for (;;) {
			const string &op = peek().text;
			if (peek().kind != OP || (op != "*" && op != "/" && op != "%")) return left;
			string o = op;
			at++;
			left = mk<Binary>(o, left, factor());
		}
	}
	ExprP factor() {
		if (accept("-")) return mk<Unary>("-", factor());
		accept("+");
		return primary();
	}
	ExprP primary() {
		Token t = next();
		if (t.kind == NUMBER) {
			bool digits = true;
			for (char c : t.text) if (!isDigitC(c)) digits = false;
			if (digits) {
				long long n;
				int r = parseInt(t.text, n);
				if (r == 1) return mk<Literal>(Value::Int(n));
				return mk<Literal>(Value::Real(std::strtod(t.text.c_str(), nullptr))); // a bigint in a union is its nearest REAL
			}
			double d;
			if (!parseFloat(t.text, d)) sqlErr("bad number '" + t.text + "' at " + std::to_string(t.at + 1));
			return mk<Literal>(Value::Real(d));
		}
		if (t.kind == TEXTT) return mk<Literal>(Value::Text(t.text));
		if (t.kind == OP && t.text == "(") {
			ExprP inner = expr();
			expect(")");
			return inner;
		}
		const string &u = t.upper;
		if (u == "NULL") return mk<Literal>(Value());
		if (u == "TRUE") return mk<Literal>(Value::Bool(true));
		if (u == "FALSE") return mk<Literal>(Value::Bool(false));
		if (u == "CASE") return caseExpr();
		if (u == "CAST") {
			expect("(");
			ExprP arg = expr();
			expect("AS");
			Token kind = next();
			const char *ty = typeOfWord(kind.upper);
			if (!ty) sqlErr("unknown type " + kind.describe());
			expect(")");
			return mk<Cast>(arg, ty);
		}
		if (t.kind == WORD && accept("(")) return call(t.upper);
		if (t.kind == NAME || (t.kind == WORD && !reserved(t.upper))) {
			string first = t.kind == NAME ? t.text : lowered(t.text);
			if (accept(".")) return mk<Column>(first, name("a column name"));
			return mk<Column>("", first);
		}
		sqlErr("unexpected " + t.describe() + " at " + std::to_string(t.at + 1));
	}
	ExprP call(const string &nm) {
		if (isAggregateName(nm)) {
			if (nm == "COUNT" && accept("*")) { expect(")"); return mk<Aggregate>(nm, nullptr, false); }
			bool distinct = accept("DISTINCT");
			ExprP arg = expr();
			expect(")");
			return mk<Aggregate>(nm, arg, distinct);
		}
		vector<ExprP> args;
		if (!accept(")")) {
			do { args.push_back(expr()); } while (accept(","));
			expect(")");
		}
		return mk<Call>(nm, args);
	}
	ExprP caseExpr() {
		vector<ExprP> whens, thens;
		while (accept("WHEN")) {
			whens.push_back(expr());
			expect("THEN");
			thens.push_back(expr());
		}
		if (whens.empty()) fail("expected WHEN");
		ExprP other = mk<Literal>(Value());
		if (accept("ELSE")) other = expr();
		expect("END");
		return mk<Case>(whens, thens, other);
	}
};

// ---------------------------------------------------------------- storage
struct Row {
	vector<Value> values;
	bool dead = false;
};
struct Index {
	string name;
	size_t column;
	bool unique;
	std::unordered_map<Key, vector<Row *>, KeyHash> map;
	Index(string n, size_t c, bool u) : name(std::move(n)), column(c), unique(u) {}
	void add(Row *row) {
		const Value &v = row->values[column];
		if (v.k == Value::NUL) return;
		map[keyOf(v)].push_back(row);
	}
	void drop(Row *row) {
		auto it = map.find(keyOf(row->values[column]));
		if (it == map.end()) return;
		auto &b = it->second;
		b.erase(std::remove(b.begin(), b.end(), row), b.end());
		if (b.empty()) map.erase(it);
	}
	const vector<Row *> &lookup(const Value &v) const {
		static const vector<Row *> none;
		auto it = map.find(keyOf(v));
		return it == map.end() ? none : it->second;
	}
	bool holds(const Value &v, const Row *except) const {
		if (v.k == Value::NUL) return false;
		for (Row *r : lookup(v)) if (!except || r != except) return true;
		return false;
	}
};
typedef std::shared_ptr<Index> IndexP;
struct Table {
	string name;
	vector<ColumnDefP> columns;
	vector<std::unique_ptr<Row>> rows;
	int64_t dead = 0;
	vector<IndexP> indexes;
	Table(string n, vector<ColumnDefP> c) : name(std::move(n)), columns(std::move(c)) {
		std::set<string> seen;
		for (size_t i = 0; i < columns.size(); i++) {
			if (seen.count(columns[i]->name)) sqlErr("column " + columns[i]->name + " appears twice");
			seen.insert(columns[i]->name);
			if (columns[i]->unique) indexes.push_back(std::make_shared<Index>(name + "_" + columns[i]->name, i, true));
		}
	}
	size_t columnIndex(const string &n) const {
		for (size_t i = 0; i < columns.size(); i++) if (columns[i]->name == n) return i;
		sqlErr("table " + name + " has no column " + n);
	}
	Index *indexOn(size_t column) const {
		for (auto &ix : indexes) if (ix->column == column) return ix.get();
		return nullptr;
	}
	vector<Value> check(const vector<Value> &values, const Row *except) const {
		vector<Value> out;
		out.reserve(columns.size());
		for (size_t i = 0; i < columns.size(); i++) {
			Value v = storeAs(values.at(i), columns[i]->kind, name + "." + columns[i]->name);
			if (v.k == Value::NUL && columns[i]->notNull) sqlErr(name + "." + columns[i]->name + " must not be NULL");
			out.push_back(std::move(v));
		}
		for (auto &ix : indexes)
			if (ix->unique && ix->holds(out[ix->column], except)) sqlErr(name + "." + columns[ix->column]->name + " = " + show(out[ix->column]) + " already exists");
		return out;
	}
	Row *attach(std::unique_ptr<Row> row) {
		Row *r = row.get();
		rows.push_back(std::move(row));
		for (auto &ix : indexes) ix->add(r);
		return r;
	}
	Row *insert(const vector<Value> &values) {
		auto row = std::make_unique<Row>();
		row->values = check(values, nullptr);
		return attach(std::move(row));
	}
	void remove(Row *row) {
		row->dead = true;
		dead++;
		for (auto &ix : indexes) ix->drop(row);
	}
	void revive(Row *row) {
		row->dead = false;
		dead--;
		for (auto &ix : indexes) ix->add(row);
	}
	// the old values come back
	vector<Value> setValues(Row *row, vector<Value> values) {
		for (auto &ix : indexes) ix->drop(row);
		vector<Value> old = std::move(row->values);
		row->values = std::move(values);
		for (auto &ix : indexes) ix->add(row);
		return old;
	}
	void compact() {
		if (dead * 2 > (int64_t)rows.size()) {
			vector<std::unique_ptr<Row>> live;
			live.reserve(rows.size() - dead);
			for (auto &r : rows) if (!r->dead) live.push_back(std::move(r));
			rows = std::move(live);
			dead = 0;
		}
	}
	int64_t size() const { return (int64_t)rows.size() - dead; }
};
typedef std::shared_ptr<Table> TableP;

// ---- JSON lines (the save files)
struct Json {
	enum K { NUL, BOOL, INT, REAL, STR, LIST, DICT } k = NUL;
	bool b = false;
	int64_t i = 0;
	double d = 0;
	string s;
	vector<Json> list;
	vector<std::pair<string, Json>> dict;
	const Json *get(const string &key) const {
		const Json *r = nullptr;
		for (auto &kv : dict) if (kv.first == key) r = &kv.second;
		return r;
	}
};
static string jstr(const string &s) {
	string r = "\"";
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
static string jvalue(const Value &v) {
	switch (v.k) {
	case Value::NUL: return "null";
	case Value::BOOL: return v.b ? "true" : "false";
	case Value::INT: return std::to_string(v.i);
	case Value::TEXT: return jstr(v.s);
	default:
		if (!std::isfinite(v.d)) crash("ValueError", "Json.stringify: nan and inf have no JSON form");
		return formatNumber(v.d);
	}
}
struct JsonParser {
	const string &t;
	size_t p = 0;
	explicit JsonParser(const string &s) : t(s) {}
	[[noreturn]] void bad() { crash("JsonError", "Json.parse: invalid JSON"); }
	void ws() { while (p < t.size() && (t[p] == ' ' || t[p] == '\t' || t[p] == '\n' || t[p] == '\r')) p++; }
	Json parseAll() { Json j = value(); ws(); if (p != t.size()) bad(); return j; }
	Json value() {
		ws();
		if (p >= t.size()) bad();
		Json j;
		char c = t[p];
		if (c == '{') {
			p++; j.k = Json::DICT; ws();
			if (p < t.size() && t[p] == '}') { p++; return j; }
			for (;;) {
				ws();
				if (p >= t.size() || t[p] != '"') bad();
				string key = str();
				ws();
				if (p >= t.size() || t[p] != ':') bad();
				p++;
				j.dict.push_back({key, value()});
				ws();
				if (p < t.size() && t[p] == ',') { p++; continue; }
				if (p < t.size() && t[p] == '}') { p++; return j; }
				bad();
			}
		}
		if (c == '[') {
			p++; j.k = Json::LIST; ws();
			if (p < t.size() && t[p] == ']') { p++; return j; }
			for (;;) {
				j.list.push_back(value());
				ws();
				if (p < t.size() && t[p] == ',') { p++; continue; }
				if (p < t.size() && t[p] == ']') { p++; return j; }
				bad();
			}
		}
		if (c == '"') { j.k = Json::STR; j.s = str(); return j; }
		if (t.compare(p, 4, "true") == 0) { p += 4; j.k = Json::BOOL; j.b = true; return j; }
		if (t.compare(p, 5, "false") == 0) { p += 5; j.k = Json::BOOL; return j; }
		if (t.compare(p, 4, "null") == 0) { p += 4; return j; }
		size_t b = p;
		if (p < t.size() && t[p] == '-') p++;
		size_t digits = p;
		while (p < t.size() && isDigitC(t[p])) p++;
		if (p == digits) bad();
		bool real = false;
		if (p < t.size() && t[p] == '.') { real = true; p++; size_t f = p; while (p < t.size() && isDigitC(t[p])) p++; if (p == f) bad(); }
		if (p < t.size() && (t[p] == 'e' || t[p] == 'E')) {
			real = true; p++;
			if (p < t.size() && (t[p] == '+' || t[p] == '-')) p++;
			size_t f = p; while (p < t.size() && isDigitC(t[p])) p++; if (p == f) bad();
		}
		string num = t.substr(b, p - b);
		long long n;
		if (!real && parseInt(num, n) == 1) { j.k = Json::INT; j.i = n; return j; }
		j.k = Json::REAL;
		j.d = std::strtod(num.c_str(), nullptr);
		return j;
	}
	static void utf8(string &out, uint32_t cp) {
		if (cp < 0x80) out += (char)cp;
		else if (cp < 0x800) { out += (char)(0xC0 | cp >> 6); out += (char)(0x80 | (cp & 0x3F)); }
		else if (cp < 0x10000) { out += (char)(0xE0 | cp >> 12); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
		else { out += (char)(0xF0 | cp >> 18); out += (char)(0x80 | ((cp >> 12) & 0x3F)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
	}
	uint32_t hex4() {
		if (p + 4 > t.size()) bad();
		uint32_t v = 0;
		for (int i = 0; i < 4; i++) {
			char c = t[p++];
			v = v * 16 + (c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : (bad(), 0));
		}
		return v;
	}
	string str() {
		p++;
		string out;
		for (;;) {
			if (p >= t.size()) bad();
			char c = t[p++];
			if (c == '"') return out;
			if (c != '\\') { out += c; continue; }
			if (p >= t.size()) bad();
			char e = t[p++];
			switch (e) {
			case 'n': out += '\n'; break;
			case 't': out += '\t'; break;
			case 'r': out += '\r'; break;
			case 'b': out += '\b'; break;
			case 'f': out += '\f'; break;
			case '/': out += '/'; break;
			case '\\': out += '\\'; break;
			case '"': out += '"'; break;
			case 'u': {
				uint32_t cp = hex4();
				if (cp >= 0xD800 && cp < 0xDC00 && p + 1 < t.size() && t[p] == '\\' && t[p + 1] == 'u') {
					p += 2;
					uint32_t lo = hex4();
					cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
				}
				utf8(out, cp);
				break;
			}
			default: bad();
			}
		}
	}
};

class Database {
public:
	std::map<string, TableP> tables;
	vector<std::function<void()>> undo;
	bool open = false;
	Table &table(const string &name) {
		auto it = tables.find(name);
		if (it == tables.end()) sqlErr("no table " + name);
		return *it->second;
	}
	TableP tableP(const string &name) { table(name); return tables[name]; }
	void begin() {
		if (open) sqlErr("a transaction is already open");
		open = true;
		undo.clear();
	}
	void commit() {
		if (!open) sqlErr("no transaction is open");
		open = false;
		undo.clear();
		sweep();
	}
	int64_t rollback() {
		if (!open) sqlErr("no transaction is open");
		int64_t n = (int64_t)undo.size();
		backTo(0);
		open = false;
		return n;
	}
	void backTo(size_t mark) {
		while (undo.size() > mark) {
			auto action = std::move(undo.back());
			undo.pop_back();
			action();
		}
	}
	void onUndo(std::function<void()> a) { undo.push_back(std::move(a)); }
	void sweep() { for (auto &kv : tables) kv.second->compact(); }

	int64_t save(const string &path) {
		string np = path + ".new";
		FILE *f = std::fopen(np.c_str(), "wb");
		if (!f) crash("FileNotFoundError", "cannot create '" + np + "': " + std::strerror(errno));
		string buf;
		int64_t rows = 0;
		for (auto &kv : tables) {
			Table &t = *kv.second;
			string head = "{\"table\":" + jstr(kv.first) + ",\"columns\":[";
			for (size_t i = 0; i < t.columns.size(); i++) {
				auto &c = *t.columns[i];
				head += string(i ? "," : "") + "{\"name\":" + jstr(c.name) + ",\"kind\":" + jstr(c.kind) + ",\"not_null\":" + (c.notNull ? "true" : "false") + ",\"unique\":" + (c.unique ? "true" : "false") + ",\"primary\":" + (c.primary ? "true" : "false") + "}";
			}
			head += "],\"indexes\":[";
			bool first = true;
			for (auto &ix : t.indexes) {
				if (t.columns[ix->column]->unique) continue;
				head += string(first ? "" : ",") + "{\"name\":" + jstr(ix->name) + ",\"column\":" + std::to_string(ix->column) + ",\"unique\":" + (ix->unique ? "true" : "false") + "}";
				first = false;
			}
			buf += head + "]}\n";
			for (auto &r : t.rows) {
				if (r->dead) continue;
				string line = "[";
				for (size_t i = 0; i < r->values.size(); i++) line += string(i ? "," : "") + jvalue(r->values[i]);
				buf += line + "]\n";
				rows++;
			}
		}
		std::fwrite(buf.data(), 1, buf.size(), f);
		std::fclose(f);
		if (std::rename(np.c_str(), path.c_str()) != 0) crash("IOError", "cannot rename '" + np + "'");
		return rows;
	}
	int64_t load(const string &path);
};
static string textOf(const Json *v) {
	if (v && v->k == Json::STR) return v->s;
	sqlErr("damaged table header");
}
static bool flagOf(const Json *v) {
	if (!v) crash("KeyError", "missing key");
	return v->k == Json::BOOL && v->b;
}
static const Json *need(const Json &d, const string &key) {
	const Json *r = d.get(key);
	if (!r) crash("KeyError", "Key not found: " + key);
	return r;
}
static TableP readTable(const Json &head) {
	vector<ColumnDefP> columns;
	const Json *cols = need(head, "columns");
	if (cols->k == Json::LIST)
		for (auto &c : cols->list)
			if (c.k == Json::DICT) {
				auto def = mk<ColumnDef>();
				def->name = textOf(need(c, "name"));
				def->kind = textOf(need(c, "kind"));
				def->notNull = flagOf(need(c, "not_null"));
				def->unique = flagOf(need(c, "unique"));
				def->primary = flagOf(need(c, "primary"));
				columns.push_back(def);
			}
	auto t = std::make_shared<Table>(textOf(need(head, "table")), columns);
	const Json *extra = need(head, "indexes");
	if (extra->k == Json::LIST)
		for (auto &e : extra->list)
			if (e.k == Json::DICT) {
				const Json *at = need(e, "column");
				if (at->k == Json::INT) t->indexes.push_back(std::make_shared<Index>(textOf(need(e, "name")), (size_t)at->i, flagOf(need(e, "unique"))));
			}
	return t;
}
static Value scalarOf(const Json &v, int64_t line) {
	switch (v.k) {
	case Json::NUL: return Value();
	case Json::BOOL: return Value::Bool(v.b);
	case Json::INT: return Value::Int(v.i);
	case Json::REAL: return Value::Real(v.d);
	case Json::STR: return Value::Text(v.s);
	default: sqlErr("line " + std::to_string(line) + ": a value cannot be a " + (v.k == Json::LIST ? "list" : "dict"));
	}
}
int64_t Database::load(const string &path) {
	std::ifstream f(path, std::ios::binary);
	if (!f) throw std::runtime_error("Cannot find or open file: " + path);
	vector<string> lines = readLines(f);
	std::map<string, TableP> fresh;
	TableP current;
	int64_t rows = 0;
	for (size_t n = 0; n < lines.size(); n++) {
		if (trimmed(lines[n]).empty()) continue;
		Json doc = JsonParser(lines[n]).parseAll();
		if (doc.k == Json::DICT) {
			TableP t = readTable(doc);
			fresh[t->name] = t;
			current = t;
		} else if (doc.k == Json::LIST) {
			if (!current) sqlErr("line " + std::to_string(n + 1) + ": a row before the first table");
			vector<Value> vals;
			for (auto &c : doc.list) vals.push_back(scalarOf(c, (int64_t)n + 1));
			if (vals.size() < current->columns.size()) crash("IndexError", "List index out of range");
			current->insert(vals);
			rows++;
		} else sqlErr("line " + std::to_string(n + 1) + ": neither a table nor a row");
	}
	tables = fresh;
	open = false;
	undo.clear();
	return rows;
}

// ---------------------------------------------------------------- engine
struct Result {
	vector<string> names;
	vector<vector<Value>> rows;
	string note;
};
static Result done(string note) { return Result{{}, {}, std::move(note)}; }
static Scope scopeOf(const Table &t, const string &alias) {
	Scope s;
	for (auto &c : t.columns) s.add(alias, c->name);
	return s;
}
static void conjuncts(Expr *e, vector<Expr *> &out) {
	if (e->kind == E_BINARY && static_cast<Binary *>(e)->op == "AND") {
		conjuncts(static_cast<Binary *>(e)->left.get(), out);
		conjuncts(static_cast<Binary *>(e)->right.get(), out);
	} else out.push_back(e);
}
typedef vector<const Value *> RowRefs;
// the stable merge sort of the program: a row with equal keys keeps its place
struct Sorter {
	const vector<vector<Value>> &keys;
	const vector<bool> &flags;
	bool goesFirst(size_t a, size_t b) const {
		for (size_t i = 0; i < flags.size(); i++) {
			int c = compare(keys[a][i], keys[b][i]);
			if (c != 0) return flags[i] ? c > 0 : c < 0;
		}
		return true;
	}
	void sort(vector<size_t> &xs, vector<size_t> &tmp, size_t lo, size_t hi) const {
		if (hi - lo < 2) return;
		size_t mid = lo + (hi - lo) / 2; // n // 2 of the span
		sort(xs, tmp, lo, mid);
		sort(xs, tmp, mid, hi);
		size_t i = lo, j = mid, k = lo;
		while (i < mid && j < hi) { if (goesFirst(xs[i], xs[j])) tmp[k++] = xs[i++]; else tmp[k++] = xs[j++]; }
		while (i < mid) tmp[k++] = xs[i++];
		while (j < hi) tmp[k++] = xs[j++];
		std::copy(tmp.begin() + lo, tmp.begin() + hi, xs.begin() + lo);
	}
};

class Engine {
	Database &db;
	vector<string> plan;

public:
	explicit Engine(Database &d) : db(d) {}
	vector<Result> run(const string &sql) {
		vector<StatementP> stmts = Parser(sql).script();
		vector<Result> out;
		for (auto &s : stmts) out.push_back(execute(*s));
		return out;
	}

private:
	Result execute(Statement &s) {
		size_t mark = db.undo.size();
		try {
			Result out = dispatch(s);
			if (!db.open) { db.undo.clear(); db.sweep(); }
			return out;
		} catch (SqlError &) {
			db.backTo(mark);
			throw;
		}
	}
	Result dispatch(Statement &s) {
		switch (s.kind) {
		case S_SELECT: return select(static_cast<Select &>(s));
		case S_INSERT: return insert(static_cast<Insert &>(s));
		case S_UPDATE: return update(static_cast<Update &>(s));
		case S_DELETE: return deleteRows(static_cast<Delete &>(s));
		case S_CREATE_TABLE: return createTable(static_cast<CreateTable &>(s));
		case S_CREATE_INDEX: return createIndex(static_cast<CreateIndex &>(s));
		case S_DROP: {
			auto &d = static_cast<Drop &>(s);
			TableP gone = db.tableP(d.name);
			db.tables.erase(d.name);
			string name = d.name;
			Database *dbp = &db;
			db.onUndo([dbp, gone, name]() { dbp->tables[name] = gone; });
			return done("table " + d.name + " dropped");
		}
		case S_TXN: {
			auto &t = static_cast<Transaction &>(s);
			if (t.verb == "BEGIN") { db.begin(); return done("transaction open"); }
			if (t.verb == "COMMIT") { db.commit(); return done("committed"); }
			return done(std::to_string(db.rollback()) + " changes undone");
		}
		default: {
			auto &e = static_cast<Explain &>(s);
			select(*e.query);
			vector<vector<Value>> rows;
			for (auto &p : plan) rows.push_back({Value::Text(p)});
			return Result{{"plan"}, rows, std::to_string(rows.size()) + " steps"};
		}
		}
	}
	Result createTable(CreateTable &c) {
		if (db.tables.count(c.name)) {
			if (c.ifMissing) return done("table " + c.name + " exists");
			sqlErr("table " + c.name + " already exists");
		}
		for (auto &col : c.columns) if (col->fallback) col->fallback->bind(Scope());
		auto t = std::make_shared<Table>(c.name, c.columns);
		db.tables[c.name] = t;
		Database *dbp = &db;
		string name = c.name;
		db.onUndo([dbp, name]() { dbp->tables.erase(name); });
		return done("table " + c.name + " created");
	}
	Result createIndex(CreateIndex &x) {
		TableP table = db.tableP(x.table);
		for (auto &old : table->indexes) if (old->name == x.name) sqlErr("index " + x.name + " already exists");
		auto index = std::make_shared<Index>(x.name, table->columnIndex(x.column), x.unique);
		for (auto &row : table->rows) {
			if (row->dead) continue;
			if (x.unique && index->holds(row->values[index->column], nullptr)) sqlErr(x.table + "." + x.column + " is not unique: " + show(row->values[index->column]));
			index->add(row.get());
		}
		table->indexes.push_back(index);
		db.onUndo([table]() { table->indexes.pop_back(); });
		return done("index " + x.name + " created");
	}
	Result insert(Insert &s) {
		TableP table = db.tableP(s.table);
		vector<size_t> at;
		if (!s.columns.empty()) for (auto &n : s.columns) at.push_back(table->columnIndex(n));
		else for (size_t i = 0; i < table->columns.size(); i++) at.push_back(i);
		vector<vector<Value>> incoming;
		if (s.query) incoming = select(*s.query).rows;
		else {
			for (auto &row : s.rows) {
				for (auto &e : row) e->bind(Scope());
				vector<Value> vals;
				for (auto &e : row) vals.push_back(e->eval(nullptr));
				incoming.push_back(std::move(vals));
			}
		}
		for (auto &values : incoming) {
			if (values.size() != at.size()) sqlErr(std::to_string(at.size()) + " columns but " + std::to_string(values.size()) + " values");
			vector<Value> full;
			full.reserve(table->columns.size());
			for (auto &c : table->columns) full.push_back(c->fallback ? c->fallback->eval(nullptr) : Value());
			for (size_t i = 0; i < values.size(); i++) full[at[i]] = std::move(values[i]);
			Row *row = table->insert(full);
			db.onUndo([table, row]() { table->remove(row); });
		}
		return done(std::to_string(incoming.size()) + " rows inserted");
	}
	// the live rows of one table that a WHERE accepts
	vector<Row *> matching(Table &table, const ExprP &where) {
		Scope scope = scopeOf(table, table.name);
		vector<Row *> out;
		if (where) {
			where->bind(scope);
			for (Row *r : candidates(table, table.name, where.get())) if (!r->dead && truth(where->eval(r->values.data()))) out.push_back(r);
			return out;
		}
		for (auto &r : table.rows) if (!r->dead) out.push_back(r.get());
		return out;
	}
	Result update(Update &s) {
		TableP table = db.tableP(s.table);
		vector<size_t> at;
		for (auto &n : s.names) at.push_back(table->columnIndex(n));
		vector<Row *> rows = matching(*table, s.where);
		Scope scope = scopeOf(*table, table->name);
		for (auto &e : s.values) e->bind(scope);
		for (Row *row : rows) {
			vector<Value> after = row->values;
			for (size_t i = 0; i < s.values.size(); i++) after[at[i]] = s.values[i]->eval(row->values.data());
			vector<Value> checked = table->check(after, row);
			vector<Value> before = table->setValues(row, std::move(checked));
			db.onUndo([table, row, before]() mutable { table->setValues(row, std::move(before)); });
		}
		return done(std::to_string(rows.size()) + " rows updated");
	}
	Result deleteRows(Delete &s) {
		TableP table = db.tableP(s.table);
		vector<Row *> rows = matching(*table, s.where);
		for (Row *row : rows) {
			table->remove(row);
			db.onUndo([table, row]() { table->revive(row); });
		}
		return done(std::to_string(rows.size()) + " rows deleted");
	}
	// `col = constant` in an AND chain and an index on col: only the rows of that key
	vector<Row *> candidates(Table &table, const string &alias, Expr *where) {
		if (where) {
			vector<Expr *> cs;
			conjuncts(where, cs);
			for (Expr *c : cs) {
				if (c->kind != E_BINARY) continue;
				auto *b = static_cast<Binary *>(c);
				if (b->op != "=") continue;
				Expr *col = b->left.get(), *val = b->right.get();
				if (col->kind == E_LITERAL) std::swap(col, val);
				if (col->kind != E_COLUMN || val->kind != E_LITERAL) continue;
				auto *k = static_cast<Column *>(col);
				auto *l = static_cast<Literal *>(val);
				if (!k->table.empty() && k->table != alias) continue;
				bool known = false;
				for (auto &def : table.columns) if (def->name == k->name) known = true;
				if (!known) continue;
				Index *ix = table.indexOn(table.columnIndex(k->name));
				if (ix) {
					plan.push_back("index " + ix->name + " on " + alias + " (" + c->sql() + ")");
					return ix->lookup(l->value);
				}
			}
		}
		plan.push_back("scan " + alias + " (" + std::to_string(table.size()) + " rows)");
		vector<Row *> all;
		all.reserve(table.rows.size());
		for (auto &r : table.rows) all.push_back(r.get());
		return all;
	}
	Result select(Select &q);
	ExprP orderTarget(const ExprP &e, vector<OutColumn> &columns) {
		if (e->kind == E_LITERAL) {
			auto *l = static_cast<Literal *>(e.get());
			if (l->value.k == Value::INT) {
				int64_t n = l->value.i;
				if (n < 1 || n > (int64_t)columns.size()) sqlErr("ORDER BY " + std::to_string(n) + " is not in the select list");
				return columns[n - 1].expr;
			}
		}
		if (e->kind == E_COLUMN) {
			auto *c = static_cast<Column *>(e.get());
			for (auto &o : columns) if (c->table.empty() && o.name == c->name) return o.expr;
		}
		return e;
	}
	RowRefs join(const RowRefs &left, size_t width, Table &table, const TableRef &ref, const Scope &scope, std::deque<vector<Value>> &owned);
};

RowRefs Engine::join(const RowRefs &left, size_t width, Table &table, const TableRef &ref, const Scope &scope, std::deque<vector<Value>> &owned) {
	RowRefs out;
	vector<Row *> live;
	for (auto &r : table.rows) if (!r->dead) live.push_back(r.get());
	size_t ncols = table.columns.size();
	ExprP on = ref.on ? ref.on : mk<Literal>(Value::Bool(true));
	on->bind(scope);
	long probe = -1, build = -1;
	vector<Expr *> cs;
	conjuncts(on.get(), cs);
	for (Expr *c : cs) {
		if (c->kind != E_BINARY) continue;
		auto *b = static_cast<Binary *>(c);
		if (b->op == "=" && b->left->kind == E_COLUMN && b->right->kind == E_COLUMN) {
			long x = static_cast<Column *>(b->left.get())->slot, y = static_cast<Column *>(b->right.get())->slot;
			if (x < (long)width && y >= (long)width) { probe = x; build = y - (long)width; }
			else if (y < (long)width && x >= (long)width) { probe = y; build = x - (long)width; }
		}
	}
	std::unordered_map<Key, vector<Row *>, KeyHash> buckets;
	if (probe >= 0) for (Row *r : live) buckets[keyOf(r->values[build])].push_back(r);
	plan.push_back(string(ref.outer ? "left " : "") + (probe >= 0 ? "hash" : "loop") + " join " + ref.alias + " (" + std::to_string(live.size()) + " rows)");
	vector<Value> both;
	static const vector<Row *> none;
	for (const Value *l : left) {
		bool hit = false;
		const vector<Row *> *partners = &live;
		if (probe >= 0) {
			Key k = keyOf(l[probe]);
			auto it = buckets.find(k);
			partners = it != buckets.end() && l[probe].k != Value::NUL ? &it->second : &none;
		}
		for (Row *r : *partners) {
			both.assign(l, l + width);
			both.insert(both.end(), r->values.begin(), r->values.end());
			if (truth(on->eval(both.data()))) {
				owned.push_back(both);
				out.push_back(owned.back().data());
				hit = true;
			}
		}
		if (ref.outer && !hit) {
			vector<Value> row(l, l + width);
			row.resize(width + ncols);
			owned.push_back(std::move(row));
			out.push_back(owned.back().data());
		}
	}
	return out;
}

Result Engine::select(Select &q) {
	plan.clear();
	Scope scope;
	std::deque<vector<Value>> owned;
	static const Value emptyRow[1];
	RowRefs rows{emptyRow};
	for (size_t i = 0; i < q.sources.size(); i++) {
		auto &ref = q.sources[i];
		TableP table = db.tableP(ref.table);
		size_t width = scope.names.size();
		Scope own = scopeOf(*table, ref.alias);
		for (auto &n : own.names) scope.add(n.first, n.second);
		if (i == 0) {
			Expr *only = q.sources.size() == 1 ? q.where.get() : nullptr;
			rows.clear();
			for (Row *r : candidates(*table, ref.alias, only)) if (!r->dead) rows.push_back(r->values.data());
		} else rows = join(rows, width, *table, ref, scope, owned);
	}
	if (q.where) {
		q.where->bind(scope);
		vector<Aggregate *> found;
		q.where->aggregates(found);
		if (!found.empty()) sqlErr("aggregates are not allowed in WHERE");
		RowRefs kept;
		for (const Value *r : rows) if (truth(q.where->eval(r))) kept.push_back(r);
		rows = std::move(kept);
	}
	vector<OutColumn> columns;
	for (auto &c : q.columns) {
		if (c.expr->kind == E_STAR) {
			auto *s = static_cast<Star *>(c.expr.get());
			int n = 0;
			for (auto &name : scope.names)
				if (s->table.empty() || s->table == name.first) { columns.push_back(OutColumn{mk<Column>(name.first, name.second), name.second}); n++; }
			if (n == 0) sqlErr("no table " + s->table + " in FROM");
		} else columns.push_back(c);
	}
	vector<Aggregate *> aggregates;
	for (auto &c : columns) { c.expr->bind(scope); c.expr->aggregates(aggregates); }
	vector<ExprP> keys;
	for (auto &k : q.order) {
		ExprP key = orderTarget(k.expr, columns);
		key->bind(scope);
		key->aggregates(aggregates);
		keys.push_back(key);
	}
	if (q.having) { q.having->bind(scope); q.having->aggregates(aggregates); }
	vector<vector<Value>> out;
	vector<vector<Value>> sortKeys;
	if (!q.groups.empty() || !aggregates.empty()) {
		for (auto &g : q.groups) g->bind(scope);
		vector<RowRefs> groups;
		std::unordered_map<Keys, size_t, KeysHash> where;
		for (const Value *r : rows) {
			Keys k;
			for (auto &g : q.groups) k.push_back(keyOf(g->eval(r)));
			auto it = where.find(k);
			if (it == where.end()) { it = where.emplace(std::move(k), groups.size()).first; groups.emplace_back(); }
			groups[it->second].push_back(r);
		}
		if (q.groups.empty() && groups.empty()) groups.emplace_back();
		plan.push_back("group into " + std::to_string(groups.size()));
		vector<Value> blank(scope.names.size());
		for (auto &members : groups) {
			for (Aggregate *a : aggregates) {
				a->reset();
				for (const Value *r : members) a->feed(r);
			}
			const Value *sample = members.empty() ? blank.data() : members[0];
			if (q.having && !truth(q.having->eval(sample))) continue;
			vector<Value> o;
			for (auto &c : columns) o.push_back(c.expr->eval(sample));
			out.push_back(std::move(o));
			vector<Value> sk;
			for (auto &k : keys) sk.push_back(k->eval(sample));
			sortKeys.push_back(std::move(sk));
		}
	} else {
		out.reserve(rows.size());
		for (const Value *r : rows) {
			vector<Value> o;
			o.reserve(columns.size());
			for (auto &c : columns) o.push_back(c.expr->eval(r));
			out.push_back(std::move(o));
			if (!keys.empty()) {
				vector<Value> sk;
				for (auto &k : keys) sk.push_back(k->eval(r));
				sortKeys.push_back(std::move(sk));
			}
		}
	}
	if (!keys.empty()) {
		vector<string> parts;
		for (auto &k : q.order) parts.push_back(k.expr->sql() + (k.descending ? " DESC" : ""));
		plan.push_back("sort by " + joinWith(parts, ", "));
		vector<bool> flags;
		for (auto &k : q.order) flags.push_back(k.descending);
		vector<size_t> order(out.size()), tmp(out.size());
		for (size_t i = 0; i < order.size(); i++) order[i] = i;
		Sorter{sortKeys, flags}.sort(order, tmp, 0, order.size());
		vector<vector<Value>> sorted;
		sorted.reserve(out.size());
		for (size_t i : order) sorted.push_back(std::move(out[i]));
		out = std::move(sorted);
	}
	if (q.distinct) {
		std::unordered_set<Keys, KeysHash> seen;
		vector<vector<Value>> unique;
		for (auto &r : out) {
			Keys k;
			for (auto &v : r) k.push_back(keyOf(v));
			if (seen.insert(std::move(k)).second) unique.push_back(std::move(r));
		}
		out = std::move(unique);
	}
	if (q.offset > 0) out.erase(out.begin(), out.begin() + std::min<int64_t>(q.offset, (int64_t)out.size()));
	if (q.limit >= 0 && q.limit < (int64_t)out.size()) out.resize(q.limit);
	Result res;
	for (auto &c : columns) res.names.push_back(c.name);
	res.note = std::to_string(out.size()) + " rows";
	res.rows = std::move(out);
	return res;
}

// ---------------------------------------------------------------- shell
static void printTable(const Result &r) {
	if (!r.names.empty()) {
		vector<vector<string>> cells;
		for (auto &row : r.rows) { vector<string> c; for (auto &v : row) c.push_back(show(v)); cells.push_back(std::move(c)); }
		vector<size_t> widths;
		for (auto &n : r.names) widths.push_back(n.size());
		for (auto &row : cells) for (size_t i = 0; i < row.size(); i++) widths[i] = std::max(widths[i], row[i].size());
		vector<string> head, rule;
		for (size_t i = 0; i < r.names.size(); i++) { head.push_back(padRight(r.names[i], widths[i])); rule.push_back(string(widths[i], '-')); }
		println(trimmedRight(joinWith(head, " | ")));
		println(joinWith(rule, "-+-"));
		for (size_t k = 0; k < cells.size(); k++) {
			vector<string> parts;
			for (size_t i = 0; i < cells[k].size(); i++) {
				Value::Kind kind = r.rows[k][i].k;
				parts.push_back(kind == Value::INT || kind == Value::REAL ? padLeft(cells[k][i], widths[i]) : padRight(cells[k][i], widths[i]));
			}
			println(trimmedRight(joinWith(parts, " | ")));
		}
	}
	println("(" + r.note + ")");
}

class Shell {
public:
	Database db;
	Engine engine{db};
	string buffer;
	int errors = 0;
	bool echo = false;
	bool line(const string &text) {
		if (trimmed(buffer).empty() && !text.empty() && text[0] == '.') return command(splitWords(text));
		buffer += text + "\n";
		if (complete()) {
			string sql = trimmed(buffer);
			buffer.clear();
			if (echo) println("> " + sql);
			this->sql(sql);
		}
		return true;
	}
	void finish() { if (!trimmed(buffer).empty()) sql(buffer); }

private:
	bool complete() {
		size_t quotes = std::count(buffer.begin(), buffer.end(), '\'');
		string t = trimmed(buffer);
		return quotes % 2 == 0 && !t.empty() && t.back() == ';';
	}
	void sql(const string &text) {
		try { for (auto &r : engine.run(text)) printTable(r); }
		catch (SqlError &e) { errors++; println("error: " + e.message); }
	}
	static string word(const vector<string> &w, size_t i) {
		if (i >= w.size()) crash("IndexError", "List index out of range");
		return w[i];
	}
	bool command(const vector<string> &words) {
		const string &w = words[0];
		if (w == ".quit") return false;
		if (w == ".echo") { echo = !echo; return true; }
		if (w == ".tables") { for (auto &kv : db.tables) println(kv.first + " " + std::to_string(kv.second->size())); return true; }
		if (w == ".schema") {
			for (auto &kv : db.tables) {
				Table &t = *kv.second;
				vector<string> cols, ix;
				for (auto &c : t.columns) cols.push_back(c->name + " " + c->kind);
				for (auto &x : t.indexes) ix.push_back("\"" + x->name + "\"");
				println(kv.first + "(" + joinWith(cols, ", ") + ") [" + joinWith(ix, ", ") + "]");
			}
			return true;
		}
		if (w == ".save") { println(std::to_string(db.save(word(words, 1))) + " rows saved"); return true; }
		if (w == ".open") {
			string path = word(words, 1);
			try { println(std::to_string(db.load(path)) + " rows loaded"); }
			catch (std::runtime_error &e) { errors++; println(string("error: ") + e.what()); }
			catch (SqlError &e) { errors++; println("error: " + e.message); }
			return true;
		}
		println(".echo .tables .schema .save FILE .open FILE .quit");
		return true;
	}
};

static void bench(int64_t n) {
	Database db;
	Engine e(db);
	Generator rng(7);
	e.run("CREATE TABLE customers (id INT PRIMARY KEY, name TEXT NOT NULL, city TEXT); CREATE TABLE orders (id INT PRIMARY KEY, customer INT, total REAL, state TEXT)");
	static const char *cities[] = {"Oslo", "Lima", "Pune", "Cork", "Kobe"};
	static const char *states[] = {"new", "paid", "sent"};
	e.run("BEGIN");
	int64_t customers = std::max<int64_t>(1, n / 10 - ((n % 10 != 0 && n < 0) ? 1 : 0)); // n // 10 with a floor, at least 1
	int64_t cn = n >= 0 ? n / 10 : -((-n + 9) / 10);
	customers = std::max<int64_t>(1, cn);
	for (int64_t i = 0; i < customers; i++) e.run("INSERT INTO customers VALUES (" + std::to_string(i) + ", 'customer " + std::to_string(i) + "', '" + cities[rng.below(5)] + "')");
	for (int64_t i = 0; i < n; i++) {
		int64_t c = rng.below(customers);
		string total = formatNumber((double)rng.below(100000) / 100);
		e.run("INSERT INTO orders VALUES (" + std::to_string(i) + ", " + std::to_string(c) + ", " + total + ", '" + states[rng.below(3)] + "')");
	}
	e.run("COMMIT; CREATE INDEX by_customer ON orders (customer)");
	int64_t quarter = n >= 0 ? n / 4 : -((-n + 3) / 4), twentieth = n >= 0 ? n / 20 : -((-n + 19) / 20);
	for (int64_t i = 0; i < quarter; i++) e.run("SELECT id, total FROM orders WHERE customer = " + std::to_string(rng.below(customers)) + " AND state = 'paid' ORDER BY total DESC LIMIT 3");
	for (int64_t i = 0; i < twentieth; i++) e.run("UPDATE orders SET state = 'sent', total = total + 1 WHERE id = " + std::to_string(rng.below(n)));
	static const char *queries[] = {
		"SELECT c.city, COUNT(*) AS n, ROUND(SUM(o.total), 2) AS total FROM orders o JOIN customers c ON o.customer = c.id GROUP BY c.city ORDER BY total DESC",
		"SELECT state, AVG(total), MIN(id), MAX(id) FROM orders GROUP BY state ORDER BY state",
		"SELECT c.name, o.total FROM customers c LEFT JOIN orders o ON o.customer = c.id AND o.total > 990 WHERE c.name LIKE '%7' ORDER BY o.total DESC, c.name LIMIT 5",
		"DELETE FROM orders WHERE total < 100"};
	for (const char *q : queries) for (auto &r : e.run(q)) printTable(r);
}

static int run(const vector<string> &argv) {
	if (argv.size() == 2 && argv[0] == "--bench") {
		long long n;
		if (parseInt(argv[1], n) != 1) crash("ValueError", "Invalid literal for int(): '" + argv[1] + "'");
		bench(n);
		return 0;
	}
	Shell shell;
	vector<string> lines;
	if (argv.size() == 1) {
		std::ifstream f(argv[0], std::ios::binary);
		if (!f) {
			flushOut();
			std::fprintf(stderr, "ydb: Cannot find or open file: %s\n", argv[0].c_str());
			return 2;
		}
		lines = readLines(f);
	} else lines = readLines(std::cin);
	for (auto &l : lines) if (!shell.line(trimmedRight(l))) break;
	shell.finish();
	return shell.errors > 0 ? 1 : 0;
}

int main(int argc, char **argv) {
	std::ios::sync_with_stdio(false);
	vector<string> args(argv + 1, argv + argc);
	int status;
	try { status = run(args); }
	catch (Crash &c) { flushOut(); std::fprintf(stderr, "error[%s]: %s\n", c.cls.c_str(), c.message.c_str()); return 1; }
	flushOut();
	return status;
}
