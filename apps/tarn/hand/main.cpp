// Hand-written C++17 version of apps/tarn/src/*.ymm: the same lexer, parser, compiler to stack code and stack machine, written the way
// a C++ programmer would: a std::variant value (nil, bool, int64, double, std::string, shared_ptr to an object), a tree of nodes, a vector of
// instructions, C++ exceptions for tarn errors. Same messages and traces on stderr, same output on stdout.
// Strings are bytes (the test programs are ASCII); floats print like Python's repr; int() and random() of bad arguments are not diagnosed.
#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

// ---- Random.Generator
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
		s2 ^= s0;
		s3 ^= s1;
		s1 ^= s2;
		s0 ^= s3;
		s2 ^= t;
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

// ---- errors
struct TarnError {
	std::string message;
	int at_line, at_col;
	TarnError(std::string m, int l, int c = 0) : message(std::move(m)), at_line(l), at_col(c) {}
	std::string show(const std::string &file) const { return file + ":" + std::to_string(at_line) + (at_col == 0 ? "" : ":" + std::to_string(at_col)) + ": " + message; }
};

// ---- tokens
enum class T { END, NUMBER, STRING, NAME, KEYWORD, OP };
struct Token {
	T kind;
	std::string text;
	int line, col;
	std::string describe() const { return kind == T::END ? "end of file" : "'" + text + "'"; }
};

static const std::set<std::string> KEYWORDS = {"let", "fn", "if", "else", "while", "for", "in", "return", "break", "continue", "true", "false", "nil", "and", "or", "not", "try", "catch", "throw"};
static const char *const OPS[] = {"==", "!=", "<=", ">=", "+=", "-=", "=>", "..", "+", "-", "*", "/", "%", "<", ">", "=", "(", ")", "[", "]", "{", "}", ",", ":", ".", ";"};
static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static bool is_letter(char c) { return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

static std::vector<Token> lex(const std::string &cs) {
	std::vector<Token> out;
	size_t n = cs.size(), i = 0, start = 0;
	int line = 1;
	while (i < n) {
		char c = cs[i];
		int col = (int)(i - start + 1);
		if (c == '\n') {
			line++;
			i++;
			start = i;
			continue;
		}
		if (c == ' ' || c == '\t' || c == '\r') {
			i++;
			continue;
		}
		if (c == '#') {
			while (i < n && cs[i] != '\n') i++;
			continue;
		}
		if (is_digit(c)) {
			size_t j = i;
			while (j < n && is_digit(cs[j])) j++;
			if (j + 1 < n && cs[j] == '.' && is_digit(cs[j + 1])) {
				j++;
				while (j < n && is_digit(cs[j])) j++;
			}
			out.push_back({T::NUMBER, cs.substr(i, j - i), line, col});
			i = j;
			continue;
		}
		if (is_letter(c)) {
			size_t j = i;
			while (j < n && (is_letter(cs[j]) || is_digit(cs[j]))) j++;
			std::string word = cs.substr(i, j - i);
			out.push_back({KEYWORDS.count(word) ? T::KEYWORD : T::NAME, word, line, col});
			i = j;
			continue;
		}
		if (c == '"') {
			std::string text;
			size_t j = i + 1;
			for (;;) {
				if (j >= n || cs[j] == '\n') throw TarnError("unterminated string", line, col);
				if (cs[j] == '"') break;
				if (cs[j] == '\\' && j + 1 < n) {
					j++;
					char e = cs[j];
					if (e == 'n') text += '\n';
					else if (e == 't') text += '\t';
					else if (e == '"') text += '"';
					else if (e == '\\') text += '\\';
					else throw TarnError(std::string("unknown escape \\") + e, line, (int)(j - start));
				} else text += cs[j];
				j++;
			}
			out.push_back({T::STRING, text, line, col});
			i = j + 1;
			continue;
		}
		std::string op;
		for (const char *o : OPS)
			if (cs.compare(i, strlen(o), o) == 0) {
				op = o;
				break;
			}
		if (op.empty()) throw TarnError(std::string("unexpected character '") + c + "'", line, col);
		out.push_back({T::OP, op, line, col});
		i += op.size();
	}
	out.push_back({T::END, "", line, (int)(n - start + 1)});
	return out;
}

// ---- the tree
enum class N { Lit, Name, Unary, Binary, Call, Index, List, Map, Fn, Block, Let, Assign, ExprStmt, If, While, For, Return, Jump, Throw, Try };
struct Node;
using NodeP = std::shared_ptr<Node>;
struct Node {
	N kind;
	int line;
	std::string s1, s2;           // Lit: kind, text. Name: name. Unary/Binary: op. Fn: name. Let/For/Try: name. Jump: word
	NodeP a, b, c;                // Unary arg; Binary left,right; Call fn; Index base,key; Let value; Assign target,value; If test,yes,no; While test,body; For source,body; Try body,handler
	std::vector<NodeP> list, list2; // Call args; List items; Map keys,values; Block stmts
	std::vector<std::string> params;
	Node(N k, int l) : kind(k), line(l) {}
};
static NodeP mk(N k, int line) { return std::make_shared<Node>(k, line); }

// ---- the parser
static const std::unordered_map<std::string, int> PRECEDENCE = {{"or", 1}, {"and", 2}, {"==", 3}, {"!=", 3}, {"<", 4}, {"<=", 4}, {">", 4}, {">=", 4}, {"in", 4}, {"..", 5}, {"+", 6}, {"-", 6}, {"*", 7}, {"/", 7}, {"%", 7}};

class Parser {
	std::vector<Token> tokens;
	size_t at = 0;
	const Token &peek() const { return tokens[at]; }
	Token next() { return tokens[at++]; }
	bool is_op(const char *t) const { return peek().kind == T::OP && peek().text == t; }
	bool is_word(const char *t) const { return peek().kind == T::KEYWORD && peek().text == t; }
	bool accept(const char *t) {
		if (is_op(t) || is_word(t)) {
			at++;
			return true;
		}
		return false;
	}
	TarnError fail(const std::string &expected) const {
		const Token &t = peek();
		return TarnError("expected " + expected + ", found " + t.describe(), t.line, t.col);
	}
	void expect(const char *t) {
		if (!accept(t)) throw fail(std::string("'") + t + "'");
	}
	std::string name() {
		if (peek().kind != T::NAME) throw fail("a name");
		return next().text;
	}
	NodeP block() {
		int line = peek().line;
		expect("{");
		auto b = mk(N::Block, line);
		while (!is_op("}")) {
			if (peek().kind == T::END) throw fail("'}'");
			b->list.push_back(statement());
		}
		at++;
		return b;
	}
	std::vector<std::string> params() {
		std::vector<std::string> out;
		expect("(");
		if (accept(")")) return out;
		for (;;) {
			std::string p = name();
			if (std::find(out.begin(), out.end(), p) != out.end()) throw TarnError("parameter " + p + " appears twice", peek().line);
			out.push_back(p);
			if (accept(")")) return out;
			expect(",");
		}
	}
	NodeP function_after(int line, const std::string &nm) {
		auto f = mk(N::Fn, line);
		f->s1 = nm;
		f->params = params();
		if (accept("=>")) {
			auto body = mk(N::Block, line);
			auto r = mk(N::Return, line);
			r->a = expression(1);
			body->list.push_back(r);
			f->a = body;
		} else f->a = block();
		return f;
	}
	NodeP if_after(int line) {
		auto n = mk(N::If, line);
		n->a = expression(1);
		n->b = block();
		if (!accept("else")) return n;
		int at_line = peek().line;
		if (accept("if")) n->c = if_after(at_line);
		else n->c = block();
		return n;
	}
	NodeP statement() {
		const Token t = peek();
		if (t.kind == T::KEYWORD) {
			const std::string &w = t.text;
			if (w == "let") {
				at++;
				auto n = mk(N::Let, t.line);
				n->s1 = name();
				expect("=");
				n->a = expression(1);
				expect(";");
				return n;
			}
			if (w == "if") {
				at++;
				return if_after(t.line);
			}
			if (w == "while") {
				at++;
				auto n = mk(N::While, t.line);
				n->a = expression(1);
				n->b = block();
				return n;
			}
			if (w == "for") {
				at++;
				auto n = mk(N::For, t.line);
				n->s1 = name();
				expect("in");
				n->a = expression(1);
				n->b = block();
				return n;
			}
			if (w == "return") {
				at++;
				auto n = mk(N::Return, t.line);
				if (accept(";")) return n;
				n->a = expression(1);
				expect(";");
				return n;
			}
			if (w == "break" || w == "continue") {
				at++;
				expect(";");
				auto n = mk(N::Jump, t.line);
				n->s1 = w;
				return n;
			}
			if (w == "throw") {
				at++;
				auto n = mk(N::Throw, t.line);
				n->a = expression(1);
				expect(";");
				return n;
			}
			if (w == "try") {
				at++;
				auto n = mk(N::Try, t.line);
				n->a = block();
				expect("catch");
				n->s1 = name();
				n->b = block();
				return n;
			}
			if (w == "fn" && tokens[at + 1].kind == T::NAME) {
				at++;
				auto n = mk(N::Let, t.line);
				n->s1 = name();
				n->a = function_after(t.line, n->s1);
				return n;
			}
		}
		if (is_op("{")) return block();
		NodeP left = expression(1);
		if (is_op("=") || is_op("+=") || is_op("-=")) {
			if (!(left->kind == N::Name || left->kind == N::Index)) throw TarnError("this cannot be assigned to", t.line, t.col);
			std::string op = next().text;
			NodeP value = expression(1);
			expect(";");
			auto n = mk(N::Assign, t.line);
			n->a = left;
			if (op == "=") n->b = value;
			else {
				auto bin = mk(N::Binary, t.line);
				bin->s1 = std::string(1, op[0]);
				bin->a = left;
				bin->b = value;
				n->b = bin;
			}
			return n;
		}
		expect(";");
		auto n = mk(N::ExprStmt, t.line);
		n->a = left;
		return n;
	}
	NodeP expression(int lowest) {
		NodeP left = unary();
		for (;;) {
			const Token t = peek();
			if (t.kind == T::STRING) return left;
			auto it = PRECEDENCE.find(t.text);
			if (it == PRECEDENCE.end()) return left;
			int level = it->second;
			if (level < lowest) return left;
			at++;
			auto b = mk(N::Binary, t.line);
			b->s1 = t.text;
			b->a = left;
			b->b = expression(level + 1);
			left = b;
		}
	}
	NodeP unary() {
		const Token t = peek();
		if (accept("-") || accept("not")) {
			auto u = mk(N::Unary, t.line);
			u->s1 = t.text;
			u->a = unary();
			return u;
		}
		NodeP e = primary();
		for (;;) {
			int line = peek().line;
			if (accept("(")) {
				auto c = mk(N::Call, line);
				c->a = e;
				c->list = sequence(")");
				e = c;
			} else if (accept("[")) {
				auto x = mk(N::Index, line);
				x->a = e;
				x->b = expression(1);
				expect("]");
				e = x;
			} else if (accept(".")) {
				auto x = mk(N::Index, line);
				x->a = e;
				auto k = mk(N::Lit, line);
				k->s1 = "string";
				k->s2 = name();
				x->b = k;
				e = x;
			} else return e;
		}
	}
	std::vector<NodeP> sequence(const char *close) {
		std::vector<NodeP> out;
		while (!accept(close)) {
			out.push_back(expression(1));
			if (!is_op(close)) expect(",");
		}
		return out;
	}
	NodeP primary() {
		const Token t = next();
		switch (t.kind) {
		case T::NUMBER: {
			auto l = mk(N::Lit, t.line);
			l->s1 = t.text.find('.') != std::string::npos ? "float" : "int";
			l->s2 = t.text;
			return l;
		}
		case T::STRING: {
			auto l = mk(N::Lit, t.line);
			l->s1 = "string";
			l->s2 = t.text;
			return l;
		}
		case T::NAME: {
			auto n = mk(N::Name, t.line);
			n->s1 = t.text;
			return n;
		}
		case T::KEYWORD:
			if (t.text == "true" || t.text == "false" || t.text == "nil") {
				auto l = mk(N::Lit, t.line);
				l->s1 = l->s2 = t.text;
				return l;
			}
			if (t.text == "fn") return function_after(t.line, "fn");
			break;
		case T::OP:
			if (t.text == "(") {
				NodeP e = expression(1);
				expect(")");
				return e;
			}
			if (t.text == "[") {
				auto l = mk(N::List, t.line);
				l->list = sequence("]");
				return l;
			}
			if (t.text == "{") {
				auto m = mk(N::Map, t.line);
				while (!accept("}")) {
					Token k = next();
					if (k.kind != T::NAME && k.kind != T::STRING) {
						at--;
						throw fail("a key");
					}
					auto lit = mk(N::Lit, k.line);
					lit->s1 = "string";
					lit->s2 = k.text;
					m->list.push_back(lit);
					expect(":");
					m->list2.push_back(expression(1));
					if (!is_op("}")) expect(",");
				}
				return m;
			}
			break;
		default: break;
		}
		at--;
		throw fail("an expression");
	}

public:
	explicit Parser(std::vector<Token> t) : tokens(std::move(t)) {}
	NodeP program() {
		auto b = mk(N::Block, 1);
		while (peek().kind != T::END) b->list.push_back(statement());
		return b;
	}
};
static NodeP parse(const std::string &source) { return Parser(lex(source)).program(); }

// ---- values
struct Obj;
using ObjP = std::shared_ptr<Obj>;
struct Nil {};
using Value = std::variant<Nil, bool, int64_t, double, std::string, ObjP>;
enum Idx { I_NIL, I_BOOL, I_INT, I_FLOAT, I_STR, I_OBJ };

struct Code {
	std::string name;
	int arity;
	std::vector<int64_t> ops; // pairs: op, arg
	std::vector<int> lines;
	std::vector<Value> constants;
	std::vector<std::shared_ptr<Code>> inner;
	std::vector<std::pair<bool, int>> captures;
	int slots;
	Code(std::string n, int a) : name(std::move(n)), arity(a), slots(a) {}
};
using CodeP = std::shared_ptr<Code>;
enum class OK { Cell, Closure, Builtin, Arr, Table };
struct Obj {
	OK kind;
	explicit Obj(OK k) : kind(k) {}
	virtual ~Obj() = default;
};
struct Cell : Obj {
	Value value;
	explicit Cell(Value v) : Obj(OK::Cell), value(std::move(v)) {}
};
using CellP = std::shared_ptr<Cell>;
struct Closure : Obj {
	CodeP code;
	std::vector<CellP> cells;
	Closure(CodeP c, std::vector<CellP> cs) : Obj(OK::Closure), code(std::move(c)), cells(std::move(cs)) {}
};
struct Builtin : Obj {
	std::string name;
	int id, arity;
	Builtin(std::string n, int i, int a) : Obj(OK::Builtin), name(std::move(n)), id(i), arity(a) {}
};
struct Arr : Obj {
	std::vector<Value> items;
	explicit Arr(std::vector<Value> v) : Obj(OK::Arr), items(std::move(v)) {}
};
struct Table : Obj {
	std::map<std::string, Value> map; // sorted: every use of the keys wants them sorted
	Table() : Obj(OK::Table) {}
};

static const Value NIL{Nil{}};
static OK okind(const Value &v) { return std::get<ObjP>(v)->kind; }
static bool is_obj(const Value &v, OK k) { return v.index() == I_OBJ && okind(v) == k; }
template <class O> static O &as(const Value &v) { return static_cast<O &>(*std::get<ObjP>(v)); }

static std::string kind_of(const Value &v) {
	switch (v.index()) {
	case I_NIL: return "nil";
	case I_BOOL: return "bool";
	case I_INT: return "int";
	case I_FLOAT: return "float";
	case I_STR: return "string";
	}
	switch (okind(v)) {
	case OK::Arr: return "list";
	case OK::Table: return "map";
	default: return "function";
	}
}
static bool truthy(const Value &v) {
	if (v.index() == I_BOOL) return std::get<bool>(v);
	return v.index() != I_NIL;
}
static std::string float_repr(double x) {
	if (std::isnan(x)) return "nan";
	if (std::isinf(x)) return x < 0 ? "-inf" : "inf";
	char buf[64];
	auto r = std::to_chars(buf, buf + sizeof buf, x, std::chars_format::scientific);
	std::string s(buf, r.ptr);
	size_t e = s.find('e');
	std::string mant = s.substr(0, e);
	int exp = std::atoi(s.c_str() + e + 1);
	bool neg = mant[0] == '-';
	if (neg) mant.erase(0, 1);
	std::string digits;
	for (char c : mant)
		if (c != '.') digits += c;
	std::string out;
	if (exp < -4 || exp >= 16) {
		out = digits.substr(0, 1) + (digits.size() > 1 ? "." + digits.substr(1) : "");
		char eb[16];
		std::snprintf(eb, sizeof eb, "e%c%02d", exp < 0 ? '-' : '+', std::abs(exp));
		out += eb;
	} else if (exp < 0) out = "0." + std::string(-exp - 1, '0') + digits;
	else if ((int)digits.size() <= exp + 1) out = digits + std::string(exp + 1 - digits.size(), '0') + ".0";
	else out = digits.substr(0, exp + 1) + "." + digits.substr(exp + 1);
	return neg ? "-" + out : out;
}
static std::string replaced(std::string s, const std::string &from, const std::string &to) {
	for (size_t p = 0; (p = s.find(from, p)) != std::string::npos; p += to.size()) s.replace(p, from.size(), to);
	return s;
}
static std::string show(const Value &v, bool nested = false, int depth = 0) {
	if (v.index() == I_NIL) return "nil";
	if (v.index() == I_STR) {
		const std::string &s = std::get<std::string>(v);
		return nested ? "\"" + replaced(replaced(replaced(s, "\\", "\\\\"), "\"", "\\\""), "\n", "\\n") + "\"" : s;
	}
	if (depth > 20) return "...";
	if (v.index() == I_OBJ) {
		switch (okind(v)) {
		case OK::Arr: {
			std::string out = "[";
			bool first = true;
			for (const Value &x : as<Arr>(v).items) out += (first ? "" : ", ") + show(x, true, depth + 1), first = false;
			return out + "]";
		}
		case OK::Table: {
			std::string out = "{";
			bool first = true;
			for (const auto &[k, x] : as<Table>(v).map) out += (first ? "" : ", ") + k + ": " + show(x, true, depth + 1), first = false;
			return out + "}";
		}
		case OK::Closure: return "<fn " + as<Closure>(v).code->name + "/" + std::to_string(as<Closure>(v).code->arity) + ">";
		case OK::Builtin: return "<builtin " + as<Builtin>(v).name + ">";
		default: return "<cell>";
		}
	}
	if (v.index() == I_BOOL) return std::get<bool>(v) ? "true" : "false";
	if (v.index() == I_INT) return std::to_string(std::get<int64_t>(v));
	return float_repr(std::get<double>(v));
}
static bool same(const Value &a, const Value &b) {
	if (is_obj(a, OK::Arr)) {
		if (!is_obj(b, OK::Arr)) return false;
		auto &x = as<Arr>(a).items, &y = as<Arr>(b).items;
		if (x.size() != y.size()) return false;
		for (size_t i = 0; i < x.size(); i++)
			if (!same(x[i], y[i])) return false;
		return true;
	}
	if (is_obj(a, OK::Table)) {
		if (!is_obj(b, OK::Table)) return false;
		auto &x = as<Table>(a).map, &y = as<Table>(b).map;
		if (x.size() != y.size()) return false;
		for (const auto &[k, v] : x) {
			auto it = y.find(k);
			if (it == y.end() || !same(v, it->second)) return false;
		}
		return true;
	}
	if (a.index() == I_INT && b.index() == I_FLOAT) return (double)std::get<int64_t>(a) == std::get<double>(b);
	if (a.index() == I_FLOAT && b.index() == I_INT) return (double)std::get<int64_t>(b) == std::get<double>(a);
	if (a.index() != b.index()) return false;
	switch (a.index()) {
	case I_NIL: return true;
	case I_BOOL: return std::get<bool>(a) == std::get<bool>(b);
	case I_INT: return std::get<int64_t>(a) == std::get<int64_t>(b);
	case I_FLOAT: return std::get<double>(a) == std::get<double>(b);
	case I_STR: return std::get<std::string>(a) == std::get<std::string>(b);
	}
	return std::get<ObjP>(a) == std::get<ObjP>(b);
}

// ---- the compiler
enum Op { CONST, NIL_, TRUE_, FALSE_, LOAD, STORE, LOAD_CELL, STORE_CELL, NEW_CELL, LOAD_CAPTURE, STORE_CAPTURE, LOAD_GLOBAL, STORE_GLOBAL, CLOSURE, POP, ADD, SUB, MUL, DIV, MOD, RANGE, EQ, NE, LT, LE, GT, GE, IN, NEG, NOT, JUMP, JUMP_IF_NOT, JUMP_KEEP_IF_NOT, JUMP_KEEP_IF, CALL, RETURN, LIST, MAP, INDEX, SET_INDEX, ITER, NEXT, TRY, END_TRY, THROW };
static const char *const OP_NAMES[] = {"CONST", "NIL", "TRUE", "FALSE", "LOAD", "STORE", "LOAD_CELL", "STORE_CELL", "NEW_CELL", "LOAD_CAPTURE", "STORE_CAPTURE", "LOAD_GLOBAL", "STORE_GLOBAL", "CLOSURE", "POP", "ADD", "SUB", "MUL", "DIV", "MOD", "RANGE", "EQ", "NE", "LT", "LE", "GT", "GE", "IN", "NEG", "NOT", "JUMP", "JUMP_IF_NOT", "JUMP_KEEP_IF_NOT", "JUMP_KEEP_IF", "CALL", "RETURN", "LIST", "MAP", "INDEX", "SET_INDEX", "ITER", "NEXT", "TRY", "END_TRY", "THROW"};
static const std::unordered_map<std::string, Op> BINARY = {{"+", ADD}, {"-", SUB}, {"*", MUL}, {"/", DIV}, {"%", MOD}, {"..", RANGE}, {"==", EQ}, {"!=", NE}, {"<", LT}, {"<=", LE}, {">", GT}, {">=", GE}, {"in", IN}};

struct Globals {
	std::unordered_map<std::string, int> numbers;
	std::vector<std::string> names;
	int number(const std::string &name) {
		auto it = numbers.find(name);
		if (it != numbers.end()) return it->second;
		numbers[name] = (int)names.size();
		names.push_back(name);
		return (int)names.size() - 1;
	}
};

static void walk(const NodeP &n, bool inside, std::set<std::string> &out) {
	if (!n) return;
	switch (n->kind) {
	case N::Name:
		if (inside) out.insert(n->s1);
		return;
	case N::Fn: walk(n->a, true, out); return;
	case N::Block:
		for (auto &s : n->list) walk(s, inside, out);
		return;
	case N::ExprStmt: walk(n->a, inside, out); return;
	case N::Let: walk(n->a, inside, out); return;
	case N::Assign: walk(n->a, inside, out), walk(n->b, inside, out); return;
	case N::Unary: walk(n->a, inside, out); return;
	case N::Binary: walk(n->a, inside, out), walk(n->b, inside, out); return;
	case N::Call:
		walk(n->a, inside, out);
		for (auto &x : n->list) walk(x, inside, out);
		return;
	case N::Index: walk(n->a, inside, out), walk(n->b, inside, out); return;
	case N::List:
		for (auto &x : n->list) walk(x, inside, out);
		return;
	case N::Map:
		for (auto &x : n->list2) walk(x, inside, out);
		return;
	case N::If: walk(n->a, inside, out), walk(n->b, inside, out), walk(n->c, inside, out); return;
	case N::While: walk(n->a, inside, out), walk(n->b, inside, out); return;
	case N::For: walk(n->a, inside, out), walk(n->b, inside, out); return;
	case N::Return: walk(n->a, inside, out); return;
	case N::Throw: walk(n->a, inside, out); return;
	case N::Try: walk(n->a, inside, out), walk(n->b, inside, out); return;
	default: return;
	}
}
static std::set<std::string> shared_names(const NodeP &n) {
	std::set<std::string> out;
	walk(n, false, out);
	return out;
}

struct Local {
	std::string name;
	int slot, depth;
	bool cell;
};
struct Loop {
	int start, tries;
	std::vector<int> breaks;
};

class FnCompiler {
public:
	CodeP code;
	FnCompiler *outer;
	Globals &globals;
	std::set<std::string> shared;
	std::vector<Local> locals;
	std::vector<std::string> captured;
	int depth = 0;
	std::vector<Loop> loops;
	int tries = 0;

	FnCompiler(const std::string &name, const std::vector<std::string> &params, FnCompiler *o, Globals &g, std::set<std::string> sh) : code(std::make_shared<Code>(name, (int)params.size())), outer(o), globals(g), shared(std::move(sh)) {
		for (const std::string &p : params) {
			int slot = declare(p);
			if (shared.count(p)) emit(NEW_CELL, slot, 0);
		}
	}
	void top(const NodeP &tree) {
		for (auto &s : tree->list) statement(s);
		emit(NIL_, 0, 0);
		emit(RETURN, 0, 0);
	}
	void body(const NodeP &b) {
		depth = 1;
		for (auto &s : b->list) statement(s);
		emit(NIL_, 0, b->line);
		emit(RETURN, 0, b->line);
	}
	// the number of the capture, -1 when no function around this one has the name
	int capture(const std::string &name) {
		auto known = std::find(captured.begin(), captured.end(), name);
		if (known != captured.end()) return (int)(known - captured.begin());
		if (outer) {
			for (auto l = outer->locals.rbegin(); l != outer->locals.rend(); ++l)
				if (l->name == name) {
					code->captures.push_back({true, l->slot});
					captured.push_back(name);
					return (int)captured.size() - 1;
				}
			int up = outer->capture(name);
			if (up >= 0) {
				code->captures.push_back({false, up});
				captured.push_back(name);
				return (int)captured.size() - 1;
			}
		}
		return -1;
	}

private:
	int emit(Op op, int64_t arg, int line) {
		code->ops.push_back(op);
		code->ops.push_back(arg);
		code->lines.push_back(line);
		return (int)code->lines.size() - 1;
	}
	int here() const { return (int)code->lines.size(); }
	void patch(int at) { code->ops[at * 2 + 1] = here(); }
	int constant(Value v) {
		code->constants.push_back(std::move(v));
		return (int)code->constants.size() - 1;
	}
	int declare(const std::string &name) {
		int slot = (int)locals.size();
		locals.push_back({name, slot, depth, shared.count(name) > 0});
		code->slots = std::max(code->slots, slot + 1);
		return slot;
	}
	const Local *local(const std::string &name) const {
		for (auto l = locals.rbegin(); l != locals.rend(); ++l)
			if (l->name == name) return &*l;
		return nullptr;
	}
	void close_scope(size_t keep) {
		while (locals.size() > keep) locals.pop_back();
		depth--;
	}
	void block(const NodeP &b) {
		size_t keep = locals.size();
		depth++;
		for (auto &s : b->list) statement(s);
		close_scope(keep);
	}
	void store(const std::string &name, int line, bool fresh) {
		if (const Local *v = local(name)) {
			if (fresh && v->cell) {
				emit(STORE, v->slot, line);
				emit(NEW_CELL, v->slot, line);
			} else emit(v->cell ? STORE_CELL : STORE, v->slot, line);
			return;
		}
		int c = capture(name);
		if (c >= 0) {
			emit(STORE_CAPTURE, c, line);
			return;
		}
		if (!fresh && !globals.numbers.count(name)) throw TarnError(name + " is not defined", line);
		emit(STORE_GLOBAL, globals.number(name), line);
	}
	void bind(const std::string &name, int line) {
		if (depth > 0) declare(name);
		store(name, line, true);
	}
	void end_loop() {
		Loop loop = std::move(loops.back());
		loops.pop_back();
		for (int b : loop.breaks) patch(b);
	}
	void statement(const NodeP &n) {
		switch (n->kind) {
		case N::ExprStmt:
			expression(n->a);
			emit(POP, 0, n->line);
			return;
		case N::Let: {
			if (n->a->kind == N::Fn) { // a function may call itself: the name exists before the body
				if (depth > 0) {
					int slot = declare(n->s1);
					if (shared.count(n->s1)) {
						emit(NIL_, 0, n->line);
						emit(STORE, slot, n->line);
						emit(NEW_CELL, slot, n->line);
					}
				} else globals.number(n->s1);
				expression(n->a);
				store(n->s1, n->line, false);
				return;
			}
			expression(n->a);
			bind(n->s1, n->line);
			return;
		}
		case N::Assign:
			if (n->a->kind == N::Name) {
				expression(n->b);
				store(n->a->s1, n->line, false);
				return;
			}
			if (n->a->kind == N::Index) {
				expression(n->a->a);
				expression(n->a->b);
				expression(n->b);
				emit(SET_INDEX, 0, n->line);
			}
			return;
		case N::Block: block(n); return;
		case N::If: {
			expression(n->a);
			int jump = emit(JUMP_IF_NOT, 0, n->line);
			statement(n->b);
			if (n->c) {
				int done = emit(JUMP, 0, n->line);
				patch(jump);
				statement(n->c);
				patch(done);
			} else patch(jump);
			return;
		}
		case N::While: {
			int start = here();
			expression(n->a);
			int out = emit(JUMP_IF_NOT, 0, n->line);
			loops.push_back({start, tries, {}});
			statement(n->b);
			emit(JUMP, start, n->line);
			patch(out);
			end_loop();
			return;
		}
		case N::For: {
			size_t keep = locals.size();
			depth++;
			expression(n->a);
			emit(ITER, 0, n->line);
			int source = declare(" source");
			emit(STORE, source, n->line);
			int at = declare(" at");
			emit(CONST, constant(Value(int64_t(0))), n->line);
			emit(STORE, at, n->line);
			int start = here();
			int out = emit(NEXT, source, n->line); // pushes the next item, or jumps: the target is the argument of the JUMP after it
			emit(JUMP, 0, n->line);
			bind(n->s1, n->line);
			loops.push_back({start, tries, {}});
			statement(n->b);
			emit(JUMP, start, n->line);
			patch(out + 1);
			end_loop();
			close_scope(keep);
			return;
		}
		case N::Jump: {
			if (loops.empty()) throw TarnError(n->s1 + " outside a loop", n->line);
			Loop &loop = loops.back();
			for (int i = loop.tries; i < tries; i++) emit(END_TRY, 0, n->line);
			if (n->s1 == "continue") emit(JUMP, loop.start, n->line);
			else loop.breaks.push_back(emit(JUMP, 0, n->line));
			return;
		}
		case N::Return:
			if (n->a) expression(n->a);
			else emit(NIL_, 0, n->line);
			emit(RETURN, 0, n->line);
			return;
		case N::Throw:
			expression(n->a);
			emit(THROW, 0, n->line);
			return;
		case N::Try: {
			int handler = emit(TRY, 0, n->line);
			tries++;
			statement(n->a);
			tries--;
			emit(END_TRY, 0, n->line);
			int done = emit(JUMP, 0, n->line);
			patch(handler);
			size_t keep = locals.size();
			depth++;
			bind(n->s1, n->line);
			statement(n->b);
			close_scope(keep);
			patch(done);
			return;
		}
		default: throw TarnError("cannot compile node", n->line);
		}
	}
	void expression(const NodeP &n) {
		switch (n->kind) {
		case N::Lit: {
			const std::string &k = n->s1;
			if (k == "nil") emit(NIL_, 0, n->line);
			else if (k == "true") emit(TRUE_, 0, n->line);
			else if (k == "false") emit(FALSE_, 0, n->line);
			else if (k == "int") {
				errno = 0;
				char *end;
				long long v = std::strtoll(n->s2.c_str(), &end, 10);
				if (errno) throw TarnError("the number " + n->s2 + " is too large", n->line);
				emit(CONST, constant(Value(int64_t(v))), n->line);
			} else if (k == "float") emit(CONST, constant(Value(std::strtod(n->s2.c_str(), nullptr))), n->line);
			else emit(CONST, constant(Value(n->s2)), n->line);
			return;
		}
		case N::Name: {
			if (const Local *l = local(n->s1)) {
				emit(l->cell ? LOAD_CELL : LOAD, l->slot, n->line);
				return;
			}
			int c = capture(n->s1);
			if (c >= 0) {
				emit(LOAD_CAPTURE, c, n->line);
				return;
			}
			emit(LOAD_GLOBAL, globals.number(n->s1), n->line);
			return;
		}
		case N::Unary:
			expression(n->a);
			emit(n->s1 == "-" ? NEG : NOT, 0, n->line);
			return;
		case N::Binary: {
			expression(n->a);
			if (n->s1 == "and" || n->s1 == "or") {
				int jump = emit(n->s1 == "and" ? JUMP_KEEP_IF_NOT : JUMP_KEEP_IF, 0, n->line);
				expression(n->b);
				patch(jump);
				return;
			}
			expression(n->b);
			emit(BINARY.at(n->s1), 0, n->line);
			return;
		}
		case N::Call:
			expression(n->a);
			for (auto &a : n->list) expression(a);
			emit(CALL, (int64_t)n->list.size(), n->line);
			return;
		case N::Index:
			expression(n->a);
			expression(n->b);
			emit(INDEX, 0, n->line);
			return;
		case N::List:
			for (auto &i : n->list) expression(i);
			emit(LIST, (int64_t)n->list.size(), n->line);
			return;
		case N::Map:
			for (size_t i = 0; i < n->list.size(); i++) {
				expression(n->list[i]);
				expression(n->list2[i]);
			}
			emit(MAP, (int64_t)n->list.size(), n->line);
			return;
		case N::Fn: {
			FnCompiler inner(n->s1, n->params, this, globals, shared_names(n->a));
			inner.body(n->a);
			code->inner.push_back(inner.code);
			emit(CLOSURE, (int64_t)code->inner.size() - 1, n->line);
			return;
		}
		default: throw TarnError("cannot compile node", n->line);
		}
	}
};
static CodeP compile(const NodeP &tree, Globals &globals) {
	FnCompiler f("main", {}, nullptr, globals, shared_names(tree));
	f.top(tree);
	return f.code;
}
static std::string pad_left(const std::string &s, size_t w) { return s.size() >= w ? s : std::string(w - s.size(), ' ') + s; }
static std::string pad_right(const std::string &s, size_t w) { return s.size() >= w ? s : s + std::string(w - s.size(), ' '); }
static std::string disassemble(const Code &code) {
	std::string out = "fn " + code.name + "/" + std::to_string(code.arity) + " slots=" + std::to_string(code.slots) + " captures=" + std::to_string(code.captures.size());
	for (size_t i = 0; i < code.ops.size() / 2; i++) {
		std::string l = pad_left(std::to_string(i), 4) + " " + pad_left(std::to_string(code.lines[i]), 4) + " " + pad_right(OP_NAMES[code.ops[i * 2]], 16) + " " + std::to_string(code.ops[i * 2 + 1]);
		l.erase(l.find_last_not_of(" \t\n\r") + 1);
		out += "\n" + l;
	}
	for (const auto &c : code.inner) out += "\n" + disassemble(*c);
	return out;
}

// ---- the machine
struct Thrown {
	Value value;
	int at_line;
};
struct Frame {
	std::shared_ptr<Closure> closure;
	Code *code;
	size_t base;
	size_t at = 0;
};
struct Handler {
	size_t frames, height;
	int64_t target;
};
static const std::pair<const char *, int> BUILTINS[] = {{"print", -1}, {"len", 1}, {"push", 2}, {"pop", 1}, {"keys", 1}, {"str", 1}, {"int", 1}, {"type", 1}, {"map", 2}, {"sort", 1}, {"join", 2}, {"chars", 1}, {"random", 1}, {"floor", 1}, {"assert", 2}};

static double real(const Value &v) { return v.index() == I_INT ? (double)std::get<int64_t>(v) : v.index() == I_FLOAT ? std::get<double>(v) : 0.0; }
static bool is_num(const Value &v) { return v.index() == I_INT || v.index() == I_FLOAT; }
static Value whole(int64_t r, bool overflow, int line) {
	if (overflow) throw TarnError("the result is too large for an int", line);
	return Value(r);
}
static Value texts_of(const std::vector<std::string> &xs) {
	std::vector<Value> out;
	out.reserve(xs.size());
	for (const auto &x : xs) out.emplace_back(x);
	return Value(ObjP(std::make_shared<Arr>(std::move(out))));
}
static bool less(const Value &a, const Value &b, int line) {
	if (a.index() == I_STR && b.index() == I_STR) return std::get<std::string>(a) < std::get<std::string>(b);
	if (is_num(a) && is_num(b)) return real(a) < real(b);
	throw TarnError("cannot sort a " + kind_of(a) + " with a " + kind_of(b), line);
}
static std::vector<Value> sorted_values(const std::vector<Value> &items, int line) {
	if (items.size() < 2) return items;
	size_t half = items.size() / 2;
	auto a = sorted_values(std::vector<Value>(items.begin(), items.begin() + half), line);
	auto b = sorted_values(std::vector<Value>(items.begin() + half, items.end()), line);
	std::vector<Value> out;
	size_t i = 0, j = 0;
	while (i < a.size() || j < b.size()) {
		if (j == b.size() || (i < a.size() && !less(b[j], a[i], line))) out.push_back(a[i++]);
		else out.push_back(b[j++]);
	}
	return out;
}
static Value index_of(const Value &base, const Value &key, int line) {
	if (is_obj(base, OK::Table)) {
		if (key.index() == I_STR) {
			auto &m = as<Table>(base).map;
			auto it = m.find(std::get<std::string>(key));
			if (it != m.end()) return it->second;
			throw TarnError("no key " + show(key, true), line);
		}
		throw TarnError("a map key is a string, not a " + kind_of(key), line);
	}
	if (key.index() == I_INT) {
		int64_t i = std::get<int64_t>(key);
		if (is_obj(base, OK::Arr)) {
			auto &items = as<Arr>(base).items;
			if (i < 0 || i >= (int64_t)items.size()) throw TarnError("index " + std::to_string(i) + " is outside a list of " + std::to_string(items.size()), line);
			return items[i];
		}
		if (base.index() == I_STR) {
			auto &s = std::get<std::string>(base);
			if (i < 0 || i >= (int64_t)s.size()) throw TarnError("index " + std::to_string(i) + " is outside a string of " + std::to_string(s.size()), line);
			return Value(std::string(1, s[i]));
		}
	}
	throw TarnError("cannot index a " + kind_of(base) + " with a " + kind_of(key), line);
}
static void set_index(const Value &base, const Value &key, Value v, int line) {
	if (is_obj(base, OK::Table) && key.index() == I_STR) {
		as<Table>(base).map[std::get<std::string>(key)] = std::move(v);
		return;
	}
	if (is_obj(base, OK::Arr) && key.index() == I_INT) {
		auto &items = as<Arr>(base).items;
		int64_t i = std::get<int64_t>(key);
		if (i < 0 || i >= (int64_t)items.size()) throw TarnError("index " + std::to_string(i) + " is outside a list of " + std::to_string(items.size()), line);
		items[i] = std::move(v);
		return;
	}
	throw TarnError("cannot set a " + kind_of(key) + " in a " + kind_of(base), line);
}
static Value mkarr(std::vector<Value> v) { return Value(ObjP(std::make_shared<Arr>(std::move(v)))); }

class Machine {
public:
	Globals &names;
	std::vector<Value> globals;
	std::vector<bool> known;
	std::vector<Value> stack;
	std::vector<Frame> frames;
	std::vector<Handler> handlers;
	Generator random;
	int64_t budget, steps = 0;

	Machine(Globals &g, int64_t seed, int64_t budget_) : names(g), random(seed), budget(budget_) {
		stack.reserve(1024);
		for (size_t i = 0; i < sizeof BUILTINS / sizeof *BUILTINS; i++) define_global(names.number(BUILTINS[i].first), Value(ObjP(std::make_shared<Builtin>(BUILTINS[i].first, (int)i, BUILTINS[i].second))));
	}
	void run(const CodeP &code) {
		grow();
		enter(std::make_shared<Closure>(code, std::vector<CellP>{}), 0, 0);
		for (;;) {
			try {
				loop();
				return;
			} catch (Thrown &e) {
				if (handlers.empty()) throw TarnError("uncaught: " + show(e.value, true), e.at_line);
				recover(e.value);
			} catch (TarnError &e) {
				if (handlers.empty()) throw;
				recover(Value(e.message));
			}
		}
	}
	std::vector<std::string> trace() const {
		std::vector<std::string> out;
		for (auto f = frames.rbegin(); f != frames.rend(); ++f) out.push_back("  in " + f->code->name + " at line " + std::to_string(f->code->lines[f->at > 0 ? f->at - 1 : 0]));
		return out;
	}

private:
	void recover(Value v) {
		Handler h = handlers.back();
		handlers.pop_back();
		while (frames.size() > h.frames) frames.pop_back();
		stack.resize(h.height);
		frames.back().at = h.target;
		stack.push_back(std::move(v));
	}
	Cell &cell(size_t at) {
		if (is_obj(stack[at], OK::Cell)) return as<Cell>(stack[at]);
		throw TarnError("not a cell", 0);
	}
	void grow() {
		while (globals.size() < names.names.size()) {
			globals.push_back(NIL);
			known.push_back(false);
		}
	}
	void define_global(int i, Value v) {
		grow();
		globals[i] = std::move(v);
		known[i] = true;
	}
	void enter(const std::shared_ptr<Closure> &c, int args, int line) {
		if (args != c->code->arity) throw TarnError(c->code->name + " takes " + std::to_string(c->code->arity) + " arguments, got " + std::to_string(args), line);
		if (frames.size() > 2000) throw TarnError("too many nested calls", line);
		frames.push_back({c, c->code.get(), stack.size() - args});
		for (int i = args; i < c->code->slots; i++) stack.push_back(NIL);
	}
	Value pop() {
		Value v = std::move(stack.back());
		stack.pop_back();
		return v;
	}
	void loop() {
		Frame *f = &frames.back();
		for (;;) {
			if (++steps > budget) throw TarnError("stopped after " + std::to_string(budget) + " steps", f->code->lines[f->at]);
			const int64_t op = f->code->ops[f->at * 2], arg = f->code->ops[f->at * 2 + 1];
			const int line = f->code->lines[f->at];
			f->at++;
			if (op == LOAD) stack.push_back(stack[f->base + arg]);
			else if (op == CONST) stack.push_back(f->code->constants[arg]);
			else if (op == STORE) {
				Value v = pop();
				stack[f->base + arg] = std::move(v);
			} else if (op == LOAD_GLOBAL) {
				if (arg >= (int64_t)known.size() || !known[arg]) throw TarnError(names.names[arg] + " is not defined", line);
				stack.push_back(globals[arg]);
			} else if (op >= ADD && op <= IN) {
				Value b = pop();
				Value a = pop();
				stack.push_back(binary(op, a, b, line));
			} else if (op == JUMP) f->at = arg;
			else if (op == JUMP_IF_NOT) {
				if (!truthy(pop())) f->at = arg;
			} else if (op == CALL) {
				call(arg, line);
				f = &frames.back();
			} else if (op == RETURN) {
				Value v = pop();
				stack.resize(f->base);
				while (!handlers.empty() && handlers.back().frames == frames.size()) handlers.pop_back();
				frames.pop_back();
				if (frames.empty()) return;
				stack.pop_back(); // the function itself
				stack.push_back(std::move(v));
				f = &frames.back();
			} else if (op == POP) stack.pop_back();
			else if (op == INDEX) {
				Value key = pop();
				Value base = pop();
				stack.push_back(index_of(base, key, line));
			} else if (op == SET_INDEX) {
				Value v = pop();
				Value key = pop();
				Value base = pop();
				set_index(base, key, std::move(v), line);
			} else if (op == NEXT) {
				const Value &source = stack[f->base + arg];
				Value &at = stack[f->base + arg + 1];
				if (is_obj(source, OK::Arr) && at.index() == I_INT) {
					int64_t i = std::get<int64_t>(at);
					auto &items = as<Arr>(source).items;
					if (i < (int64_t)items.size()) {
						Value item = items[i];
						stack[f->base + arg + 1] = Value(i + 1);
						stack.push_back(std::move(item));
						f->at++;
					}
				}
			} else rare(op, arg, line, *f);
		}
	}
	void rare(int64_t op, int64_t arg, int line, Frame &f) {
		switch (op) {
		case NIL_: stack.push_back(NIL); break;
		case TRUE_: stack.push_back(Value(true)); break;
		case FALSE_: stack.push_back(Value(false)); break;
		case NEW_CELL: stack[f.base + arg] = Value(ObjP(std::make_shared<Cell>(stack[f.base + arg]))); break;
		case LOAD_CELL: stack.push_back(cell(f.base + arg).value); break;
		case STORE_CELL: {
			Value v = pop();
			cell(f.base + arg).value = std::move(v);
			break;
		}
		case LOAD_CAPTURE: stack.push_back(f.closure->cells[arg]->value); break;
		case STORE_CAPTURE: f.closure->cells[arg]->value = pop(); break;
		case STORE_GLOBAL: define_global((int)arg, pop()); break;
		case CLOSURE: {
			CodeP code = f.code->inner[arg];
			std::vector<CellP> cells;
			for (const auto &c : code->captures) {
				if (c.first) cells.push_back(std::static_pointer_cast<Cell>(std::get<ObjP>(stack[f.base + c.second])));
				else cells.push_back(f.closure->cells[c.second]);
			}
			stack.push_back(Value(ObjP(std::make_shared<Closure>(code, std::move(cells)))));
			break;
		}
		case NEG: {
			Value v = pop();
			if (v.index() == I_INT) stack.push_back(Value(-std::get<int64_t>(v)));
			else if (v.index() == I_FLOAT) stack.push_back(Value(-std::get<double>(v)));
			else throw TarnError("cannot negate a " + kind_of(v), line);
			break;
		}
		case NOT: stack.push_back(Value(!truthy(pop()))); break;
		case JUMP_KEEP_IF_NOT:
			if (truthy(stack.back())) stack.pop_back();
			else f.at = arg;
			break;
		case JUMP_KEEP_IF:
			if (truthy(stack.back())) f.at = arg;
			else stack.pop_back();
			break;
		case LIST: {
			size_t start = stack.size() - arg;
			std::vector<Value> items(std::make_move_iterator(stack.begin() + start), std::make_move_iterator(stack.end()));
			stack.resize(start);
			stack.push_back(mkarr(std::move(items)));
			break;
		}
		case MAP: {
			auto t = std::make_shared<Table>();
			size_t start = stack.size() - arg * 2;
			for (int64_t i = 0; i < arg; i++)
				if (stack[start + i * 2].index() == I_STR) t->map[std::get<std::string>(stack[start + i * 2])] = stack[start + i * 2 + 1];
			stack.resize(start);
			stack.push_back(Value(ObjP(t)));
			break;
		}
		case ITER: {
			Value v = pop();
			if (is_obj(v, OK::Arr)) stack.push_back(v);
			else if (is_obj(v, OK::Table)) {
				std::vector<std::string> keys;
				for (auto &kv : as<Table>(v).map) keys.push_back(kv.first);
				stack.push_back(texts_of(keys));
			} else if (v.index() == I_STR) {
				std::vector<std::string> cs;
				for (char c : std::get<std::string>(v)) cs.emplace_back(1, c);
				stack.push_back(texts_of(cs));
			} else throw TarnError("cannot loop over a " + kind_of(v), line);
			break;
		}
		case TRY: handlers.push_back({frames.size(), stack.size(), arg}); break;
		case END_TRY: handlers.pop_back(); break;
		case THROW: throw Thrown{pop(), line};
		default: throw TarnError("bad instruction " + std::to_string(op), line);
		}
	}
	void call(int64_t args, int line) {
		size_t at = stack.size() - args - 1;
		Value fn = stack[at];
		if (is_obj(fn, OK::Closure)) {
			enter(std::static_pointer_cast<Closure>(std::get<ObjP>(fn)), (int)args, line);
			return;
		}
		if (is_obj(fn, OK::Builtin)) {
			Builtin &b = as<Builtin>(fn);
			if (b.arity >= 0 && args != b.arity) throw TarnError(b.name + " takes " + std::to_string(b.arity) + " arguments, got " + std::to_string(args), line);
			std::vector<Value> given(std::make_move_iterator(stack.begin() + at + 1), std::make_move_iterator(stack.end()));
			Value v = builtin(b.name, given, line);
			stack.resize(at);
			stack.push_back(std::move(v));
			return;
		}
		throw TarnError("cannot call a " + kind_of(fn), line);
	}
	Value binary(int64_t op, const Value &a, const Value &b, int line) {
		if (a.index() == I_INT && b.index() == I_INT) {
			int64_t x = std::get<int64_t>(a), y = std::get<int64_t>(b), r;
			switch (op) {
			case ADD: return whole(0, __builtin_add_overflow(x, y, &r), line), Value(r);
			case SUB: return whole(0, __builtin_sub_overflow(x, y, &r), line), Value(r);
			case MUL: return whole(0, __builtin_mul_overflow(x, y, &r), line), Value(r);
			case LT: return Value(x < y);
			case LE: return Value(x <= y);
			case GT: return Value(x > y);
			case GE: return Value(x >= y);
			case DIV:
				if (y == 0) throw TarnError("division by zero", line);
				return Value((double)x / (double)y);
			case MOD: {
				if (y == 0) throw TarnError("division by zero", line);
				if (y == -1) return Value(int64_t(0));
				int64_t m = x % y;
				if (m != 0 && ((m < 0) != (y < 0))) m += y;
				return Value(m);
			}
			case RANGE: {
				std::vector<Value> out;
				if (y > x) out.reserve(y - x);
				for (int64_t i = x; i < y; i++) out.emplace_back(i);
				return mkarr(std::move(out));
			}
			default: break;
			}
		}
		if (op == EQ) return Value(same(a, b));
		if (op == NE) return Value(!same(a, b));
		if (op == IN) {
			if (is_obj(b, OK::Arr)) {
				for (const Value &x : as<Arr>(b).items)
					if (same(a, x)) return Value(true);
				return Value(false);
			}
			if (is_obj(b, OK::Table)) return Value(a.index() == I_STR && as<Table>(b).map.count(std::get<std::string>(a)) > 0);
			if (b.index() == I_STR && a.index() == I_STR) return Value(std::get<std::string>(b).find(std::get<std::string>(a)) != std::string::npos);
			if (b.index() != I_STR) throw TarnError("cannot look inside a " + kind_of(b), line);
		}
		if (a.index() == I_STR) {
			const std::string &s = std::get<std::string>(a);
			if (op == ADD) return Value(s + show(b));
			if (op == MUL && b.index() == I_INT) {
				std::string out;
				for (int64_t i = 0; i < std::get<int64_t>(b); i++) out += s;
				return Value(out);
			}
			if (b.index() == I_STR) {
				const std::string &t = std::get<std::string>(b);
				if (op == LT) return Value(s < t);
				if (op == LE) return Value(s <= t);
				if (op == GT) return Value(s > t);
				if (op == GE) return Value(s >= t);
			}
		}
		if (op == ADD) {
			if (b.index() == I_STR) return Value(show(a) + std::get<std::string>(b));
			if (is_obj(a, OK::Arr) && is_obj(b, OK::Arr)) {
				std::vector<Value> items = as<Arr>(a).items;
				items.insert(items.end(), as<Arr>(b).items.begin(), as<Arr>(b).items.end());
				return mkarr(std::move(items));
			}
		}
		if (is_num(a) && is_num(b)) {
			double x = real(a), y = real(b);
			switch (op) {
			case ADD: return Value(x + y);
			case SUB: return Value(x - y);
			case MUL: return Value(x * y);
			case DIV:
				if (y == 0.0) throw TarnError("division by zero", line);
				return Value(x / y);
			case LT: return Value(x < y);
			case LE: return Value(x <= y);
			case GT: return Value(x > y);
			case GE: return Value(x >= y);
			default: break;
			}
		}
		throw TarnError(std::string("cannot use ") + OP_NAMES[op] + " on " + kind_of(a) + " and " + kind_of(b), line);
	}
	Value builtin(const std::string &name, std::vector<Value> &args, int line) {
		if (name == "print") {
			std::string out;
			for (size_t i = 0; i < args.size(); i++) out += (i ? " " : "") + show(args[i]);
			std::cout << out << "\n";
			return NIL;
		}
		if (name == "len") {
			if (args[0].index() == I_STR) return Value((int64_t)std::get<std::string>(args[0]).size());
			if (is_obj(args[0], OK::Arr)) return Value((int64_t)as<Arr>(args[0]).items.size());
			if (is_obj(args[0], OK::Table)) return Value((int64_t)as<Table>(args[0]).map.size());
		} else if (name == "push") {
			if (is_obj(args[0], OK::Arr)) {
				as<Arr>(args[0]).items.push_back(args[1]);
				return args[0];
			}
		} else if (name == "pop") {
			if (is_obj(args[0], OK::Arr)) {
				auto &items = as<Arr>(args[0]).items;
				if (items.empty()) throw TarnError("pop from an empty list", line);
				Value v = std::move(items.back());
				items.pop_back();
				return v;
			}
		} else if (name == "keys") {
			if (is_obj(args[0], OK::Table)) {
				std::vector<std::string> keys;
				for (auto &kv : as<Table>(args[0]).map) keys.push_back(kv.first);
				return texts_of(keys);
			}
		} else if (name == "str") return Value(show(args[0]));
		else if (name == "type") return Value(kind_of(args[0]));
		else if (name == "int") {
			if (args[0].index() == I_INT) return args[0];
			if (args[0].index() == I_FLOAT) return Value((int64_t)std::get<double>(args[0]));
			if (args[0].index() == I_STR) {
				const std::string &s = std::get<std::string>(args[0]);
				size_t i = (!s.empty() && (s[0] == '+' || s[0] == '-')) ? 1 : 0;
				bool ok = i < s.size();
				for (size_t j = i; j < s.size(); j++) ok = ok && is_digit(s[j]);
				if (!ok) throw TarnError("not a number: " + show(args[0], true), line);
				return Value((int64_t)std::stoll(s));
			}
		} else if (name == "map") throw TarnError("map is written in tarn", line);
		else if (name == "sort") {
			if (is_obj(args[0], OK::Arr)) return mkarr(sorted_values(as<Arr>(args[0]).items, line));
		} else if (name == "join") {
			if (is_obj(args[0], OK::Arr) && args[1].index() == I_STR) {
				std::string out;
				bool first = true;
				for (const Value &x : as<Arr>(args[0]).items) out += (first ? "" : std::get<std::string>(args[1])) + show(x), first = false;
				return Value(out);
			}
		} else if (name == "chars") {
			if (args[0].index() == I_STR) {
				std::vector<std::string> cs;
				for (char c : std::get<std::string>(args[0])) cs.emplace_back(1, c);
				return texts_of(cs);
			}
		} else if (name == "random") {
			if (args[0].index() == I_INT) return Value(random.below(std::get<int64_t>(args[0])));
		} else if (name == "floor") {
			if (args[0].index() == I_FLOAT) return Value((int64_t)std::floor(std::get<double>(args[0])));
			if (args[0].index() == I_INT) return args[0];
		} else if (name == "assert") {
			if (!truthy(args[0])) throw TarnError("assertion failed: " + show(args[1]), line);
			return NIL;
		}
		std::string kinds;
		for (size_t i = 0; i < args.size(); i++) kinds += (i ? " and a " : "") + kind_of(args[i]);
		throw TarnError(name + " cannot take a " + kinds, line);
	}
};

static const char *const PRELUDE = "fn map(xs, f) { let out = []; for x in xs { push(out, f(x)); } return out; }\nfn filter(xs, f) { let out = []; for x in xs { if f(x) { push(out, x); } } return out; }\nfn fold(xs, start, f) { let acc = start; for x in xs { acc = f(acc, x); } return acc; }\nfn sum(xs) { return fold(xs, 0, fn(a, b) => a + b); }\n";

static int run(const std::string &file, const std::string &source, int64_t seed, const std::string &mode) {
	Globals globals;
	Machine machine(globals, seed, 200000000);
	try {
		machine.run(compile(parse(PRELUDE), globals));
		CodeP code = compile(parse(source), globals);
		if (mode == "--code") {
			std::cout << disassemble(*code) << "\n";
			return 0;
		}
		machine.steps = 0;
		machine.run(code);
		if (mode == "--stats") std::cout << machine.steps << " steps\n";
		return 0;
	} catch (const TarnError &e) {
		std::cout.flush();
		std::cerr << e.show(file) << "\n";
		for (const auto &l : machine.trace()) std::cerr << l << "\n";
		return 1;
	}
}

int main(int argc, char **argv) {
	std::ios::sync_with_stdio(false);
	std::vector<std::string> args(argv + 1, argv + argc);
	auto starts = [](const std::string &s) { return s.rfind("--", 0) == 0; };
	if (args.empty() || (starts(args[0]) && args.size() < 2)) {
		std::cerr << "usage: tarn [--code | --stats] FILE [SEED]\n";
		return 2;
	}
	std::string mode = starts(args[0]) ? args[0] : "";
	std::vector<std::string> rest(args.begin() + (mode.empty() ? 0 : 1), args.end());
	std::ifstream f(rest[0]);
	if (!f) {
		std::cerr << "tarn: Cannot find or open file: " << rest[0] << "\n";
		return 2;
	}
	std::stringstream ss;
	ss << f.rdbuf();
	int64_t seed = 1;
	if (rest.size() > 1) {
		const std::string &s = rest[1];
		size_t i = (!s.empty() && (s[0] == '+' || s[0] == '-')) ? 1 : 0;
		bool ok = i < s.size();
		for (size_t j = i; j < s.size(); j++) ok = ok && is_digit(s[j]);
		if (!ok) {
			std::cerr << "tarn: Invalid literal for int(): '" << s << "'\n";
			return 2;
		}
		seed = std::stoll(s);
	}
	int status = run(rest[0], ss.str(), seed, mode);
	std::cout.flush();
	return status;
}
