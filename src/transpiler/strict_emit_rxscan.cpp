// A Regex pattern known at compile time, turned into a scanner (a C++ struct, see ylt::rxFind in include/ylang/lib_typed.hpp) when a scan without backtracking
// gives exactly what PCRE2 gives. Everything else returns false and the program keeps calling PCRE2.
//
// The accepted pattern is `[^] items [$]` with
//   * items: a single byte (a literal, an escape, `.`, `\d \D \s \S \w \W`, a class `[...]`) with no quantifier, `*`, `+`, `?`, `{n}`, `{n,}` or `{n,m}` (greedy),
//     or a group `( ... )` / `(?: ... )` that holds alternatives and has no quantifier or `?`;
//   * `^` only as the first and `$` only as the last character, no alternative at the top, no flags, no backreference, no lookaround, no lazy or possessive quantifier;
//   * the pattern cannot match the empty text.
// The scan takes the longest run of every loop and never goes back. That is what PCRE2 finds first when going back would not help, so every loop (min < max) must have
// a class disjoint from the bytes that can follow it, an optional group must start with a byte nothing after it can start with (and something must follow it), and the
// alternatives of a group must start with different bytes (none may be empty). Then the first path PCRE2 takes is the only one that can succeed.
#include "strict_emit_internal.hpp"
#include <bitset>
#include <cstdio>
#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

namespace ysemit {
namespace {

using Bits = std::bitset<256>;
int firstByte(const Bits &b) { int i = 0; while (i < 256 && !b[(size_t)i]) i++; return i; } // (bitset::_Find_first exists only in libstdc++)
struct Node;
using Seq = std::vector<Node>;
struct Node {
	bool group = false;
	Bits set;			 // a byte node: the bytes it takes
	int mn = 1, mx = 1;	 // repeat counts, mx < 0: no limit
	int cap = 0;		 // a group: its capture number, 0 for (?: )
	bool opt = false;	 // a group written `( ... )?`
	std::vector<Seq> alts; // a group
};
// what can come next: the bytes, the end of the text, or the end of the pattern (nothing more is asked of the match)
struct Fol {
	Bits b;
	bool eos = false, end = false;
};

struct Parser {
	const std::string &s;
	size_t i = 0;
	int caps = 0, choices = 0;
	bool bol = false, eol = false;
	explicit Parser(const std::string &p) : s(p) {}

	static bool punct(unsigned char c) { return c >= 0x20 && c < 0x7f && !isalnum(c); }
	static Bits digits() { Bits b; for (int c = '0'; c <= '9'; c++) b.set(c); return b; }
	static Bits space() { Bits b; for (int c = 9; c <= 13; c++) b.set(c); b.set(' '); return b; }
	static Bits word() { Bits b = digits(); for (int c = 'a'; c <= 'z'; c++) b.set(c), b.set(c - 32); b.set('_'); return b; }
	// the byte set of `\x` (x after the backslash); cls: it is a set of many bytes, not one
	bool esc(Bits &b, bool &cls) {
		if (i >= s.size()) return false;
		const unsigned char c = (unsigned char)s[i++];
		cls = true;
		switch (c) {
		case 'd': b = digits(); return true;
		case 'D': b = ~digits(); return true;
		case 's': b = space(); return true;
		case 'S': b = ~space(); return true;
		case 'w': b = word(); return true;
		case 'W': b = ~word(); return true;
		}
		cls = false;
		b.reset();
		if (c == 'n') b.set(10);
		else if (c == 'r') b.set(13);
		else if (c == 't') b.set(9);
		else if (c == 'f') b.set(12);
		else if (punct(c)) b.set(c);
		else return false;
		return true;
	}
	bool klass(Bits &out) { // after the `[`
		bool neg = false;
		if (i < s.size() && s[i] == '^') { neg = true; i++; }
		if (i < s.size() && s[i] == ']') return false; // `[]a]`
		Bits set;
		bool first = true;
		for (;;) {
			if (i >= s.size()) return false;
			unsigned char c = (unsigned char)s[i];
			if (c == ']') { i++; break; }
			Bits one;
			bool cls = false;
			int lo = -1;
			if (c == '\\') { i++; if (!esc(one, cls)) return false; if (!cls) lo = firstByte(one); }
			else if (c == '[' || c < 0x20 || c >= 0x7f) return false; // `[:alpha:]`, a byte we do not read
			else if (c == '-' && !(first || (i + 1 < s.size() && s[i + 1] == ']'))) return false; // a `-` that is no range
			else { i++; lo = c; one.set(c); }
			first = false;
			if (lo >= 0 && i + 1 < s.size() && s[i] == '-' && s[i + 1] != ']') { // a range
				i++;
				int hi = -1;
				unsigned char d = (unsigned char)s[i];
				if (d == '\\') { i++; Bits e; bool k = false; if (!esc(e, k) || k) return false; hi = firstByte(e); }
				else if (d >= 0x20 && d < 0x7f && d != '[' && d != '-') { i++; hi = d; }
				else return false;
				if (hi < lo) return false;
				for (int x = lo; x <= hi; x++) set.set(x);
				if (i < s.size() && s[i] == '-' && !(i + 1 < s.size() && s[i + 1] == ']')) return false; // `[a-c-e]`
			} else if (cls && i < s.size() && s[i] == '-' && !(i + 1 < s.size() && s[i + 1] == ']')) return false; // `[\d-x]`
			else set |= one;
		}
		out = neg ? ~set : set;
		return true;
	}
	bool quant(Node &n) {
		if (i >= s.size()) return true;
		const char c = s[i];
		if (c == '*') { n.mn = 0; n.mx = -1; i++; }
		else if (c == '+') { n.mn = 1; n.mx = -1; i++; }
		else if (c == '?') { n.mn = 0; n.mx = 1; i++; }
		else if (c == '{') {
			size_t j = i + 1;
			auto num = [&](int &v) { size_t b = j; v = 0; while (j < s.size() && isdigit((unsigned char)s[j]) && v < 1000) v = v * 10 + (s[j++] - '0'); return j > b; };
			int lo = 0, hi = 0;
			if (!num(lo)) return false;
			hi = lo;
			if (j < s.size() && s[j] == ',') { j++; if (!num(hi)) hi = -1; }
			if (j >= s.size() || s[j] != '}' || lo > 255 || hi > 255 || (hi >= 0 && hi < lo) || (lo == 0 && hi == 0)) return false;
			n.mn = lo; n.mx = hi; i = j + 1;
		}
		return true;
	}
	bool alts(std::vector<Seq> &out, int depth) {
		if (depth > 12) return false;
		for (;;) {
			Seq q;
			if (!seq(q, depth) || ++choices > 40) return false; // (each alternative is an `else if`, and cl nests at most about 80 blocks)
			out.push_back(std::move(q));
			if (i < s.size() && s[i] == '|') { i++; continue; }
			return true;
		}
	}
	bool seq(Seq &q, int depth) {
		while (i < s.size() && s[i] != '|' && s[i] != ')') {
			const unsigned char c = (unsigned char)s[i];
			Node n;
			if (c == '^') { if (depth || i || !q.empty()) return false; bol = true; i++; continue; }
			if (c == '$') { if (depth || i + 1 != s.size()) return false; eol = true; i++; continue; }
			if (c == '(') {
				i++;
				n.group = true;
				if (i < s.size() && s[i] == '?') { if (i + 1 >= s.size() || s[i + 1] != ':') return false; i += 2; }
				else if (++caps > 15) return false; // (more groups than a RxM holds)
				else n.cap = caps;
				if (!alts(n.alts, depth + 1) || i >= s.size() || s[i] != ')') return false;
				i++;
				if (i < s.size() && s[i] == '?') { n.opt = true; i++; }
			} else {
				i++;
				if (c == '[') { if (!klass(n.set)) return false; }
				else if (c == '.') n.set = ~Bits().set(10);
				else if (c == '\\') { bool cls; if (!esc(n.set, cls)) return false; }
				else if (strchr("*+?{}]", c) || c < 0x20 || c >= 0x7f) return false;
				else n.set.set(c);
				if (!quant(n)) return false;
			}
			q.push_back(std::move(n));
		}
		return !q.empty() || depth == 0; // an empty alternative
	}
};

bool nullable(const Node &n);
bool seqNullable(const Seq &q) { for (const Node &n : q) if (!nullable(n)) return false; return true; }
bool nullable(const Node &n) {
	if (!n.group) return n.mn == 0;
	if (n.opt) return true;
	for (const Seq &a : n.alts) if (seqNullable(a)) return true;
	return false;
}
// the bytes a node can start with
Bits startOf(const Node &n);
// what can come first in q[from..] and then `after`
Fol firstOf(const Seq &q, size_t from, const Fol &after) {
	Fol r;
	for (size_t j = from; j < q.size(); j++) {
		r.b |= startOf(q[j]);
		if (!nullable(q[j])) return r;
	}
	r.b |= after.b;
	r.eos = after.eos;
	r.end = after.end;
	return r;
}
Bits startOf(const Node &n) {
	if (!n.group) return n.set;
	Bits b;
	for (const Seq &a : n.alts) b |= firstOf(a, 0, Fol()).b;
	return b;
}
// every loop, optional group and alternative of q can be decided by the next byte (see the top of the file); `after`: what follows q
bool decidable(const Seq &q, const Fol &after) {
	for (size_t j = 0; j < q.size(); j++) {
		const Node &n = q[j];
		const Fol rest = firstOf(q, j + 1, after);
		if (!n.group) {
			if (n.mn != n.mx && (n.set & rest.b).any()) return false;
			continue;
		}
		if (n.opt && ((startOf(n) & rest.b).any() || rest.end)) return false;
		if (n.alts.size() > 1 || n.opt) {
			Bits seen;
			for (const Seq &a : n.alts) {
				if (seqNullable(a)) return false;
				const Bits f = firstOf(a, 0, Fol()).b;
				if ((seen & f).any()) return false;
				seen |= f;
			}
		}
		for (const Seq &a : n.alts) if (!decidable(a, rest)) return false;
	}
	return true;
}

// ---- C++ text
std::string chr(int c) {
	if (c == '\'') return "'\\''";
	if (c == '\\') return "'\\\\'";
	if (c == '\n') return "'\\n'";
	if (c == '\r') return "'\\r'";
	if (c == '\t') return "'\\t'";
	if (c >= 0x20 && c < 0x7f) return std::string("'") + (char)c + "'";
	return std::to_string(c);
}
std::string lit(const std::string &s) { // a C++ string literal
	std::string r = "\"";
	for (unsigned char c : s) {
		if (c == '"' || c == '\\' || c == '?' || c < 0x20 || c >= 0x7f) { char b[8]; snprintf(b, sizeof b, "\\%03o", c); r += b; } // (octal, three digits: the next byte cannot join it)
		else r += (char)c;
	}
	return r + "\"";
}
// the test "v is in b" as a C++ expression
std::string test(const Bits &b, const std::string &v) {
	const bool neg = b.count() > 128;
	const Bits t = neg ? ~b : b;
	std::vector<std::string> terms;
	for (int c = 0; c < 256; c++) {
		if (!t[c]) continue;
		int e = c;
		while (e + 1 < 256 && t[e + 1]) e++;
		if (e - c >= 2) terms.push_back("(" + v + " >= " + chr(c) + " && " + v + " <= " + chr(e) + ")");
		else for (int x = c; x <= e; x++) terms.push_back(v + " == " + chr(x));
		c = e;
	}
	if (terms.empty()) return neg ? "true" : "false";
	if (neg && terms.size() == 1 && terms[0][0] != '(') return v + " != " + terms[0].substr(v.size() + 4);
	std::string r;
	for (size_t k = 0; k < terms.size(); k++) r += (k ? " || " : "") + terms[k];
	return neg ? "!(" + r + ")" : terms.size() > 1 ? "(" + r + ")" : r;
}

struct Gen {
	std::string out;
	void line(int d, const std::string &t) { out += std::string((size_t)d * 4, ' ') + t + "\n"; }
	void seq(const Seq &q, int d) {
		for (size_t j = 0; j < q.size(); j++) {
			const Node &n = q[j];
			if (!n.group && n.mn == 1 && n.mx == 1 && n.set.count() == 1) { // a run of literal bytes
				std::string run;
				size_t k = j;
				for (; k < q.size() && !q[k].group && q[k].mn == 1 && q[k].mx == 1 && q[k].set.count() == 1; k++) run += (char)firstByte(q[k].set);
				if (run.size() == 1) line(d, "if (p >= n || s[p] != " + chr((unsigned char)run[0]) + ") return false;"), line(d, "p++;");
				else line(d, "if (n - p < " + std::to_string(run.size()) + " || memcmp(s + p, " + lit(run) + ", " + std::to_string(run.size()) + ")) return false;"), line(d, "p += " + std::to_string(run.size()) + ";");
				j = k - 1;
				continue;
			}
			if (!n.group) { loop(n, d); continue; }
			const std::string a = n.cap ? "ov[" + std::to_string(2 * n.cap) + "]" : "", z = n.cap ? "ov[" + std::to_string(2 * n.cap + 1) + "]" : "";
			int dd = d;
			if (n.opt) { line(d, "if (p < n && " + test(startOf(n), "s[p]") + ") {"); dd++; }
			if (n.cap) line(dd, a + " = p;");
			if (n.alts.size() == 1) seq(n.alts[0], dd);
			else {
				for (size_t k = 0; k < n.alts.size(); k++) {
					line(dd, std::string(k ? "} else " : "") + "if (p < n && " + test(firstOf(n.alts[k], 0, Fol()).b, "s[p]") + ") {");
					seq(n.alts[k], dd + 1);
				}
				line(dd, "} else return false;");
			}
			if (n.cap) line(dd, z + " = p;");
			if (n.opt) line(d, "}");
		}
	}
	void loop(const Node &n, int d) {
		const std::string t = test(n.set, "s[p]"), mn = std::to_string(n.mn), mx = std::to_string(n.mx);
		if (n.mn == 1 && n.mx == 1) { line(d, "if (p >= n || !(" + test(n.set, "s[p]") + ")) return false;"), line(d, "p++;"); return; }
		if (n.mn == 0 && n.mx == 1) { line(d, "if (p < n && (" + t + ")) p++;"); return; }
		if (n.mn == n.mx && n.mn <= 4) {
			std::string c = "n - p < " + mn;
			for (int k = 0; k < n.mn; k++) c += " || !(" + test(n.set, "s[p + " + std::to_string(k) + "]") + ")";
			line(d, "if (" + c + ") return false;");
			line(d, "p += " + mn + ";");
			return;
		}
		line(d, "{");
		line(d + 1, "size_t q = p;");
		if (n.mx >= 0) line(d + 1, "const size_t lim = n - p > " + mx + " ? p + " + mx + " : n;");
		line(d + 1, "while (q < " + std::string(n.mx >= 0 ? "lim" : "n") + " && (" + test(n.set, "s[q]") + ")) q++;");
		if (n.mn == 1) line(d + 1, "if (q == p) return false;");
		else if (n.mn > 1) line(d + 1, "if (q - p < " + mn + ") return false;");
		line(d + 1, "p = q;");
		line(d, "}");
	}
};
bool anyShy(const Seq &q, bool inChoice) { // a capture group that a match may skip (inside an optional group or an alternative)
	for (const Node &n : q) {
		if (!n.group) continue;
		if (n.cap && (inChoice || n.opt)) return true;
		const bool ch = inChoice || n.opt || n.alts.size() > 1;
		for (const Seq &a : n.alts) if (anyShy(a, ch)) return true;
	}
	return false;
}
} // namespace

bool rxScanBuild(const std::string &pattern, const std::string &name, std::string &out) {
	static const bool lf = [] { uint32_t nl = 0; return pcre2_config(PCRE2_CONFIG_NEWLINE, &nl) >= 0 && nl == PCRE2_NEWLINE_LF; }(); // `.` and `$` mean "\n" only
	if (!lf || getenv("YMM_NO_RXSCAN") || pattern.empty() || pattern.size() > 600) return false;
	Parser ps(pattern);
	std::vector<Seq> top;
	if (!ps.alts(top, 0) || ps.i != pattern.size() || top.size() != 1) return false;
	const Seq &q = top[0];
	Fol after;
	if (ps.eol) { after.b.set('\n'); after.eos = true; } // `$` also takes the end, or a "\n" that ends the text
	else after.end = true;
	const Fol all = firstOf(q, 0, after);
	if (q.empty() || all.eos || all.end || !decidable(q, after)) return false; // (the pattern could match the empty text)
	int groups = ps.caps;
	Gen g;
	std::string shown = pattern; // quotes are shown as ~: lowerStmtExprs reads a quote in a comment as the start of a literal
	for (char &ch : shown) if (ch == '"' || ch == '\'') ch = '~';
	g.line(0, "// the scanner of the pattern " + shown + " "); // (the space: a pattern that ends in a backslash must not join the next line)
	g.line(0, "struct " + name + " {");
	g.line(1, "static constexpr const char *pattern = " + lit(pattern) + ";");
	g.line(1, "static constexpr size_t patternLen = " + std::to_string(pattern.size()) + ";");
	g.line(1, "static constexpr size_t groups = " + std::to_string(groups) + ";");
	g.line(1, std::string("static constexpr bool bol = ") + (ps.bol ? "true" : "false") + ";");
	g.line(1, "static bool first(unsigned char c) { return " + test(all.b, "c") + "; }");
	g.line(1, "static bool at(const unsigned char *s, size_t n, size_t p, size_t *ov) {");
	if (anyShy(q, false)) g.line(2, "for (size_t i = 2; i < " + std::to_string(2 * groups + 2) + "; i++) ov[i] = ylt::RxUnset;");
	g.line(2, "const size_t p0 = p;");
	g.seq(q, 2);
	if (ps.eol) g.line(2, "if (!(p == n || (p + 1 == n && s[p] == '\\n'))) return false;");
	g.line(2, "ov[0] = p0;");
	g.line(2, "ov[1] = p;");
	g.line(2, "return true;");
	g.line(1, "}");
	g.line(0, "};");
	out = g.out;
	return true;
}

} // namespace ysemit
