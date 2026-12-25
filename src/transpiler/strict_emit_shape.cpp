// Shape of the emitted C++ (D225, step 3): token-level rules over the finished text that take noise away and never change what the program does.
//  - redundant parentheses (`(p)->x`, `((a + b))`, `if ((x))`), decided by the place of the group, never by guessing
//  - `(void)((expr, 0));` and `(void)(expr);` become the plain statement where the expression is a call, an assignment or an increment (a comparison or an
//    arithmetic result keeps its `(void)`: the compiler would warn about an unused value)
//  - the `ys::raise("TypeError", "Return type mismatch ...")` that follows a `return` of the same block can never run
#include "strict_emit_lex.hpp"

namespace ysemit {

namespace {

struct View {
	const std::string &s;
	std::vector<CTok> t;
	std::vector<size_t> sig;	// the significant tokens (no space, no comment, no preprocessor line)
	std::vector<size_t> mate;	// the matching bracket of sig[k], npos if none
	explicit View(const std::string &text) : s(text), t(lexCpp(text)) {
		for (size_t i = 0; i < t.size(); i++) if (t[i].k != CTK::Space && t[i].k != CTK::Comment && t[i].k != CTK::Pre) sig.push_back(i);
		mate.assign(sig.size(), std::string::npos);
		std::vector<size_t> st;
		for (size_t k = 0; k < sig.size(); k++) {
			if (t[sig[k]].k != CTK::Punct || t[sig[k]].b - t[sig[k]].a != 1) continue;
			char c = s[t[sig[k]].a];
			if (c == '(' || c == '{' || c == '[') st.push_back(k);
			else if (c == ')' || c == '}' || c == ']') {
				if (st.empty()) continue;
				char o = s[t[sig[st.back()]].a];
				if ((o == '(' && c == ')') || (o == '{' && c == '}') || (o == '[' && c == ']')) { mate[st.back()] = k; mate[k] = st.back(); }
				st.pop_back();
			}
		}
	}
	size_t n() const { return sig.size(); }
	const CTok &tok(size_t k) const { return t[sig[k]]; }
	std::string txt(size_t k) const { return s.substr(tok(k).a, tok(k).b - tok(k).a); }
	bool is(size_t k, const char *w) const { return k < sig.size() && tok(k).b - tok(k).a == strlen(w) && s.compare(tok(k).a, strlen(w), w) == 0; }
	bool isId(size_t k) const { return k < sig.size() && tok(k).k == CTK::Id; }
	bool open(size_t k) const { return is(k, "(") || is(k, "{") || is(k, "["); }
	bool close(size_t k) const { return is(k, ")") || is(k, "}") || is(k, "]"); }
};

struct Edit {
	size_t a, b;
	std::string rep;
};

std::string apply(const std::string &s, std::vector<Edit> &ed) {
	std::sort(ed.begin(), ed.end(), [](const Edit &x, const Edit &y) { return x.a < y.a; });
	std::string out;
	out.reserve(s.size());
	size_t last = 0;
	for (auto &e : ed) {
		if (e.a < last) continue; // overlaps an earlier edit: leave it for the next round
		out.append(s, last, e.a - last);
		out += e.rep;
		last = e.b;
	}
	out.append(s, last, std::string::npos);
	return out;
}

const std::set<std::string> &noCallWords() {
	static const std::set<std::string> k = {"return", "case", "else", "throw", "co_return", "co_yield", "co_await", "new", "delete", "do", "typename", "not", "and", "or"};
	return k;
}
// a word after which `(` opens a group of its own, not a call
bool bareBefore(const View &v, size_t p) { // is the token before a `(` such that the `(` starts a plain group? (p = index of that token, npos if none)
	if (p == std::string::npos) return true;
	if (v.isId(p)) return noCallWords().count(v.txt(p)) > 0;
	return !(v.is(p, ")") || v.is(p, "]") || v.is(p, ">") || v.is(p, "}"));
}

// the tokens sig[a..b) are one postfix expression: names, numbers, `.`, `->`, `::`, and whole groups `(..)` / `[..]` after a name; no operator, no cast, no template
bool postfixOnly(const View &v, size_t a, size_t b) {
	if (a >= b || v.is(a, "(") || v.is(a, "[") || v.is(a, "{")) return false;
	static const std::set<std::string> typeWords = {"void", "int", "bool", "char", "short", "long", "float", "double", "unsigned", "signed", "auto", "int8_t", "uint8_t", "int16_t", "uint16_t", "int32_t", "uint32_t", "int64_t", "uint64_t", "size_t", "ptrdiff_t", "i64", "const"};
	if (v.isId(a) && typeWords.count(v.txt(a))) return false; // `(void)[&]() {...}()` is a cast, not a subscript target
	bool prevOperand = false;
	for (size_t k = a; k < b;) {
		if (v.isId(k) || v.tok(k).k == CTK::Num) {
			if (prevOperand) return false; // two operands in a row: a cast or a declaration
			prevOperand = true;
			k++;
		} else if (v.is(k, ".") || v.is(k, "->") || v.is(k, "::")) { prevOperand = false; k++; }
		else if (v.is(k, "(") || v.is(k, "[")) {
			if (!prevOperand || v.mate[k] == std::string::npos || v.mate[k] >= b) return false;
			k = v.mate[k] + 1;
		} else return false;
	}
	return prevOperand;
}

bool hasTopComma(const View &v, size_t a, size_t b) { // a `,` outside every bracket of sig[a..b)
	for (size_t k = a; k < b; k++) {
		if (v.open(k)) { if (v.mate[k] == std::string::npos) return true; k = v.mate[k]; }
		else if (v.is(k, ",")) return true;
	}
	return false;
}

std::string dropParens(const std::string &s) {
	View v(s);
	std::vector<Edit> ed;
	static const std::set<std::string> before = {"=", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<=", ">>=", "return", ",", "(", "[", "{"};
	static const std::set<std::string> after = {";", ",", ")", "]", "}"};
	for (size_t k = 0; k < v.n(); k++) {
		if (!v.is(k, "(") || v.mate[k] == std::string::npos) continue;
		size_t m = v.mate[k], p = k ? k - 1 : std::string::npos;
		if (m == k + 1) continue;
		if (!bareBefore(v, p)) continue;
		bool strip = false;
		if (m + 1 < v.n() && (v.is(m + 1, "->") || v.is(m + 1, ".") || v.is(m + 1, "["))) strip = postfixOnly(v, k + 1, m);
		else if (p != std::string::npos && m + 1 < v.n() && before.count(v.txt(p)) && after.count(v.txt(m + 1)) && !v.is(k + 1, "{") && !hasTopComma(v, k + 1, m)) {
			strip = true;
			if (v.is(p, "(")) { // the `(` of `decltype((x))` and of a declaration `T x((y))` keeps its meaning only with the pair
				size_t pp = p ? p - 1 : std::string::npos;
				static const std::set<std::string> keepWords = {"decltype", "__attribute__", "sizeof", "alignas", "alignof", "noexcept", "typeof", "static_assert", "_Alignas", "asm", "__asm__", "catch", "operator", "typeid", "requires", "explicit"};
				if (pp != std::string::npos && v.isId(pp) && keepWords.count(v.txt(pp))) strip = false;
				if (pp != std::string::npos && v.isId(pp) && !noCallWords().count(v.txt(pp)) && pp >= 1 && (v.isId(pp - 1) || v.is(pp - 1, ">") || v.is(pp - 1, "*") || v.is(pp - 1, "&") || v.is(pp - 1, "::"))) strip = false;
			}
		}
		if (!strip) continue;
		ed.push_back({v.tok(k).a, v.tok(k).b, ""});
		ed.push_back({v.tok(m).a, v.tok(m).b, ""});
	}
	return ed.empty() ? s : apply(s, ed);
}

// may the expression sig[a..b) stand alone as a statement without a `(void)`? (a call, an assignment, an increment; nothing the compiler warns about)
bool plainStatement(const View &v, size_t a, size_t b) {
	if (a >= b) return false;
	if (!(v.isId(a) || v.is(a, "[") || v.is(a, "++") || v.is(a, "--"))) return false;
	if (v.isId(a) && noCallWords().count(v.txt(a))) return false;
	static const std::set<std::string> bad = {"==", "!=", "<=", ">=", "+", "-", "*", "/", "%", "&&", "||", "?", "&", "|", "^", "<<", ">>", "!", "~", ","};
	int angle = 0;
	bool sawCall = false, sawAssign = false;
	for (size_t k = a; k < b; k++) {
		if (v.open(k)) {
			if (v.mate[k] == std::string::npos) return false;
			if (v.is(k, "(")) sawCall = true;
			k = v.mate[k];
			continue;
		}
		std::string w = v.txt(k);
		if (w == "<") { if (k > a && v.isId(k - 1)) angle++; else return false; }
		else if (w == ">") { if (angle > 0) angle--; else return false; }
		else if (w == ">>") { if (angle >= 2) angle -= 2; else return false; }
		else if (angle == 0 && bad.count(w)) return false;
		else if (angle == 0 && (w == "=" || w == "+=" || w == "-=" || w == "*=" || w == "/=" || w == "%=" || w == "&=" || w == "|=" || w == "^=" || w == "<<=" || w == ">>=" || w == "++" || w == "--")) sawAssign = true;
	}
	if (angle != 0) return false;
	if (!sawCall && !sawAssign) return false;
	// `T(x);` and `T<..>(x);` may read as a declaration: keep the cast when the statement is one call of a name that is followed by `(` / `<` / `::` and nothing else
	size_t k = a;
	while (v.isId(k) && (v.is(k + 1, "::"))) k += 2;
	if (v.isId(k) && (v.is(k + 1, "(") || v.is(k + 1, "<"))) {
		size_t e = k + 1;
		if (v.is(e, "<")) { // skip the template arguments
			int d = 0;
			for (; e < b; e++) { if (v.is(e, "<")) d++; else if (v.is(e, ">")) { if (--d == 0) break; } else if (v.is(e, ">>")) { d -= 2; if (d <= 0) break; } else if (v.open(e) && v.mate[e] != std::string::npos) e = v.mate[e]; }
			e++;
		}
		if (v.is(e, "(") && v.mate[e] != std::string::npos && v.mate[e] + 1 == b) return false;
	}
	return true;
}

std::string dropVoid(const std::string &s) {
	View v(s);
	std::vector<Edit> ed;
	for (size_t k = 0; k + 4 < v.n(); k++) {
		if (!(v.is(k, "(") && v.is(k + 1, "void") && v.is(k + 2, ")") && v.is(k + 3, "("))) continue;
		if (k >= 1 && !(v.is(k - 1, ";") || v.is(k - 1, "{") || v.is(k - 1, "}"))) continue; // the start of a statement
		size_t o = k + 3, c = v.mate[o];
		if (c == std::string::npos || !v.is(c + 1, ";")) continue;
		size_t a = o + 1, b = c; // the expression sig[a..b)
		if (v.is(a, "(") && v.mate[a] != std::string::npos && v.mate[a] + 1 == b) { // `((expr, 0))` / `((expr))`
			size_t ia = a + 1, ib = b - 1; // inside the inner group
			// the last top-level comma followed by `0`
			size_t last = std::string::npos;
			for (size_t j = ia; j < ib; j++) {
				if (v.open(j)) { if (v.mate[j] == std::string::npos) { last = std::string::npos; break; } j = v.mate[j]; }
				else if (v.is(j, ",")) last = j;
			}
			if (last != std::string::npos && last + 2 == ib && v.is(last + 1, "0")) { a = ia; b = last; }
			else { a = ia; b = ib; }
		}
		if (!plainStatement(v, a, b)) continue;
		ed.push_back({v.tok(k).a, v.tok(c).b, s.substr(v.tok(a).a, v.tok(b - 1).b - v.tok(a).a)});
	}
	return ed.empty() ? s : apply(s, ed);
}

std::string dropDeadRaise(const std::string &s) {
	View v(s);
	std::vector<Edit> ed;
	for (size_t k = 0; k + 8 < v.n(); k++) {
		if (!(v.is(k, "return") && k >= 1 && (v.is(k - 1, ";") || v.is(k - 1, "{") || v.is(k - 1, "}")))) continue;
		size_t j = k + 1;
		for (; j < v.n(); j++) {
			if (v.open(j)) { if (v.mate[j] == std::string::npos) { j = v.n(); break; } j = v.mate[j]; }
			else if (v.is(j, ";")) break;
		}
		if (j + 6 >= v.n() || !(v.is(j + 1, "ys") && v.is(j + 2, "::") && v.is(j + 3, "raise") && v.is(j + 4, "("))) continue;
		size_t c = v.mate[j + 4];
		if (c == std::string::npos || !v.is(c + 1, ";") || !v.is(c + 2, "}")) continue;
		if (!(v.is(j + 5, "\"TypeError\"") && v.is(j + 6, ",") && v.tok(j + 7).k == CTK::Str && v.txt(j + 7).compare(0, 22, "\"Return type mismatch ") == 0)) continue;
		size_t from = v.tok(j + 1).a;
		while (from > 0 && (s[from - 1] == ' ' || s[from - 1] == '\t' || s[from - 1] == '\n')) from--; // the line it stood on
		ed.push_back({from, v.tok(c + 1).b, ""});
	}
	return ed.empty() ? s : apply(s, ed);
}

bool isTempName(const std::string &w) { // `_t17`: a temporary the emitter wrote without a role
	if (w.size() < 3 || w[0] != '_' || w[1] != 't') return false;
	for (size_t i = 2; i < w.size(); i++) if (!isdigit((unsigned char)w[i])) return false;
	return true;
}

// `int64_t _t3 = _t1;` where both are value temporaries nobody writes or takes the address of: the copy only renames _t1
std::string dropAliases(const std::string &s) {
	View v(s);
	static const std::set<std::string> scalar = {"int64_t", "double", "bool", "size_t", "int", "auto", "uint64_t", "char"};
	std::map<std::string, std::vector<size_t>> occ; // temporaries -> their token indexes
	for (size_t k = 0; k < v.n(); k++) if (v.isId(k) && v.tok(k).b - v.tok(k).a >= 3 && s[v.tok(k).a] == '_' && s[v.tok(k).a + 1] == 't') { std::string w = v.txt(k); if (isTempName(w)) occ[w].push_back(k); }
	static const std::set<std::string> writes = {"=", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<=", ">>=", "++", "--"};
	// a temporary that is a by-value scalar declared with an initializer and never written afterwards: its declaration token index (the type word), else npos
	std::map<std::string, size_t> decl;
	for (auto &[name, ks] : occ) {
		size_t d = std::string::npos;
		bool ok = true;
		for (size_t k : ks) {
			bool declHere = k >= 1 && v.isId(k - 1) && scalar.count(v.txt(k - 1)) && v.is(k + 1, "=") && k >= 2 && (v.is(k - 2, ";") || v.is(k - 2, "{") || v.is(k - 2, "}"));
			if (declHere) { if (d != std::string::npos) ok = false; d = k - 1; continue; }
			if (k >= 1 && (v.is(k - 1, "&") || v.is(k - 1, "&&") || v.is(k - 1, "++") || v.is(k - 1, "--") || v.is(k - 1, ".") || v.is(k - 1, "->") || v.is(k - 1, "::"))) ok = false;
			if (k + 1 < v.n() && writes.count(v.txt(k + 1))) ok = false;
			if (k + 1 < v.n() && (v.is(k + 1, ".") || v.is(k + 1, "->") || v.is(k + 1, "["))) ok = false; // an object, not a plain value
		}
		if (ok && d != std::string::npos) decl[name] = d;
	}
	std::map<std::string, std::string> alias; // X -> Y
	std::vector<Edit> ed;
	for (auto &[x, d] : decl) {
		// d: type word; d+1: X; d+2: `=`; d+3: the initializer
		if (!(v.isId(d + 3) && v.is(d + 4, ";"))) continue;
		std::string y = v.txt(d + 3);
		if (!decl.count(y) || y == x) continue;
		if (v.txt(d) != v.txt(decl[y])) continue; // the same type word: no conversion
		alias[x] = y;
		size_t from = v.tok(d).a;
		while (from > 0 && (s[from - 1] == ' ' || s[from - 1] == '\t' || s[from - 1] == '\n')) from--;
		ed.push_back({from, v.tok(d + 4).b, ""});
	}
	if (alias.empty()) return s;
	auto root = [&](std::string x) { for (int i = 0; i < 64 && alias.count(x); i++) x = alias[x]; return x; };
	for (auto &[x, ks] : occ) {
		if (!alias.count(x)) continue;
		std::string r = root(x);
		for (size_t k : ks) { if (k == decl[x] + 1) continue; ed.push_back({v.tok(k).a, v.tok(k).b, r}); }
	}
	return apply(s, ed);
}

// `[&]() __attribute__((always_inline)) { return EXPR; }()` is `(EXPR)` unless EXPR is only a name or member path (a copy the lambda made)
std::string dropReturnLambdas(const std::string &s) {
	View v(s);
	std::vector<Edit> ed;
	for (size_t k = 0; k + 14 < v.n(); k++) {
		if (!(v.is(k, "[") && v.is(k + 1, "&") && v.is(k + 2, "]") && v.is(k + 3, "(") && v.is(k + 4, ")") && v.is(k + 5, "__attribute__") && v.is(k + 6, "(") && v.is(k + 7, "(") && v.is(k + 8, "always_inline") && v.is(k + 9, ")") && v.is(k + 10, ")") && v.is(k + 11, "{") && v.is(k + 12, "return"))) continue;
		size_t ob = k + 11, cb = v.mate[ob];
		if (cb == std::string::npos || !v.is(cb + 1, "(") || !v.is(cb + 2, ")")) continue;
		size_t a = k + 13, semi = std::string::npos;
		for (size_t j = a; j < cb; j++) {
			if (v.open(j)) { if (v.mate[j] == std::string::npos) break; j = v.mate[j]; }
			else if (v.is(j, ";")) { semi = j; break; }
		}
		if (semi == std::string::npos || semi + 1 != cb || a >= semi) continue;
		bool path = true; // names and member accesses only: an lvalue, the lambda's return copied it
		for (size_t j = a; j < semi; j++) if (!(v.isId(j) || v.is(j, ".") || v.is(j, "->") || v.is(j, "::"))) { path = false; break; }
		if (path) continue;
		ed.push_back({v.tok(k).a, v.tok(cb + 2).b, "(" + s.substr(v.tok(a).a, v.tok(semi - 1).b - v.tok(a).a) + ")"});
	}
	return ed.empty() ? s : apply(s, ed);
}

} // namespace

std::string shapeCpp(const std::string &s) {
	std::string r = s;
	for (int i = 0; i < 4; i++) { // each round exposes the groups inside the ones it removed; it ends when nothing changes
		std::string q = dropParens(r);
		if (q == r) break;
		r = q;
	}
	for (int i = 0; i < 4; i++) { std::string q = dropReturnLambdas(r); if (q == r) break; r = q; }
	for (int i = 0; i < 4; i++) { std::string q = dropAliases(r); if (q == r) break; r = q; }
	for (int i = 0; i < 4; i++) { std::string q = dropParens(r); if (q == r) break; r = q; }
	r = dropVoid(r);
	r = dropParens(r);
	return dropDeadRaise(r);
}

} // namespace ysemit
