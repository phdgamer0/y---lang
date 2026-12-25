// Lays the emitted C++ out: 4 spaces, one statement per line, long lines wrapped at commas and logical operators, a blank line between functions.
// Only white space changes. The result depends on the tokens alone, so formatting a formatted text changes nothing.
#include "strict_emit_lex.hpp"

namespace ysemit {

namespace {

const size_t kWidth = 120;

struct Item;
struct Node { // a token, or a `{ ... }` of statements inside an item
	std::string s;
	bool space = false; // a space before it
	int depth = 0;		// open ( and [ and initialiser braces of the item at this place
	int block = -1;		// index into Fmt::blocks
};
struct Item {
	std::vector<Node> v;
	std::string head; // its first token
	bool pre = false, comment = false, noSpace = false;
};
struct Block {
	std::vector<Item> items;
	bool lambda = false, control = false, record = false, nspace = false;
};

struct Fmt {
	const std::string &src;
	std::vector<std::string> t;
	std::vector<CTK> k;
	std::vector<bool> sp, nl; // white space, a line end before the token
	std::vector<Block> blocks;
	size_t i = 0;
	std::string out;

	explicit Fmt(const std::string &s) : src(s) {
		bool space = false, line = false;
		for (auto &c : lexCpp(s)) {
			if (c.k == CTK::Space) { space = true; if (s[c.a] == '\n') line = true; continue; }
			t.push_back(s.substr(c.a, c.b - c.a));
			while (c.k == CTK::Comment && (t.back().back() == ' ' || t.back().back() == '\t' || t.back().back() == '\r')) t.back().pop_back();
			k.push_back(c.k); sp.push_back(space); nl.push_back(line || t.size() == 1);
			space = line = false;
		}
	}
	bool is(size_t at, const char *w) const { return at < t.size() && k[at] != CTK::Str && k[at] != CTK::Chr && t[at] == w; }
	bool lineComment(size_t at) const { return k[at] == CTK::Comment && t[at][1] == '/'; }

	// the token before `at`'s matching `(`: at is a `)`; npos when there is none
	size_t openOf(size_t at) const {
		int d = 0;
		for (size_t p = at + 1; p-- > 0;) {
			if (is(p, ")")) d++;
			else if (is(p, "(") && --d == 0) return p;
		}
		return std::string::npos;
	}
	bool lambdaAt(size_t brace) const {
		size_t p = brace;
		while (p > 0) {
			p--;
			if (is(p, "]")) return true;
			if (is(p, "mutable") || is(p, "noexcept") || is(p, "const")) continue;
			if (!is(p, ")")) break;
			p = openOf(p);
			if (p == std::string::npos || p == 0) return false;
			if (is(p - 1, "]")) return true;
			if (!is(p - 1, "__attribute__")) return false;
			p--;
		}
		for (size_t n = 0; p > 1 && n < 80; n++, p--) { // `[...](...) -> T {`
			if (is(p, "->")) { if (!is(p - 1, ")")) return false; size_t o = openOf(p - 1); if (o != std::string::npos && o > 1 && is(o - 1, "__attribute__")) return o > 1 && is(o - 2, ")") && lambdaAt(o - 1); return o != std::string::npos && o > 0 && is(o - 1, "]"); }
			if (is(p, "=") || is(p, ";") || is(p, "{") || is(p, "}")) return false;
		}
		return false;
	}
	bool hasStatements(size_t brace) const { // a `;` directly inside
		int d = 0;
		for (size_t p = brace; p < t.size(); p++) {
			if (is(p, "{") || is(p, "(")) d++;
			else if (is(p, "}") || is(p, ")")) { if (--d == 0) return false; }
			else if (d == 1 && is(p, ";")) return true;
		}
		return false;
	}
	static bool recordHead(const std::string &h) { return h == "struct" || h == "class" || h == "union" || h == "template" || h == "namespace" || h == "extern"; }

	void closing(Node &n) { // spaces the brackets and separators never have
		const std::string &s = n.s;
		if (n.block < 0 && (s == ")" || s == "]" || s == "," || s == ";")) n.space = false;
	}
	int parseBlock() { // t[i] is the token after `{` (or the start of the text); ends after its `}`
		Block b;
		while (i < t.size() && !is(i, "}")) b.items.push_back(parseItem());
		if (i < t.size()) i++;
		blocks.push_back(std::move(b));
		return (int)blocks.size() - 1;
	}
	Item parseItem() {
		Item it;
		it.head = t[i];
		if (k[i] == CTK::Pre) { it.pre = true; it.v.push_back({t[i++]}); return it; }
		if (lineComment(i)) { it.comment = true; it.v.push_back({t[i++]}); return it; }
		int depth = 0;
		bool parenSeen = false, assign = false;
		std::vector<bool> init; // the open initialiser braces
		static const std::set<std::string> control = {"if", "for", "while", "else", "do", "switch", "try", "catch"};
		size_t first = i;
		while (i < t.size()) {
			Node n;
			n.s = t[i]; n.space = i > first && sp[i]; n.depth = depth;
			if (i > first && !it.v.empty() && it.v.back().block < 0 && (is(i - 1, "(") || (is(i - 1, "[") && !is(i, "[")))) n.space = false;
			if (i > first && is(i - 1, ",")) n.space = true;
			if (is(i, "{")) {
				bool lam = lambdaAt(i), rec = depth == 0 && recordHead(it.head) && !parenSeen && !assign;
				bool block = lam || rec || i == first || hasStatements(i) || (depth == 0 && !assign && i > first && (is(i - 1, ")") || is(i - 1, "const") || is(i - 1, "override") || is(i - 1, "noexcept") || is(i - 1, "else") || is(i - 1, "do") || is(i - 1, "try")));
				if (block) {
					bool ns = rec && it.head == "namespace", ctl = control.count(it.head) && depth == 0 && !lam;
					n.space = i > first;
					i++;
					n.block = parseBlock();
					Block &b = blocks[(size_t)n.block];
					b.lambda = lam; b.nspace = ns; b.record = rec && !ns; b.control = ctl || i == first;
					it.v.push_back(n);
					if (i >= t.size()) break;
					if (lam || depth > 0) { if (!is(i, "(") && !is(i, "}")) sp[i] = !(is(i, ",") || is(i, ")") || is(i, ";") || is(i, ".") || is(i, "->")); else sp[i] = false; continue; }
					if (is(i, ";")) { sp[i] = false; continue; }
					if (is(i, "else") || is(i, "catch") || (it.head == "do" && is(i, "while"))) { sp[i] = true; continue; }
					break;
				}
				init.push_back(true); depth++;
			} else if (is(i, "}")) {
				if (init.empty()) break; // the end of the enclosing block
				init.pop_back(); n.depth = --depth;
			} else if (is(i, "(") || is(i, "[")) { depth++; if (is(i, "(")) parenSeen = true; }
			else if (is(i, ")") || is(i, "]")) n.depth = --depth;
			else if (is(i, "=") && depth == 0) assign = true;
			closing(n);
			it.v.push_back(n);
			bool endLine = lineComment(i);
			i++;
			if (depth == 0 && is(i - 1, ";")) break;
			if (depth == 0 && is(i - 1, ":") && (it.head == "case" || it.v.size() == 2) && !is(i, ":")) break; // a label
			if (endLine && i < t.size()) sp[i] = true;
		}
		if (i < t.size() && lineComment(i) && !nl[i]) { it.v.push_back({t[i], true}); i++; } // a comment behind the statement
		return it;
	}

	// the item on one line; false when it needs several
	bool flat(const Item &it, std::string &o) const {
		for (size_t q = 0; q < it.v.size(); q++) {
			const Node &n = it.v[q];
			if (n.space && !o.empty()) o += ' ';
			if (n.block < 0) {
				o += n.s;
				if (n.s.compare(0, 2, "//") == 0 && q + 1 < it.v.size()) return false;
			} else {
				const Block &b = blocks[(size_t)n.block];
				if (b.items.empty()) { o += "{}"; continue; }
				if (b.control || b.record || b.nspace || b.items.size() > 1 || b.items[0].pre || b.items[0].comment || b.items[0].v.back().s.compare(0, 2, "//") == 0) return false;
				if (b.items[0].v.back().block >= 0) return false;
				std::string in;
				if (!flat(b.items[0], in)) return false;
				o += "{ " + in + " }";
			}
			if (o.size() > 2 * kWidth) return false;
		}
		return true;
	}
	void put(const std::string &line, int ind) { out.append((size_t)ind * 4, ' '); out += line; out += '\n'; }

	void item(const Item &it, int ind) {
		if (it.pre) { out += it.v[0].s + "\n"; return; }
		std::string one;
		if (flat(it, one) && one.size() + (size_t)ind * 4 <= kWidth) { put(one, ind); return; }
		std::string cur; // the current line
		int curInd = ind;
		size_t q = 0;
		while (q < it.v.size()) {
			size_t e = q; // the tokens up to the next block that has to be opened
			std::vector<std::string> piece;
			for (; e < it.v.size(); e++) {
				const Node &n = it.v[e];
				if (n.block >= 0) {
					Item probe; probe.v.push_back(n); probe.v[0].space = false;
					std::string s;
					if (!flat(probe, s) || s.size() + (size_t)ind * 4 + 4 > kWidth) break;
					piece.push_back(s);
				} else piece.push_back(n.s);
			}
			size_t tail = e < it.v.size() ? 2 : 0; // ` {`
			for (size_t p = q; p < e;) {
				size_t len = cur.size() + (size_t)curInd * 4, best = std::string::npos, x = p;
				int bestDepth = 1 << 30;
				for (; x < e; x++) {
					bool can = x > 0 && it.v[x].space && x > p && (it.v[x - 1].s == "," || it.v[x].s == "&&" || it.v[x].s == "||" || it.v[x].s == "?" || (it.v[x].s == ":" && it.v[x].depth > 0));
					if (can && (len <= kWidth || best == std::string::npos) && it.v[x].depth <= bestDepth) { best = x; bestDepth = it.v[x].depth; }
					len += piece[x - q].size() + (it.v[x].space && len > (size_t)curInd * 4 ? 1 : 0);
					if (piece[x - q].compare(0, 2, "//") == 0) { x++; break; }
					if (len > kWidth && best != std::string::npos) break;
				}
				bool fits = len + (x == e ? tail : 0) <= kWidth;
				size_t stop = fits || best == std::string::npos ? x : best;
				for (; p < stop; p++) { if (it.v[p].space && !cur.empty()) cur += ' '; cur += piece[p - q]; }
				if (p < e) { put(cur, curInd); cur.clear(); curInd = ind + 1; }
			}
			if (e < it.v.size()) {
				const Node &n = it.v[e];
				const Block &b = blocks[(size_t)n.block];
				if (n.space && !cur.empty()) cur += ' ';
				put(cur + "{", curInd);
				if (!b.lambda) curInd = ind; // the body of a function whose head is wrapped
				if (b.nspace) out += '\n';
				body(b, b.nspace ? curInd : curInd + 1, b.record);
				if (b.nspace) out += '\n';
				cur = "}";
				e++;
			}
			q = e;
		}
		put(cur, curInd);
	}
	static bool isDecl(const Item &it) { for (auto &n : it.v) if (n.s == "(" && n.block < 0) return false; return true; }
	void body(const Block &b, int ind, bool record, bool top = false) {
		bool wide = b.nspace || top, prevBig = false, prevPre = false;
		for (size_t q = 0; q < b.items.size(); q++) {
			const Item &it = b.items[q];
			size_t at = out.size();
			item(it, ind);
			bool big = false;
			if (wide && !it.pre && !it.comment) big = std::count(out.begin() + (std::ptrdiff_t)at, out.end(), '\n') > 1;
			bool blank = q > 0 && (record ? !isDecl(it) && isDecl(b.items[q - 1]) && !b.items[q - 1].pre && !b.items[q - 1].comment : (big && !prevPre) || prevBig || (top && prevPre && !it.pre && !big));
			if (wide && q > 0 && it.pre && prevBig) blank = true;
			if (blank) out.insert(at, "\n");
			prevBig = big; prevPre = it.pre && it.head.find("include") == std::string::npos;
		}
	}
	std::string run() {
		int b = parseBlock();
		while (i < t.size()) { int m = parseBlock(); for (auto &x : blocks[(size_t)m].items) blocks[(size_t)b].items.push_back(x); } // (never: a stray `}`)
		out.reserve(src.size() * 5 / 4);
		body(blocks[(size_t)b], 0, false, true);
		return out;
	}
};

} // namespace

std::string formatCpp(const std::string &s) {
	Fmt f(s);
	std::string r = f.run();
	// a guard against a mistake in the layout: the tokens must be the same, else the text stays as it is
	std::vector<CTok> a = lexCpp(r);
	size_t n = 0;
	for (auto &c : a) {
		if (c.k == CTK::Space) continue;
		if (n >= f.t.size() || f.t[n].size() > c.b - c.a || r.compare(c.a, f.t[n].size(), f.t[n]) != 0 || f.t[n].size() != c.b - c.a) return s;
		n++;
	}
	return n == f.t.size() ? r : s;
}

} // namespace ysemit
