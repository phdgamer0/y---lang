// The strict emitter writes its C++ as raw text; this file rewrites that text token by token for a reader (docs/strict-mode-log, D225).
// Nothing here changes what the program means: every rule keeps the type and the value of what it touches.
//  - `long long` / `unsigned long long` / `ys::i64` become `int64_t` / `uint64_t` (the runtime's i64 is std::int64_t)
//  - an integer literal loses its `LL` where the type that results is the one that was meant (a cast, a call argument, an initializer),
//    and becomes `INT64_C(n)` where only the suffix kept the type (`1LL << 40`, `x < 5LL` with an unknown x)
#include "strict_emit_internal.hpp"

namespace ysemit {

namespace {

enum class TK { Id, Num, Str, Chr, Comment, Pre, Punct, Space };

struct Tok {
	TK k;
	size_t a, b; // [a, b) in the text
};

bool idStart(char c) { return isalpha((unsigned char)c) || c == '_'; }
bool idChar(char c) { return isalnum((unsigned char)c) || c == '_'; }

// splits the text into tokens; strings, raw strings, character literals, comments and preprocessor lines are one token each
std::vector<Tok> lexCpp(const std::string &s) {
	std::vector<Tok> v;
	size_t i = 0, n = s.size();
	bool lineStart = true;
	while (i < n) {
		char c = s[i];
		size_t a = i;
		if (c == '\n') { v.push_back({TK::Space, a, ++i}); lineStart = true; continue; }
		if (c == ' ' || c == '\t' || c == '\r') { while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r')) i++; v.push_back({TK::Space, a, i}); continue; }
		if (c == '#' && lineStart) { // a preprocessor line (with its continuation lines)
			while (i < n && s[i] != '\n') { if (s[i] == '\\' && i + 1 < n && s[i + 1] == '\n') i++; i++; }
			v.push_back({TK::Pre, a, i});
			continue;
		}
		lineStart = false;
		if (c == '/' && i + 1 < n && s[i + 1] == '/') { while (i < n && s[i] != '\n') i++; v.push_back({TK::Comment, a, i}); continue; }
		if (c == '/' && i + 1 < n && s[i + 1] == '*') { size_t e = s.find("*/", i + 2); i = e == std::string::npos ? n : e + 2; v.push_back({TK::Comment, a, i}); continue; }
		if (idStart(c)) {
			while (i < n && idChar(s[i])) i++;
			std::string w = s.substr(a, i - a);
			if (i < n && s[i] == '"' && (w == "R" || w == "LR" || w == "uR" || w == "UR" || w == "u8R")) { // R"delim( ... )delim"
				size_t p = s.find('(', i);
				std::string d = ")" + s.substr(i + 1, p - i - 1) + "\"";
				size_t e = p == std::string::npos ? std::string::npos : s.find(d, p);
				i = e == std::string::npos ? n : e + d.size();
				v.push_back({TK::Str, a, i});
			} else if (i < n && (s[i] == '"' || s[i] == '\'') && (w == "L" || w == "u" || w == "U" || w == "u8")) { // an encoding prefix: one token with its literal
				char q = s[i++];
				while (i < n && s[i] != q) i += s[i] == '\\' ? 2 : 1;
				i = std::min(n, i + 1);
				v.push_back({q == '"' ? TK::Str : TK::Chr, a, i});
			} else v.push_back({TK::Id, a, i});
			continue;
		}
		if (isdigit((unsigned char)c) || (c == '.' && i + 1 < n && isdigit((unsigned char)s[i + 1]))) { // a number: `0x1p+0`, `1e-3`, `1'000`, `5LL`
			i++;
			while (i < n) {
				if (idChar(s[i]) || s[i] == '.' || s[i] == '\'') i++;
				else if ((s[i] == '+' || s[i] == '-') && (s[i - 1] == 'e' || s[i - 1] == 'E' || s[i - 1] == 'p' || s[i - 1] == 'P')) i++;
				else break;
			}
			v.push_back({TK::Num, a, i});
			continue;
		}
		if (c == '"' || c == '\'') {
			i++;
			while (i < n && s[i] != c) i += s[i] == '\\' ? 2 : 1;
			i = std::min(n, i + 1);
			v.push_back({c == '"' ? TK::Str : TK::Chr, a, i});
			continue;
		}
		static const char *const ops3[] = {"<<=", ">>=", "<=>", "->*", "..."};
		static const char *const ops2[] = {"::", "->", "++", "--", "<<", ">>", "<=", ">=", "==", "!=", "&&", "||", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", ".*"};
		size_t len = 1;
		for (const char *o : ops3) if (s.compare(i, 3, o) == 0) len = 3;
		if (len == 1) for (const char *o : ops2) if (s.compare(i, 2, o) == 0) len = 2;
		i += len;
		v.push_back({TK::Punct, a, i});
	}
	return v;
}

} // namespace

std::string polishCpp(const std::string &s) {
	std::vector<Tok> t = lexCpp(s);
	// the significant tokens (no space, no comment): sig[k] indexes t
	std::vector<size_t> sig;
	for (size_t i = 0; i < t.size(); i++) if (t[i].k != TK::Space && t[i].k != TK::Comment && t[i].k != TK::Pre) sig.push_back(i);
	auto txt = [&](size_t k) { return s.substr(t[sig[k]].a, t[sig[k]].b - t[sig[k]].a); };
	auto is = [&](size_t k, const char *w) { return k < sig.size() && t[sig[k]].b - t[sig[k]].a == strlen(w) && s.compare(t[sig[k]].a, strlen(w), w) == 0; };
	auto isId = [&](size_t k) { return k < sig.size() && t[sig[k]].k == TK::Id; };
	// the matching bracket of the opener at sig[k] (forward) / of the closer (backward); npos when unbalanced
	auto matchFwd = [&](size_t k) {
		int d = 0;
		for (size_t j = k; j < sig.size(); j++) {
			if (is(j, "(") || is(j, "{") || is(j, "[")) d++;
			else if (is(j, ")") || is(j, "}") || is(j, "]")) { if (--d == 0) return j; }
		}
		return std::string::npos;
	};
	auto matchBack = [&](size_t k) {
		int d = 0;
		for (size_t j = k + 1; j-- > 0;) {
			if (is(j, ")") || is(j, "}") || is(j, "]")) d++;
			else if (is(j, "(") || is(j, "{") || is(j, "[")) { if (--d == 0) return j; }
		}
		return std::string::npos;
	};
	static const std::set<std::string> castTypes = {"int8_t", "uint8_t", "int16_t", "uint16_t", "int32_t", "uint32_t", "int64_t", "uint64_t", "i64", "double", "float", "size_t", "int", "unsigned", "char", "short", "long", "bool", "ptrdiff_t"};
	static const std::set<std::string> kw = {"if", "while", "for", "switch", "return", "sizeof", "decltype", "alignof", "catch", "case"};
	// is the `( ... )` group that closes at sig[close] a cast `(type)`? then the group holds only type words
	auto isCastGroup = [&](size_t close) {
		size_t open = matchBack(close);
		if (open == std::string::npos || open + 1 >= close) return false;
		for (size_t j = open + 1; j < close; j++) {
			if (is(j, "::") || is(j, "std") || is(j, "ys")) continue;
			if (!isId(j) || !castTypes.count(txt(j))) return false;
		}
		return true;
	};
	// is the type spelled at sig[k..] an int64 (`int64_t`, `ys::i64`, `long long`)? returns the number of tokens, 0 if not
	auto i64Len = [&](size_t k) -> size_t {
		if (is(k, "int64_t")) return 1;
		if (is(k, "long") && is(k + 1, "long") && !is(k + 2, "long")) return 2;
		if (is(k, "ys") && is(k + 1, "::") && is(k + 2, "i64")) return 3;
		return 0;
	};
	static const std::set<std::string> notTypes = {"return", "case", "else", "do", "goto", "throw", "co_return", "co_yield", "new", "delete", "sizeof", "typeof", "operator", "not", "and", "or"};
	// is the name at sig[k] a local or parameter of type int64? the nearest declaration visible from here decides
	auto knownI64 = [&](size_t k) {
		if (!isId(k)) return false;
		if (k >= 1 && (is(k - 1, ".") || is(k - 1, "->") || is(k - 1, "::"))) return false;
		if (is(k + 1, "(") || is(k + 1, "::") || is(k + 1, ".") || is(k + 1, "->") || is(k + 1, "[") || is(k + 1, "<")) return false;
		std::string name = txt(k);
		int d = 0;
		for (size_t j = k; j-- > 0;) {
			if (is(j, "}")) d++;
			else if (is(j, "{")) { if (d > 0) d--; }
			else if (d == 0 && isId(j) && txt(j) == name && j >= 1) {
				if (is(j - 1, ".") || is(j - 1, "->") || is(j - 1, "::")) continue;
				bool declEnd = is(j + 1, "=") || is(j + 1, ";") || is(j + 1, ",") || is(j + 1, ")") || is(j + 1, "{") || is(j + 1, "[") || is(j + 1, ":");
				if (!declEnd) continue;
				// the word before is a type word?
				if (is(j - 1, "&") || is(j - 1, "*")) return false; // a reference or pointer
				if (!isId(j - 1) && !is(j - 1, ">")) continue; // a use, not a declaration
				if (isId(j - 1) && notTypes.count(txt(j - 1))) continue;
				// int64_t / long long / ys::i64 ending at j-1
				if (is(j - 1, "int64_t")) return !(j >= 2 && (is(j - 2, "<") || is(j - 2, "::")));
				if (is(j - 1, "long") && j >= 2 && is(j - 2, "long")) return true;
				if (is(j - 1, "i64") && j >= 3 && is(j - 2, "::") && is(j - 3, "ys")) return true;
				return false;
			}
		}
		return false;
	};
	// an int64 operand that ENDS at sig[q] / STARTS at sig[q]: a known local, or `(int64_t)(...)`
	auto i64EndsAt = [&](size_t q) {
		if (knownI64(q)) return true;
		if (is(q, ")")) { size_t o = matchBack(q); if (o != std::string::npos && o >= 1 && is(o - 1, ")")) { size_t co = matchBack(o - 1); return co != std::string::npos && o - 1 - co >= 2 && i64Len(co + 1) && co + 1 + i64Len(co + 1) == o - 1; } }
		return false;
	};
	auto i64StartsAt = [&](size_t q) {
		if (knownI64(q)) return true;
		if (is(q, "(")) { size_t n = i64Len(q + 1); if (n && is(q + 1 + n, ")")) return true; }
		return false;
	};
	static const std::set<std::string> binOps = {"+", "-", "*", "/", "%", "<", ">", "<=", ">=", "==", "!=", "&", "|", "^"};
	std::map<size_t, std::string> rep; // token index -> replacement
	auto kill = [&](size_t i) { // the second word of `long long` goes with the space before it
		rep[i] = "";
		if (i >= 1 && t[i - 1].k == TK::Space) rep[i - 1] = "";
	};
	for (size_t k = 0; k < sig.size(); k++) {
		const Tok &tk = t[sig[k]];
		if (tk.k == TK::Id) {
			std::string w = txt(k);
			if (w == "unsigned" && is(k + 1, "long") && is(k + 2, "long")) { rep[sig[k]] = "uint64_t"; kill(sig[k + 1]); kill(sig[k + 2]); k += 2; }
			else if (w == "long" && is(k + 1, "long")) { rep[sig[k]] = "int64_t"; kill(sig[k + 1]); k++; }
			else if (w == "i64" && k >= 2 && is(k - 1, "::") && is(k - 2, "ys")) { rep[sig[k - 2]] = ""; rep[sig[k - 1]] = ""; rep[sig[k]] = "int64_t"; }
			else if (w == "LLONG_MAX") rep[sig[k]] = "INT64_MAX";
			else if (w == "LLONG_MIN") rep[sig[k]] = "INT64_MIN";
			continue;
		}
		if (tk.k != TK::Num) continue;
		std::string w = txt(k);
		size_t e = w.size();
		bool uns = false;
		int ls = 0;
		while (e > 0 && (w[e - 1] == 'l' || w[e - 1] == 'L' || w[e - 1] == 'u' || w[e - 1] == 'U')) { if (w[e - 1] == 'l' || w[e - 1] == 'L') ls++; else uns = true; e--; }
		if (ls != 2) continue; // only the `LL` family
		std::string digits = w.substr(0, e);
		if (digits.size() > 1 && digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X' || digits[1] == 'b' || digits[1] == 'B')) continue; // a hex or binary literal: keep as written
		if (digits.find_first_not_of("0123456789'") != std::string::npos) continue;
		bool small = digits.size() <= 18; // fits 63 bits
		// the context of the literal: climb out of parentheses that hold only it (and a unary minus)
		size_t lo = k, hi = k; // the operand is sig[lo .. hi]
		if (lo >= 1 && is(lo - 1, "-") && lo >= 2 && (is(lo - 2, "(") || is(lo - 2, ",") || is(lo - 2, "=") || is(lo - 2, "return") || is(lo - 2, "{"))) lo--;
		bool done = false, drop = false;
		for (;;) {
			if (lo >= 1 && is(lo - 1, "(") && is(hi + 1, ")") && !(lo >= 2 && isId(lo - 2) && !kw.count(txt(lo - 2)))) { lo--; hi++; continue; } // a bare group `(5LL)`, not a call
			break;
		}
		if (done) continue;
		size_t p = lo >= 1 ? lo - 1 : (size_t)-1, nx = hi + 1;
		if (uns && small && p != (size_t)-1 && is(p, ")") && isCastGroup(p)) drop = true; // `(uint8_t)10ULL`
		if (!uns && small) {
			if (p != (size_t)-1 && is(p, ")") && isCastGroup(p)) drop = true; // `(int64_t)5LL`
			else if (p != (size_t)-1 && is(p, "<") && is(nx, ">") && p >= 1 && isId(p - 1) && (txt(p - 1) == "modc" || txt(p - 1) == "fdivc" || txt(p - 1) == "mulc")) drop = true; // `ys::mulc<5LL>`
			else if (p != (size_t)-1 && (is(p, "(") || is(p, ",") || is(p, "{")) && (is(nx, ")") || is(nx, ",") || is(nx, "}"))) { // an argument or an element
				size_t open = p;
				if (is(p, ",")) { // the opener of the list
					int d = 0;
					size_t j = p;
					for (; j-- > 0;) {
						if (is(j, ")") || is(j, "}") || is(j, "]")) d++;
						else if (is(j, "(") || is(j, "{") || is(j, "[")) { if (d == 0) break; d--; }
					}
					open = j;
				}
				if (open != (size_t)-1 && is(open, "(") && open >= 1 && isId(open - 1) && !kw.count(txt(open - 1))) { // a call argument
					// only callees whose parameter is a plain int64 (a user function or method, `ys::mk`, `V::of`, `push_back`): a template that deduces its type from the argument would see `int`
					std::string cn = txt(open - 1);
					if (cn.compare(0, 2, "f_") == 0 || cn.compare(0, 2, "m_") == 0 || cn.compare(0, 4, "new_") == 0 || cn == "mk" || cn == "of" || cn == "push_back") drop = true;
				} else if (open != (size_t)-1 && is(open, "{") && open >= 1 && is(open - 1, ">")) { // an element of `std::vector<int64_t>{...}`
					int d = 0;
					size_t j = open - 1;
					for (; j-- > 0;) { if (is(j, ">")) d++; else if (is(j, "<")) { if (d == 0) break; d--; } }
					if (j != (size_t)-1 && j >= 1 && isId(j - 1) && txt(j - 1) == "vector" && ((is(j + 1, "int64_t") && is(j + 2, ">")) || (is(j + 1, "long") && is(j + 2, "long") && is(j + 3, ">")) || (is(j + 1, "ys") && is(j + 3, "i64") && is(j + 4, ">")))) drop = true;
					else if (j != (size_t)-1 && j >= 1 && isId(j - 1) && (txt(j - 1) == "tuple" || txt(j - 1) == "pair")) { // element i of `std::tuple<A, B>{x, y}` has type args[i]
						size_t idx = 0; // the position of the literal in the braces
						{
							int dd = 0;
							for (size_t m = open + 1; m < lo; m++) {
								if (is(m, "(") || is(m, "{") || is(m, "[")) dd++;
								else if (is(m, ")") || is(m, "}") || is(m, "]")) dd--;
								else if (dd == 0 && is(m, ",")) idx++;
							}
						}
						size_t ai = 0, m = j + 1;
						int dd = 0;
						while (m < open - 1 && ai < idx) { // skip to argument idx
							if (is(m, "<") || is(m, "(")) dd++;
							else if (is(m, ">") || is(m, ")")) dd--;
							else if (dd == 0 && is(m, ",")) ai++;
							m++;
						}
						if (ai == idx) { size_t n = i64Len(m); if (n && (is(m + n, ",") || m + n == open - 1)) drop = true; }
					}
				}
			} else if (p != (size_t)-1 && is(p, "=") && p >= 2 && isId(p - 1)) { // `int64_t name = 5LL`
				size_t j = p - 2; // the type word(s) before the name
				bool listed = false;
				if (is(j, ",")) { // `int64_t a = 1, b = 2`: back to the start of the statement
					int d = 0;
					size_t q = j;
					for (; q-- > 0;) {
						if (is(q, ")") || is(q, "]")) d++;
						else if (is(q, "(") || is(q, "[")) d--;
						else if (d == 0 && (is(q, ";") || is(q, "{") || is(q, "}"))) break;
					}
					size_t st = q == (size_t)-1 ? 0 : q + 1;
					while (is(st, "const") || is(st, "static") || is(st, "constexpr")) st++;
					size_t len = 0;
					if (is(st, "int64_t")) len = 1;
					else if (is(st, "long") && is(st + 1, "long")) len = 2;
					else if (is(st, "ys") && is(st + 1, "::") && is(st + 2, "i64")) len = 3;
					// every declarator before this one is `name = value` or `name`: no `(` or `<` at depth 0 between the type and here
					if (len) { listed = true; for (size_t m = st + len; m < p; m++) if (is(m, "(") || is(m, "<") || is(m, "{")) { listed = false; break; } }
					if (listed) drop = true;
				} else {
					size_t ty = j; // the type word(s): `int64_t`, `ys::i64`, `long long`
					if (isId(j) && txt(j) == "long" && j >= 1 && is(j - 1, "long")) ty = j - 1;
					else if (isId(j) && txt(j) == "i64" && j >= 2 && is(j - 1, "::") && is(j - 2, "ys")) ty = j - 2;
					else if (!(isId(j) && txt(j) == "int64_t")) ty = (size_t)-1;
					if (ty != (size_t)-1 && (ty == 0 || is(ty - 1, ";") || is(ty - 1, "{") || is(ty - 1, "}") || is(ty - 1, ")") || is(ty - 1, ",") || is(ty - 1, "const"))) drop = true;
				}
			}
		}
		if (!drop && !uns && small) { // `n_ - 1LL`, `i_ >= 2LL`: the other operand of every operator next to the literal is an int64
			bool lop = p != (size_t)-1 && p >= 1 && (binOps.count(txt(p)) || is(p, "<<") || is(p, ">>"));
			bool rop = nx < sig.size() && binOps.count(txt(nx)) > 0;
			bool ok = lop || rop;
			if (lop && !i64EndsAt(p - 1)) ok = false;
			if (rop && !i64StartsAt(nx + 1)) ok = false;
			if (ok) drop = true;
		}
		std::string lit = digits;
		if (drop) rep[sig[k]] = lit;
		else if (uns) rep[sig[k]] = "UINT64_C(" + lit + ")";
		else rep[sig[k]] = "INT64_C(" + lit + ")";
	}
	std::string out;
	out.reserve(s.size());
	size_t last = 0;
	for (auto &kv : rep) {
		const Tok &tk = t[kv.first];
		out.append(s, last, tk.a - last);
		out += kv.second;
		last = tk.b;
	}
	out.append(s, last, std::string::npos);
	return out;
}

} // namespace ysemit
