#include "ylang/lexer.hpp"
#include "ylang/std_ymm.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

// a fixed-width suffix right after a number: i8 i16 i32 i64 u8 u16 u32 u64 f32 f64 (`255u8`, `-3i16`, `1.5f32`); "" when there is none
static string takeFwSuffix(const string &code, size_t &i, int &col) {
	if (i >= code.size() || (code[i] != 'i' && code[i] != 'u' && code[i] != 'f'))
		return "";
	size_t j = i + 1;
	while (j < code.size() && isdigit((unsigned char)code[j]))
		j++;
	string bits = code.substr(i + 1, j - i - 1);
	bool ok = code[i] == 'f' ? (bits == "32" || bits == "64") : (bits == "8" || bits == "16" || bits == "32" || bits == "64");
	if (!ok || (j < code.size() && (isalnum((unsigned char)code[j]) || code[j] == '_')))
		return "";
	string s = code.substr(i, j - i);
	col += (int)(j - i);
	i = j;
	return s;
}

TokenType keywordType(const string &w) {
	if (w == "let")
		return TokenType::LET;
	if (w == "define")
		return TokenType::DEFINE;
	if (w == "function")
		return TokenType::FUNCTION;
	if (w == "return")
		return TokenType::RETURN;
	if (w == "if")
		return TokenType::IF;
	if (w == "elif")
		return TokenType::ELSE_IF;
	if (w == "else")
		return TokenType::ELSE;
	if (w == "for")
		return TokenType::FOR;
	if (w == "while")
		return TokenType::WHILE;
	if (w == "do")
		return TokenType::DO;
	if (w == "then")
		return TokenType::THEN;
	if (w == "break")
		return TokenType::BREAK;
	if (w == "continue")
		return TokenType::CONTINUE;
	if (w == "skip")
		return TokenType::SKIP;
	if (w == "delete")
		return TokenType::DELETE;
	if (w == "true")
		return TokenType::TRUE;
	if (w == "false")
		return TokenType::FALSE;
	if (w == "and")
		return TokenType::AND;
	if (w == "or")
		return TokenType::OR;
	if (w == "not")
		return TokenType::NOT;
	if (w == "xor")
		return TokenType::XOR;
	if (w == "nand")
		return TokenType::NAND;
	if (w == "nor")
		return TokenType::NOR;
	if (w == "nxor")
		return TokenType::NXOR;
	if (w == "cached")
		return TokenType::CACHED;
	if (w == "lambda")
		return TokenType::LAMBDA;
	if (w == "omit")
		return TokenType::OMIT;
	if (w == "is")
		return TokenType::IS;
	if (w == "in")
		return TokenType::IN;
	if (w == "const")
		return TokenType::CONST;
	if (w == "try")
		return TokenType::TRY;
	if (w == "catch")
		return TokenType::CATCH;
	if (w == "throw")
		return TokenType::THROW;
	if (w == "finally")
		return TokenType::FINALLY;
	if (w == "assert")
		return TokenType::ASSERT;
	if (w == "switch")
		return TokenType::SWITCH;
	if (w == "case")
		return TokenType::CASE;
	if (w == "default")
		return TokenType::DEFAULT;
	if (w == "import")
		return TokenType::IMPORT;
	if (w == "from")
		return TokenType::FROM;
	if (w == "class")
		return TokenType::CLASS;
	if (w == "inherits")
		return TokenType::INHERITS;
	if (w == "public")
		return TokenType::PUBLIC;
	if (w == "private")
		return TokenType::PRIVATE;
	if (w == "protected")
		return TokenType::PROTECTED;
	return TokenType::IDENTIFIER;
}

// decimal text of an arbitrarily long digit string in base 2, 8 or 16
static string digitsToDecimal(const string &digits, int base) {
	vector<unsigned> limbs{0}; // little endian, base 1e9
	for (char ch : digits) {
		unsigned d = isdigit((unsigned char)ch) ? ch - '0' : (tolower(ch) - 'a' + 10);
		unsigned long long carry = d;
		for (auto &l : limbs) {
			unsigned long long cur = (unsigned long long)l * base + carry;
			l = (unsigned)(cur % 1000000000ULL);
			carry = cur / 1000000000ULL;
		}
		if (carry)
			limbs.push_back((unsigned)carry);
	}
	string out = std::to_string(limbs.back());
	for (int k = (int)limbs.size() - 2; k >= 0; k--) {
		string part = std::to_string(limbs[k]);
		out += string(9 - part.size(), '0') + part;
	}
	return out;
}


// ---- <<if>> condition evaluation: literals, macro values and -D values only ----
namespace {
struct CV {
	enum K { I, F, B, S } k = I;
	long long i = 0;
	double f = 0;
	bool b = false;
	string s;
};
struct CondError {
	string msg;
	int col;
};
struct CondEval {
	const vector<Token> &t;
	size_t p = 0;
	int baseCol;
	explicit CondEval(const vector<Token> &toks, int bc) : t(toks), baseCol(bc) {}
	[[noreturn]] void fail(const string &m) const { throw CondError{m, baseCol + (p < t.size() ? t[p].col - 1 : 0)}; }
	bool is(TokenType ty, const char *val = nullptr) const { return p < t.size() && t[p].type == ty && (!val || t[p].value == val); }
	static bool truthy(const CV &v) { return v.k == CV::I ? v.i != 0 : v.k == CV::F ? v.f != 0 : v.k == CV::B ? v.b : !v.s.empty(); }
	static CV mkB(bool b) { CV v; v.k = CV::B; v.b = b; return v; }
	static double num(const CV &v) { return v.k == CV::I ? (double)v.i : v.f; }
	static bool isNum(const CV &v) { return v.k == CV::I || v.k == CV::F; }
	CV orE() {
		CV l = andE();
		while (is(TokenType::OR, "or")) { p++; CV r = andE(); l = mkB(truthy(l) || truthy(r)); }
		return l;
	}
	CV andE() {
		CV l = notE();
		while (is(TokenType::AND, "and")) { p++; CV r = notE(); l = mkB(truthy(l) && truthy(r)); }
		return l;
	}
	CV notE() {
		if (is(TokenType::NOT, "not")) { p++; return mkB(!truthy(notE())); }
		return cmpE();
	}
	CV cmpE() {
		CV l = addE();
		for (;;) {
			TokenType ty = p < t.size() ? t[p].type : TokenType::END;
			if (ty != TokenType::STRICT_EQ && ty != TokenType::STRICT_NEQ && ty != TokenType::LT && ty != TokenType::LTE && ty != TokenType::GT && ty != TokenType::GTE)
				return l;
			p++;
			CV r = addE();
			int c = 0; // -1, 0, 1
			bool comparable = true;
			if (l.k == CV::I && r.k == CV::I) c = l.i < r.i ? -1 : l.i > r.i;
			else if (isNum(l) && isNum(r)) c = num(l) < num(r) ? -1 : num(l) > num(r);
			else if (l.k == CV::S && r.k == CV::S) c = l.s < r.s ? -1 : l.s > r.s;
			else if (l.k == CV::B && r.k == CV::B) c = (int)l.b - (int)r.b;
			else comparable = false;
			if (ty == TokenType::STRICT_EQ) l = mkB(comparable && c == 0);
			else if (ty == TokenType::STRICT_NEQ) l = mkB(!comparable || c != 0);
			else {
				if (!comparable) { p--; fail("cannot order values of different types in a <<if>> condition"); }
				l = mkB(ty == TokenType::LT ? c < 0 : ty == TokenType::LTE ? c <= 0 : ty == TokenType::GT ? c > 0 : c >= 0);
			}
		}
	}
	CV arith(const CV &l, const CV &r, TokenType op) {
		if (op == TokenType::PLUS && l.k == CV::S && r.k == CV::S) { CV v = l; v.s += r.s; return v; }
		if (!isNum(l) || !isNum(r)) { p--; fail("arithmetic in a <<if>> condition needs numbers"); }
		CV v;
		if (l.k == CV::I && r.k == CV::I && op != TokenType::SLASH) {
			v.k = CV::I;
			long long a = l.i, b = r.i;
			if ((op == TokenType::FLOOR_DIV || op == TokenType::MOD) && b == 0) { p--; fail("division by zero in a <<if>> condition"); }
			switch (op) {
			case TokenType::PLUS: v.i = (long long)((unsigned long long)a + (unsigned long long)b); break;
			case TokenType::MINUS: v.i = (long long)((unsigned long long)a - (unsigned long long)b); break;
			case TokenType::STAR: v.i = (long long)((unsigned long long)a * (unsigned long long)b); break;
			case TokenType::FLOOR_DIV: v.i = b == -1 ? (long long)(0ULL - (unsigned long long)a) : a / b - ((a % b != 0) && ((a < 0) != (b < 0))); break;
			default: v.i = b == -1 ? 0 : ((a % b) + b) % b; break;
			}
			return v;
		}
		double a = num(l), b = num(r);
		v.k = CV::F;
		if (b == 0 && (op == TokenType::SLASH || op == TokenType::FLOOR_DIV || op == TokenType::MOD)) { p--; fail("division by zero in a <<if>> condition"); }
		switch (op) {
		case TokenType::PLUS: v.f = a + b; break;
		case TokenType::MINUS: v.f = a - b; break;
		case TokenType::STAR: v.f = a * b; break;
		case TokenType::SLASH: v.f = a / b; break;
		case TokenType::FLOOR_DIV: v.f = std::floor(a / b); break;
		default: v.f = a - std::floor(a / b) * b; break;
		}
		return v;
	}
	CV addE() {
		CV l = mulE();
		while (is(TokenType::PLUS) || is(TokenType::MINUS)) {
			TokenType op = t[p++].type;
			CV r = mulE();
			l = arith(l, r, op);
		}
		return l;
	}
	CV mulE() {
		CV l = unE();
		while (is(TokenType::STAR) || is(TokenType::SLASH) || is(TokenType::FLOOR_DIV) || is(TokenType::MOD)) {
			TokenType op = t[p++].type;
			CV r = unE();
			l = arith(l, r, op);
		}
		return l;
	}
	CV unE() {
		if (is(TokenType::MINUS) || is(TokenType::PLUS)) {
			bool neg = t[p++].type == TokenType::MINUS;
			CV v = unE();
			if (!isNum(v)) { p--; fail("unary sign needs a number in a <<if>> condition"); }
			if (neg) { if (v.k == CV::I) v.i = (long long)(0ULL - (unsigned long long)v.i); else v.f = -v.f; }
			return v;
		}
		return prim();
	}
	CV prim() {
		if (p >= t.size() || t[p].type == TokenType::END) fail("the <<if>> condition ends too soon");
		const Token &tk = t[p];
		CV v;
		switch (tk.type) {
		case TokenType::NUMBER: {
			const string &s = tk.value;
			bool isF = s.find_first_of(".eE") != string::npos;
			if (s.find_first_not_of("0123456789.eE+-") != string::npos) fail("only plain int and float numbers are allowed in a <<if>> condition");
			try {
				if (isF) { v.k = CV::F; v.f = std::stod(s); }
				else { v.k = CV::I; v.i = std::stoll(s); }
			} catch (...) { fail("number out of range in a <<if>> condition"); }
			p++;
			return v;
		}
		case TokenType::STRING: v.k = CV::S; v.s = tk.value; p++; return v;
		case TokenType::TRUE: p++; return mkB(true);
		case TokenType::FALSE: p++; return mkB(false);
		case TokenType::LPAREN: {
			p++;
			v = orE();
			if (!is(TokenType::RPAREN)) fail("missing ')' in the <<if>> condition");
			p++;
			return v;
		}
		case TokenType::IDENTIFIER: fail("'" + tk.value + "' is not a <<replace>> macro or -D name (a <<if>> condition has only literals, macro names and -D values)");
		case TokenType::EQ: case TokenType::NEQ: fail("use === and !== in a <<if>> condition");
		default: fail("'" + tk.value + "' is not allowed in a <<if>> condition");
		}
	}
	bool run() {
		CV v = orE();
		if (p < t.size() && t[p].type != TokenType::END) fail("unexpected '" + t[p].value + "' in the <<if>> condition");
		return truthy(v);
	}
};
// the text a -D value becomes as a macro: numbers and true/false stay, anything else is a string
string defineText(const string &v) {
	if (v.empty()) return "1";
	char *e = nullptr;
	std::strtod(v.c_str(), &e);
	if ((e && *e == 0) || v == "true" || v == "false") return v;
	string q = "\"";
	for (char ch : v) { if (ch == '"' || ch == '\\') q += '\\'; q += ch; }
	return q + "\"";
}
bool isDirective(const string &n) {
	return n == "if" || n == "elif" || n == "else" || n == "endif" || n == "ifdef" || n == "ifndef" || n == "endifdef" || n == "import" || n == "engrave";
}
} // namespace

static thread_local std::set<string> importedFiles; // files pasted by <<import>> in this program

// macros currently being expanded (guards against macros that reference each other)
static thread_local vector<string> expandingMacros;

vector<Token> tokenize(const string &code, std::unordered_map<std::string, std::string>& macros) {
	vector<Token> tokens;
	size_t i = 0;
	int line = 1;
	int col = 1;
	int tokCol = 1; // 1-based column where the current token starts
	struct CondFrame { char kind; int line, col; string name; };
	vector<CondFrame> condStack; // <<if>> branches taken and not yet closed
	int multiLineString = 0; // line of the first string that ran over several lines (a missing quote's usual culprit)
	auto pushToken = [&](TokenType t, string v) {
		tokens.push_back({t, v, line, tokCol});
	};
	if (code.compare(0, 3, "\xEF\xBB\xBF") == 0) i = 3; // the byte order mark that some Windows editors write takes no column
	if (expandingMacros.empty() && code.compare(i, 2, "#!") == 0) { // shebang line
		while (i < code.size() && code[i] != '\n')
			i++;
	}
	// Scans a quoted string; code[i] is the opening quote. In an f-string the text between braces is kept
	// raw (nested strings there may reuse the quote) and `map` records the source position of every char.
	auto scanString = [&](bool isF, string &str, vector<std::pair<int, int>> &map, int startLine, int startCol) -> bool {
		char quote = code[i];
		size_t startI = i + 1;
		i++;
		col++;
		int depth = 0;
		auto fail = [&](const string &msg, const string &helpText) {
			lexErrors.push_back(SyntaxError(msg, line, col).help(helpText));
		};
		auto put = [&](char ch) {
			str += ch;
			if (isF)
				map.push_back({line, col});
		};
		auto putText = [&](char ch) { // a character written as an escape is text: `\x7b` in an f-string is a literal brace, not a field
			if (isF && depth == 0 && (ch == '{' || ch == '}'))
				put(ch);
			put(ch);
		};
		auto unterminated = [&]() {
			lexErrors.push_back(UnterminatedLiteralError(string(isF ? "f-string" : "string") + " is never closed", startLine, startCol)
										  .help(string("add the closing ") + quote + " at the end of the text"));
			if (multiLineString)
				lexErrors.back().note("the string that starts on line " + std::to_string(multiLineString) +
											 " runs over several lines; if it should end on that line, the missing quote is there");
			size_t eol = code.find('\n', startI); // the string ends with its line; lexing goes on after it
			eol = eol == string::npos ? code.size() : eol;
			str = isF ? string() : code.substr(startI, eol - startI);
			map.clear();
			i = eol;
			line = startLine;
			col = startCol + (isF ? 2 : 1) + (int)(eol - startI);
			return true;
		};
		while (true) {
			if (i >= code.size())
				return unterminated();
			char ch = code[i];
			if (ch == quote && depth == 0) {
				i++;
				col++;
				if (line != startLine && !multiLineString)
					multiLineString = startLine;
				return true;
			}
			if (ch == '\n') {
				put('\n');
				line++;
				col = 1;
				i++;
				continue;
			}
			if (isF && depth > 0 && (ch == '"' || ch == '\'')) { // a string literal inside {...}
				put(ch);
				i++;
				col++;
				while (i < code.size() && code[i] != ch) {
					if (code[i] == '\\' && i + 1 < code.size()) {
						put(code[i]);
						i++;
						col++;
					}
					if (code[i] == '\n') {
						put('\n');
						line++;
						col = 1;
					} else {
						put(code[i]);
						col++;
					}
					i++;
				}
				if (i >= code.size())
					return unterminated();
				put(ch);
				i++;
				col++;
				continue;
			}
			if (ch == '\\' && i + 1 < code.size()) {
				char nx = code[i + 1];
				if (isF && depth > 0 && (nx == '"' || nx == '\'')) {
					put(nx);
					i += 2;
					col += 2;
					continue;
				}
				if (nx == '\n') { // backslash before a newline is kept as written
					put('\\');
					put('\n');
					line++;
					col = 1;
					i += 2;
					continue;
				}
				if (nx >= '0' && nx <= '7') { // octal escape: \0, \033
					size_t j = i + 1;
					int v = 0, cnt = 0;
					while (cnt < 3 && j < code.size() && code[j] >= '0' && code[j] <= '7') {
						v = v * 8 + (code[j] - '0');
						j++;
						cnt++;
					}
					if (v > 255) {
						fail("octal escape \\" + code.substr(i + 1, cnt) + " is larger than \\377", "octal escapes go from \\0 to \\377");
						v = 0;
					}
					putText((char)v);
					col += (int)(j - i);
					i = j;
					continue;
				}
				if (nx == 'x') {
					if (i + 3 < code.size() && isxdigit((unsigned char)code[i + 2]) && isxdigit((unsigned char)code[i + 3])) {
						putText((char)std::stoi(code.substr(i + 2, 2), nullptr, 16));
						i += 4;
						col += 4;
						continue;
					}
					fail("invalid escape \\x: it needs exactly two hex digits", "write it like \\x41");
					i += 2;
					col += 2;
					continue;
				}
				switch (nx) {
				case 'n': put('\n'); break;
				case 't': put('\t'); break;
				case 'r': put('\r'); break;
				case 'a': put('\a'); break;
				case 'b': put('\b'); break;
				case 'f': put('\f'); break;
				case 'v': put('\v'); break;
				case '\\': put('\\'); break;
				case '"': put('"'); break;
				case '\'': put('\''); break;
				default: // unknown escape: keep it exactly as written, backslash included
					put('\\');
					put(nx);
					break;
				}
				i += 2;
				col += 2;
				continue;
			}
			if (isF) {
				if (ch == '{') {
					if (depth == 0 && i + 1 < code.size() && code[i + 1] == '{') { // {{ is a literal brace
						put('{');
						put('{');
						i += 2;
						col += 2;
						continue;
					}
					depth++;
				} else if (ch == '}') {
					if (depth > 0)
						depth--;
					else if (i + 1 < code.size() && code[i + 1] == '}') {
						put('}');
						put('}');
						i += 2;
						col += 2;
						continue;
					}
				}
			}
			put(ch);
			i++;
			col++;
		}
	};
	while (i < code.size()) {
		char c = code[i];
		tokCol = col;
		if (c == '\n') {
			line++;
			col = 1;
			i++;
			continue;
		}
		if (c == '~') {
			while (i < code.size() && code[i] != '\n')
				i++;
			continue;
		}
		if (c == '`') {
			int startLine = line, startCol = col;
			// D172: a fence of three or more backticks ends at the next run of at least as many, so a comment can hold single backticks; one or two stay as before
			size_t fence = 1;
			while (i + fence < code.size() && code[i + fence] == '`')
				fence++;
			if (fence > 3 || fence == 3) {
				i += fence;
				col += (int)fence;
			} else {
				fence = 1;
				i++;
				col++;
			}
			bool closed = false;
			while (i < code.size()) {
				if (code[i] == '`') {
					size_t run = 0;
					while (i + run < code.size() && code[i + run] == '`')
						run++;
					if (fence == 1 || run >= fence) {
						i += fence == 1 ? 1 : run;
						col += fence == 1 ? 1 : (int)run;
						closed = true;
						break;
					}
					i += run;
					col += (int)run;
					continue;
				}
				if (code[i] == '\n') {
					line++;
					col = 1;
				} else {
					col++;
				}
				i++;
			}
			if (closed) {
			} else
				lexErrors.push_back(UnterminatedLiteralError("block comment is never closed", startLine, startCol)
											  .help(fence >= 3 ? "add a closing fence of " + std::to_string(fence) + " backticks where the comment should end" : "add a closing ` where the comment should end"));
			continue;
		}
		if (c == '<' && i + 3 < code.size() && code[i + 1] == '<' && islower((unsigned char)code[i + 2])) {
			size_t e = code.find(">>", i + 2);
			string dname = e != string::npos && e - i - 2 <= 8 ? code.substr(i + 2, e - i - 2) : string();
			if (isDirective(dname)) {
				int dLine = line, dCol = col;
				auto adv = [&](size_t j) {
					for (; i < j && i < code.size(); i++) {
						if (code[i] == '\n') {
							line++;
							col = 1;
						} else
							col++;
					}
				};
				auto err = [&](const string &m, const string &h, int l, int cc) { lexErrors.push_back(SyntaxError(m, l, cc).help(h)); };
				auto lineEnd = [&](size_t from) { size_t x = code.find('\n', from); return x == string::npos ? code.size() : x; };
				// "text" after the directive; false (error pushed) when missing
				auto quoted = [&](string &out) -> bool {
					while (i < code.size() && (code[i] == ' ' || code[i] == '\t'))
						adv(i + 1);
					if (i >= code.size() || code[i] != '"') {
						err("<<" + dname + ">> needs a \"quoted\" text after it", "write it like <<" + dname + ">> \"name\"", dLine, dCol);
						return false;
					}
					size_t q = code.find('"', i + 1);
					size_t nl = code.find('\n', i);
					if (q == string::npos || (nl != string::npos && nl < q)) {
						err("<<" + dname + ">> text is never closed", "add the closing \"", dLine, dCol);
						return false;
					}
					out = code.substr(i + 1, q - i - 1);
					adv(q + 1);
					return true;
				};
				auto resolve = [&](const string &rel) {
					std::filesystem::path pp(rel);
					if (pp.is_relative() && !lexSourcePath.empty())
						pp = std::filesystem::path(lexSourcePath).parent_path() / pp;
					return pp;
				};
				auto readAll = [&](const std::filesystem::path &pp, string &out) {
					std::ifstream in(pp, std::ios::binary);
					std::error_code ec;
					if (!in || std::filesystem::is_directory(pp, ec))
						return false;
					std::stringstream ss;
					ss << in.rdbuf();
					out = ss.str();
					return true;
				};
				adv(e + 2);
				if (dname == "import") {
					string rel;
					if (!quoted(rel))
						continue;
					std::filesystem::path pp = resolve(rel);
					string text;
					if (!readAll(pp, text)) {
						err("<<import>>: cannot read the file '" + rel + "'", "the path is relative to the file that has the <<import>>", dLine, dCol);
						continue;
					}
					std::error_code ec;
					string key = std::filesystem::weakly_canonical(pp, ec).string();
					if (!importedFiles.insert(key).second)
						continue; // already pasted once
					string savedPath = lexSourcePath;
					lexSourcePath = pp.string();
					size_t errBefore = lexErrors.size();
					vector<Token> sub;
					try {
						sub = tokenize(scanPragma(text).cleaned, macros);
					} catch (...) {
						lexSourcePath = savedPath;
						throw;
					}
					lexSourcePath = savedPath;
					for (size_t k = errBefore; k < lexErrors.size(); k++)
						lexErrors[k].note("this is line " + std::to_string(lexErrors[k].line) + " of the imported file '" + rel + "'");
					if (!sub.empty() && sub.back().type == TokenType::END)
						sub.pop_back();
					tokens.insert(tokens.end(), sub.begin(), sub.end());
					continue;
				}
				if (dname == "engrave") {
					string rel, name;
					if (!quoted(rel))
						continue;
					while (i < code.size() && (code[i] == ' ' || code[i] == '\t'))
						adv(i + 1);
					if (code.compare(i, 2, "as") != 0 || i + 2 >= code.size() || !isspace((unsigned char)code[i + 2])) {
						err("<<engrave>> needs 'as \"name\"' after the file", "write it like <<engrave>> \"data.bin\" as \"data\"", dLine, dCol);
						continue;
					}
					adv(i + 2);
					if (!quoted(name))
						continue;
					bool okName = !name.empty() && (isalpha((unsigned char)name[0]) || name[0] == '_');
					for (char ch : name)
						okName = okName && (isalnum((unsigned char)ch) || ch == '_');
					if (!okName || keywordType(name) != TokenType::IDENTIFIER) {
						err("<<engrave>>: '" + name + "' is not a usable variable name", "use letters, digits and '_', not starting with a digit, and not a keyword", dLine, dCol);
						continue;
					}
					string data;
					if (!readAll(resolve(rel), data)) {
						err("<<engrave>>: cannot read the file '" + rel + "'", "the path is relative to the file that has the <<engrave>>", dLine, dCol);
						continue;
					}
					// let const NAME: bytes = b"<raw bytes>" (a bytes constant of the compiled file)
					auto tk = [&](TokenType ty, const string &v) { tokens.push_back({ty, v, dLine, dCol}); };
					tk(TokenType::LET, "let");
					tk(TokenType::CONST, "const");
					tk(TokenType::IDENTIFIER, name);
					tk(TokenType::COLON, ":");
					tk(TokenType::IDENTIFIER, "bytes");
					tk(TokenType::ASSIGN, "=");
					tk(TokenType::BYTES, data);
					continue;
				}
				// ---- conditionals ----
				// the directive that ends a branch at depth 0 ("elif" / "else" / "endif" / "endifdef"), or npos
				auto branchEnd = [&](size_t from, string &which) -> size_t {
					int depth = 0;
					for (size_t k = code.find("<<", from); k != string::npos; k = code.find("<<", k + 2)) {
						size_t e2 = code.find(">>", k + 2);
						if (e2 == string::npos)
							break;
						string nm = e2 - k - 2 <= 8 ? code.substr(k + 2, e2 - k - 2) : string();
						if (nm == "if" || nm == "ifdef" || nm == "ifndef")
							depth++;
						else if (nm == "endif" || nm == "endifdef") {
							if (depth == 0) {
								which = nm;
								return k;
							}
							depth--;
						} else if (depth == 0 && (nm == "elif" || nm == "else")) {
							which = nm;
							return k;
						}
					}
					return string::npos;
				};
				// evaluates the rest of the line (just after `<<if>>` / `<<elif>>`); i moves to the line end
				auto cond = [&](const string &dn, int cLine, int cCol) -> bool {
					size_t le = lineEnd(i);
					string text = code.substr(i, le - i);
					int baseCol = col;
					size_t errBefore = lexErrors.size();
					vector<Token> ct = tokenize(text, macros);
					bool lexBad = lexErrors.size() > errBefore;
					for (size_t k = errBefore; k < lexErrors.size(); k++) {
						lexErrors[k].line = cLine;
						lexErrors[k].col = baseCol + lexErrors[k].col - 1;
					}
					adv(le);
					if (lexBad)
						return false;
					if (!ct.empty() && ct.back().type == TokenType::END)
						ct.pop_back();
					if (ct.empty()) {
						err("<<" + dn + ">> needs a condition", "write it like <<if>> LEVEL >= 2", cLine, cCol);
						return false;
					}
					try {
						return CondEval(ct, baseCol).run();
					} catch (CondError &ce) {
						err(ce.msg, "a condition has literals, <<replace>> names, -D names, comparisons, and/or/not, arithmetic and parentheses", cLine, ce.col);
						return false;
					}
				};
				auto closeName = [&](char kind) { return kind == 'i' ? "<<endif>>" : "<<endifdef>>"; };
				if (dname == "if" || dname == "ifdef" || dname == "ifndef") {
					char kind = dname == "if" ? 'i' : 'd';
					auto test = [&]() -> bool {
						if (kind == 'i')
							return cond(dname, dLine, dCol);
						while (i < code.size() && (code[i] == ' ' || code[i] == '\t'))
							adv(i + 1);
						size_t j = i;
						while (j < code.size() && (isalnum((unsigned char)code[j]) || code[j] == '_'))
							j++;
						if (j == i) {
							err("<<" + dname + ">> needs a name", "write it like <<" + dname + ">> NAME", dLine, dCol);
							return false;
						}
						bool def = macros.count(code.substr(i, j - i)) > 0;
						adv(lineEnd(i));
						return dname == "ifndef" ? !def : def;
					};
					bool take = test();
					while (!take) {
						string which;
						size_t pos = branchEnd(i, which);
						if (pos == string::npos) {
							err("<<" + dname + ">> is never closed", string("add ") + closeName(kind) + " after the last branch", dLine, dCol);
							adv(code.size());
							break;
						}
						adv(pos);
						int curLine = line, curCol = col;
						adv(code.find(">>", pos) + 2);
						if (which == "endif" || which == "endifdef") {
							if ((which == "endif") != (kind == 'i'))
								err("<<" + which + ">> does not close <<" + dname + ">>", string("use ") + closeName(kind), curLine, curCol);
							break;
						}
						if (which == "else") {
							take = true;
						} else if (kind == 'd') {
							err("<<elif>> cannot follow <<" + dname + ">>", "use <<else>>, or write the test with <<if>>", curLine, curCol);
							break;
						} else
							take = cond("elif", curLine, curCol);
					}
					if (take)
						condStack.push_back({kind, dLine, dCol, dname});
					continue;
				}
				if (dname == "elif" || dname == "else") {
					if (condStack.empty()) {
						err("<<" + dname + ">> without a matching <<if>>", "remove it, or add the <<if>> before it", dLine, dCol);
						continue;
					}
					// a branch was taken: drop everything up to the matching end
					for (;;) {
						string which;
						size_t pos = branchEnd(i, which);
						if (pos == string::npos) {
							err("<<" + condStack.back().name + ">> is never closed", string("add ") + closeName(condStack.back().kind) + " after the last branch", condStack.back().line, condStack.back().col);
							adv(code.size());
							condStack.pop_back();
							break;
						}
						adv(code.find(">>", pos) + 2);
						if (which == "endif" || which == "endifdef") {
							condStack.pop_back();
							break;
						}
					}
					continue;
				}
				// endif / endifdef in a taken branch
				if (condStack.empty()) {
					err("<<" + dname + ">> without a matching <<if>>", "remove it", dLine, dCol);
					continue;
				}
				if ((dname == "endif") != (condStack.back().kind == 'i'))
					err("<<" + dname + ">> does not close <<" + condStack.back().name + ">>", string("use ") + closeName(condStack.back().kind), dLine, dCol);
				condStack.pop_back();
				continue;
			}
		}
		if (c == '<' && i + 11 <= code.size() && code.compare(i, 11, "<<replace>>") == 0) {
			i += 11;
			col += 11;
			auto skipSpace = [&]() {
				while (i < code.size() && isspace(code[i])) {
					if (code[i] == '\n') {
						line++;
						col = 1;
					} else {
						col++;
					}
					i++;
				}
			};
			skipSpace();
			if (i < code.size() && code[i] == '"') {
				i++;
				col++;
				string target;
				while (i < code.size() && code[i] != '"') {
					target += code[i++];
					col++;
				}
				i++;
				col++;
				skipSpace();
				if (i + 4 < code.size() && code.compare(i, 4, "with") == 0) {
					i += 4;
					col += 4;
					skipSpace();
					if (i < code.size() && code[i] == '"') {
						i++;
						col++;
						string replacement;
						while (i < code.size() && code[i] != '"') {
							replacement += code[i++];
							col++;
						}
						i++;
						col++;
						macros[target] = replacement;
						continue;
					}
				}
			}
		}
		if (isspace(c)) {
			i++;
			col++;
			continue;
		}
		if ((c == 'f' || c == 'F') && i + 1 < code.size() && (code[i + 1] == '"' || code[i + 1] == '\'')) {
			int startCol = col, startLine = line;
			i++;
			col++;
			string str;
			vector<std::pair<int, int>> map;
			scanString(true, str, map, startLine, startCol);
			tokens.push_back({TokenType::FSTRING, str, startLine, startCol, map});
			continue;
		}
		if (c == 'b' && i + 1 < code.size() && (code[i + 1] == '"' || code[i + 1] == '\'')) {
			// b"..." : a bytes literal. Escapes: \xNN, \n \t \r \a \b \f \v \0 \\ \" \'; any other byte must be plain ASCII (write the rest as \xNN)
			int startCol = col, startLine = line;
			char quote = code[i + 1];
			i += 2;
			col += 2;
			string data;
			bool closed = false;
			auto bad = [&](const string &m, const string &h) { lexErrors.push_back(SyntaxError(m, line, col).help(h)); };
			while (i < code.size()) {
				unsigned char ch = (unsigned char)code[i];
				if (ch == (unsigned char)quote) {
					closed = true;
					i++;
					col++;
					break;
				}
				if (ch == '\n')
					break;
				if (ch == '\\') {
					char nx = i + 1 < code.size() ? code[i + 1] : '\n';
					if (nx == 'x') {
						if (i + 3 < code.size() && isxdigit((unsigned char)code[i + 2]) && isxdigit((unsigned char)code[i + 3])) {
							data += (char)std::stoi(code.substr(i + 2, 2), nullptr, 16);
							i += 4;
							col += 4;
							continue;
						}
						bad("invalid escape \\x in a bytes literal: it needs exactly two hex digits", "write it like \\x41");
						i += 2;
						col += 2;
						continue;
					}
					int v = -1;
					switch (nx) {
					case 'n': v = '\n'; break;
					case 't': v = '\t'; break;
					case 'r': v = '\r'; break;
					case 'a': v = '\a'; break;
					case 'b': v = '\b'; break;
					case 'f': v = '\f'; break;
					case 'v': v = '\v'; break;
					case '0': v = 0; break;
					case '\\': v = '\\'; break;
					case '"': v = '"'; break;
					case '\'': v = '\''; break;
					default: break;
					}
					if (v < 0) {
						bad(string("unknown escape \\") + (nx == '\n' ? string("<newline>") : string(1, nx)) + " in a bytes literal", "the escapes are \\xNN, \\n, \\t, \\r, \\a, \\b, \\f, \\v, \\0, \\\\, \\\" and \\'");
						i += nx == '\n' ? 1 : 2;
						col += 2;
						continue;
					}
					data += (char)v;
					i += 2;
					col += 2;
					continue;
				}
				if (ch >= 0x80) {
					bad("a bytes literal holds ASCII text; write the byte " + std::to_string((int)ch) + " as \\x" + string(1, "0123456789abcdef"[ch >> 4]) + string(1, "0123456789abcdef"[ch & 15]), "use \\xNN for any byte above 127");
					i++;
					col++;
					continue;
				}
				data += (char)ch;
				i++;
				col++;
			}
			if (!closed) {
				lexErrors.push_back(UnterminatedLiteralError("bytes literal is never closed", startLine, startCol).help(string("add the closing ") + quote + " at the end of the text"));
			}
			tokens.push_back({TokenType::BYTES, data, startLine, startCol});
			continue;
		}
		if (isalpha((unsigned char)c) || c == '_') {
			string word;
			int startCol = col;
			while (i < code.size() && (isalnum((unsigned char)code[i]) || code[i] == '_')) {
				word += code[i++];
				col++;
			}
			if (auto it = macros.find(word); it != macros.end()) {
				if (std::find(expandingMacros.begin(), expandingMacros.end(), word) != expandingMacros.end()) {
					string chain;
					for (auto &m : expandingMacros)
						chain += m + " -> ";
					lexErrors.push_back(SyntaxError("recursive <<replace>> macro: " + chain + word, line, startCol)
												  .help("a macro cannot expand to itself, directly or through other macros"));
					tokens.push_back({TokenType::NUMBER, "0", line, startCol}); // placeholder: no cascade of parse errors
					continue;
				}
				expandingMacros.push_back(word);
				vector<Token> expandedTokens;
				size_t lexBefore = lexErrors.size();
				try {
					expandedTokens = tokenize(it->second, macros);
				} catch (...) {
					expandingMacros.pop_back();
					throw;
				}
				expandingMacros.pop_back();
				for (size_t k = lexBefore; k < lexErrors.size(); k++) { // errors inside a macro point at its use
					lexErrors[k].line = line;
					lexErrors[k].col = startCol;
				}
				if (!expandedTokens.empty() && expandedTokens.back().type == TokenType::END) {
					expandedTokens.pop_back();
				}
				for (auto &t : expandedTokens) {
					t.line = line;
					t.col = startCol;
				}
				tokens.insert(tokens.end(), expandedTokens.begin(), expandedTokens.end());
			}
			else {
				tokens.push_back({keywordType(word), word, line, startCol});
			}
			continue;
		}
		if (isdigit((unsigned char)c) || (c == '.' && i + 1 < code.size() && isdigit((unsigned char)code[i + 1]) &&
														 (tokens.empty() ||
															 (tokens.back().type != TokenType::IDENTIFIER && tokens.back().type != TokenType::RPAREN &&
																 tokens.back().type != TokenType::RBRACKET && tokens.back().type != TokenType::NUMBER &&
																 tokens.back().type != TokenType::STRING && tokens.back().type != TokenType::FSTRING)))) {
			string num;
			int startCol = col;
			bool isFloat = false;
			if (c == '0' && i + 1 < code.size() &&
				 (code[i + 1] == 'x' || code[i + 1] == 'X' || code[i + 1] == 'b' || code[i + 1] == 'B' ||
					code[i + 1] == 'o' || code[i + 1] == 'O')) {
				char kind = (char)tolower(code[i + 1]);
				int base = kind == 'x' ? 16 : (kind == 'b' ? 2 : 8);
				i += 2;
				col += 2;
				while (i < code.size() && (base == 16 ? isxdigit((unsigned char)code[i]) : (code[i] >= '0' && code[i] < '0' + base))) {
					num += code[i++];
					col++;
				}
				string hexSuffix = (i < code.size() && (code[i] == 'u' || code[i] == 'i')) ? takeFwSuffix(code, i, col) : ""; // `0xFFu8`
				if (i < code.size() && isalnum((unsigned char)code[i])) { // `0b102`, `0o8`: one error naming the bad digit, not a cascade
					lexErrors.push_back(SyntaxError(string("invalid digit '") + code[i] + "' in number literal '0" + kind + "'", line, col)
												  .help(base == 2 ? "a binary literal uses only 0 and 1" : base == 8 ? "an octal literal uses only 0 to 7" : "a hex literal uses 0-9 and a-f"));
					while (i < code.size() && isalnum((unsigned char)code[i])) {
						i++;
						col++;
					}
					tokens.push_back({TokenType::NUMBER, "0", line, startCol});
					continue;
				}
				if (num.empty()) {
					lexErrors.push_back(SyntaxError(string("number literal '0") + kind + "' has no digits", line, startCol)
												  .help(string("write at least one digit after 0") + kind));
					tokens.push_back({TokenType::NUMBER, "0", line, startCol});
					continue;
				}
				size_t nz = num.find_first_not_of('0');
				num = nz == string::npos ? "0" : num.substr(nz);
				tokens.push_back({TokenType::NUMBER, digitsToDecimal(num, base) + hexSuffix, line, startCol});
				continue;
			}
			if (c == '.') {
				num = "0.";
				isFloat = true;
				i++;
				col++;
			}
			while (i < code.size()) {
				if (isdigit((unsigned char)code[i])) {
					num += code[i++];
					col++;
				} else if (code[i] == '.' && !isFloat) {
					if (i + 1 < code.size() && code[i + 1] == '.')
						break;
					if (i + 1 < code.size() && (isalpha((unsigned char)code[i + 1]) || code[i + 1] == '_')) { // `5.abs(`: a method call on the integer
						size_t j = i + 1;
						while (j < code.size() && (isalnum((unsigned char)code[j]) || code[j] == '_'))
							j++;
						if (j < code.size() && code[j] == '(')
							break;
					}
					isFloat = true;
					num += code[i++];
					col++;
				} else
					break;
			}
			if (i < code.size() && (code[i] == 'e' || code[i] == 'E')) { // exponent: 1e3, 2.5e-3
				size_t j = i + 1;
				if (j < code.size() && (code[j] == '+' || code[j] == '-'))
					j++;
				if (j < code.size() && isdigit((unsigned char)code[j])) {
					num += code.substr(i, j - i);
					while (j < code.size() && isdigit((unsigned char)code[j]))
						num += code[j++];
					col += (int)(j - i);
					i = j;
					isFloat = true;
				}
			}
			if (i < code.size() && (code[i] == 'e' || code[i] == 'E')) { // `1e`, `2e+`: an exponent with no digits
				size_t j = i + 1;
				if (j < code.size() && (code[j] == '+' || code[j] == '-'))
					j++;
				if (!(j < code.size() && (isalnum((unsigned char)code[j]) || code[j] == '_'))) {
					string bad = num + code.substr(i, j - i);
					lexErrors.push_back(SyntaxError("malformed number '" + bad + "'", line, startCol)
												  .help("an exponent needs digits, as in 1e3 or 2.5e-3"));
					col += (int)(j - i);
					i = j;
					tokens.push_back({TokenType::NUMBER, "0", line, startCol});
					continue;
				}
			}
			if (isFloat && std::isinf(std::strtod(num.c_str(), nullptr))) {
				lexErrors.push_back(SyntaxError("float literal out of range", line, startCol)
											  .help("the largest float is about 1.8e308"));
				tokens.push_back({TokenType::NUMBER, "0.0", line, startCol});
				continue;
			}
			if (string fws = takeFwSuffix(code, i, col); !fws.empty()) {
				if (isFloat && fws[0] != 'f') {
					lexErrors.push_back(SyntaxError("integer suffix '" + fws + "' on the float literal '" + num + "'", line, startCol).help("an integer suffix goes on a whole number; use f32 or f64 for a float"));
					tokens.push_back({TokenType::NUMBER, "0.0", line, startCol});
					continue;
				}
				tokens.push_back({TokenType::NUMBER, num + fws, line, startCol});
				continue;
			}
			if (i < code.size() && (code[i] == 'f' || code[i] == 'F') &&
				 !(i + 1 < code.size() && (isalnum((unsigned char)code[i + 1]) || code[i + 1] == '_'))) {
				i++;
				col++;
				if (num.find_first_of(".eE") == string::npos) {
					num += ".0";
				}
			}
			tokens.push_back({TokenType::NUMBER, num, line, startCol});
			continue;
		}
		if (c == '"' || c == '\'') {
			int startCol = col, startLine = line;
			string str;
			vector<std::pair<int, int>> map;
			scanString(false, str, map, startLine, startCol);
			tokens.push_back({TokenType::STRING, str, startLine, startCol});
			continue;
		}
#define CHECK_OP(str, typeEnum)                       \
	if (code.substr(i, string(str).length()) == str) { \
		pushToken(typeEnum, str);                       \
		i += string(str).length();                      \
		col += (int)string(str).length();               \
		continue;                                       \
	}
		CHECK_OP("...", TokenType::DOT_DOT_DOT);
		CHECK_OP("&&=", TokenType::BITWISE_AND_EQ);
		CHECK_OP("||=", TokenType::BITWISE_OR_EQ);
		CHECK_OP("^^=", TokenType::BITWISE_XOR_EQ);
		CHECK_OP("!!=", TokenType::BITWISE_NOT_EQ);
		CHECK_OP("<<=", TokenType::BITWISE_SHL_EQ);
		CHECK_OP(">>=", TokenType::BITWISE_SHR_EQ);
		CHECK_OP("&&", TokenType::BITWISE_AND);
		CHECK_OP("||", TokenType::BITWISE_OR);
		CHECK_OP("^^", TokenType::BITWISE_XOR);
		CHECK_OP("!!", TokenType::BITWISE_NOT);
		CHECK_OP("<<", TokenType::BITWISE_SHL);
		CHECK_OP(">>", TokenType::BITWISE_SHR);
		CHECK_OP("++", TokenType::PLUS_PLUS);
		CHECK_OP("--", TokenType::MINUS_MINUS);
		CHECK_OP("===", TokenType::STRICT_EQ);
		CHECK_OP("!==", TokenType::STRICT_NEQ);
		CHECK_OP("//=", TokenType::FLOOR_DIV_EQ);
		CHECK_OP("**=", TokenType::POW_EQ);
		CHECK_OP("..", TokenType::DOT_DOT);
		CHECK_OP("//", TokenType::FLOOR_DIV);
		CHECK_OP("**", TokenType::POW);
		CHECK_OP("%=", TokenType::MOD_EQ);
		CHECK_OP("++", TokenType::INCREMENT);
		CHECK_OP("--", TokenType::DECREMENT);
		CHECK_OP("+=", TokenType::PLUS_EQ);
		CHECK_OP("-=", TokenType::MINUS_EQ);
		CHECK_OP("->", TokenType::ARROW);
		CHECK_OP("*=", TokenType::STAR_EQ);
		CHECK_OP("!=", TokenType::NEQ);
		CHECK_OP("<=", TokenType::LTE);
		CHECK_OP(">=", TokenType::GTE);
		CHECK_OP("/=", TokenType::DIV_EQ);
		CHECK_OP("&=", TokenType::AND_EQ);
		CHECK_OP("|=", TokenType::OR_EQ);
		CHECK_OP("^=", TokenType::XOR_EQ);
		CHECK_OP("==", TokenType::EQ);
		switch (c) {
		case '=':
			pushToken(TokenType::ASSIGN, "=");
			break;
		case '!':
			pushToken(TokenType::NOT, "!");
			break;
		case '|':
			pushToken(TokenType::OR, "|");
			break;
		case '&':
			pushToken(TokenType::AND, "&");
			break;
		case '>':
			pushToken(TokenType::GT, ">");
			break;
		case '^':
			pushToken(TokenType::XOR, "^");
			break;
		case '<':
			pushToken(TokenType::LT, "<");
			break;
		case '(':
			pushToken(TokenType::LPAREN, "(");
			break;
		case ')':
			pushToken(TokenType::RPAREN, ")");
			break;
		case '[':
			pushToken(TokenType::LBRACKET, "[");
			break;
		case ']':
			pushToken(TokenType::RBRACKET, "]");
			break;
		case '{':
			pushToken(TokenType::LBRACE, "{");
			break;
		case '}':
			pushToken(TokenType::RBRACE, "}");
			break;
		case ',':
			pushToken(TokenType::COMMA, ",");
			break;
		case '+':
			pushToken(TokenType::PLUS, "+");
			break;
		case '$':
			pushToken(TokenType::DOLLAR, "$");
			break;
		case '@':
			pushToken(TokenType::AT, "@");
			break;
		case '-':
			pushToken(TokenType::MINUS, "-");
			break;
		case '*':
			pushToken(TokenType::STAR, "*");
			break;
		case '/':
			pushToken(TokenType::SLASH, "/");
			break;
		case '.':
			pushToken(TokenType::DOT, ".");
			break;
		case '%':
			pushToken(TokenType::MOD, "%");
			break;
		case '#':
			if (expandingMacros.empty() && code.compare(i, 5, "#mode") == 0 && !isalnum((unsigned char)(i + 5 < code.size() ? code[i + 5] : ' ')) &&
				 (i + 5 >= code.size() || code[i + 5] != '_')) // the pragma line itself is blanked by scanPragma, so this one is out of place
				lexErrors.push_back(LangError("misplaced-mode-pragma", "'#mode' must come before any code", 0, line, tokCol)
											  .help("put `#mode=strict` at the very top of the file: only a shebang line, blank lines and comments may come before it"));
			else if (expandingMacros.empty() && code.compare(i, 7, "#module") == 0 && (i + 7 >= code.size() || !(isalnum((unsigned char)code[i + 7]) || code[i + 7] == '_')))
				lexErrors.push_back(LangError("misplaced-mode-pragma", "'#module' must come before any code", 0, line, tokCol)
											  .help("put `#module` at the top of the file: only a shebang line, blank lines, comments and `#mode=...` may come before it"));
			pushToken(TokenType::HASHTAG, "#");
			break;
		case ':':
			if (i + 1 < code.size() && code[i + 1] == '=') {
				pushToken(TokenType::COLON_EQ, ":=");
				i++;
				col++;
			} else {
				pushToken(TokenType::COLON, ":");
			}
			break;
		case ';':
			lexErrors.push_back(UnexpectedTokenError("y-- has no statement separator, so ';' is not allowed", line, col)
										  .help("remove the ';' and put each statement on its own line"));
			break;
		default:
			if ((unsigned char)c >= 0x80) { // one error for a whole run of non-ASCII bytes
				string run;
				while (i < code.size() && (unsigned char)code[i] >= 0x80)
					run += code[i++];
				lexErrors.push_back(UnexpectedTokenError("unexpected non-ASCII text '" + run + "'", line, col)
											  .help("names may only use ASCII letters, digits and '_'; non-ASCII text is allowed inside strings"));
				col += 1;
				continue;
			}
			lexErrors.push_back(UnexpectedTokenError(string("unexpected character '") + c + "'", line, col)
										  .help("remove it; y-- has no operator that uses this character"));
			break;
		}
		i++;
		col++;
	}
	for (auto &f : condStack)
		lexErrors.push_back(SyntaxError("<<" + f.name + ">> is never closed", f.line, f.col).help(string("add ") + (f.kind == 'i' ? "<<endif>>" : "<<endifdef>>") + " after the last branch"));
	// END sits just after the last real character, so "unexpected end of file" points at real source
	int endLine = 1, endCol = 1;
	size_t lastReal = code.find_last_not_of(" \t\r\n");
	if (lastReal != string::npos) {
		size_t lastNl = code.rfind('\n', lastReal);
		endLine = 1 + (int)std::count(code.begin(), code.begin() + lastReal, '\n');
		endCol = (int)(lastNl == string::npos ? lastReal + 1 : lastReal - lastNl) + 1;
	}
	tokens.push_back({TokenType::END, "", endLine, endCol});
	return tokens;
}

vector<Token> tokenize(const string &code) {
	std::unordered_map<std::string, std::string> macros;
	for (auto &d : lexDefines)
		macros[d.first] = defineText(d.second);
	importedFiles.clear();
	if (!lexSourcePath.empty()) { // the main file counts as pasted, so a cycle back to it does nothing
		std::error_code ec;
		importedFiles.insert(std::filesystem::weakly_canonical(lexSourcePath, ec).string());
	}
	auto toks = tokenize(code, macros);
	rewriteStdImports(toks);
	return toks;
}

// `#mode=strict` / `#mode=dynamic`: only a shebang line, blank lines and comments (`~...`, backtick blocks) may come before it
PragmaInfo scanPragma(const string &code) {
	PragmaInfo info;
	info.cleaned = code;
	size_t i = code.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
	int line = 1, col = 1;
	auto adv = [&]() {
		if (code[i] == '\n') {
			line++;
			col = 1;
		} else
			col++;
		i++;
	};
	if (code.compare(i, 2, "#!") == 0) // shebang
		while (i < code.size() && code[i] != '\n')
			adv();
	while (i < code.size()) {
		char c = code[i];
		if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
			adv();
		} else if (c == '~') {
			while (i < code.size() && code[i] != '\n')
				adv();
		} else if (c == '`') {
			size_t fence = 1;
			while (i + fence < code.size() && code[i + fence] == '`')
				fence++;
			if (fence < 3)
				fence = 1;
			for (size_t k = 0; k < fence; k++)
				adv();
			while (i < code.size()) {
				if (code[i] == '`') {
					size_t run = 0;
					while (i + run < code.size() && code[i + run] == '`')
						run++;
					if (fence == 1 || run >= fence) {
						for (size_t k = 0; k < (fence == 1 ? 1 : run); k++)
							adv();
						break;
					}
					for (size_t k = 0; k < run; k++)
						adv();
					continue;
				}
				adv();
			}
		} else if (c == '#' && code.compare(i, 7, "#module") == 0 && (i + 7 >= code.size() || !(isalnum((unsigned char)code[i + 7]) || code[i + 7] == '_'))) {
			// `#module` or `#module name`; anything after it (a `~` comment aside) is an error
			int pline = line, pcol = col;
			size_t start = i;
			while (i < code.size() && code[i] != '\n')
				adv();
			string text = code.substr(start, i - start);
			size_t k = 7;
			auto skipWs = [&]() {
				while (k < text.size() && (text[k] == ' ' || text[k] == '\t' || text[k] == '\r'))
					k++;
			};
			skipWs();
			string word;
			while (k < text.size() && (isalnum((unsigned char)text[k]) || text[k] == '_'))
				word += text[k++];
			skipWs();
			bool ok = k >= text.size() || text[k] == '~';
			if (info.module) {
				info.errors.push_back(LangError("module-pragma", "the file is already marked by the '#module' on line " + std::to_string(info.moduleLine), 0, pline, pcol)
												  .help("a file is a module once: remove this line"));
			} else if (!ok) {
				info.errors.push_back(LangError("module-pragma", "malformed '#module' line", 0, pline, pcol)
												  .help("write `#module` or `#module name` (the name is the file name without `.ymm`) on a line of its own"));
			} else {
				info.module = true;
				info.moduleName = word;
				info.moduleLine = pline;
				info.moduleCol = pcol;
			}
			for (size_t q = start; q < start + text.size(); q++)
				if (info.cleaned[q] != '\r')
					info.cleaned[q] = ' ';
		} else if (c == '#' && code.compare(i, 5, "#mode") == 0 && (i + 5 >= code.size() || !(isalnum((unsigned char)code[i + 5]) || code[i + 5] == '_'))) {
			int pline = line, pcol = col;
			size_t start = i;
			while (i < code.size() && code[i] != '\n')
				adv();
			string text = code.substr(start, i - start);
			size_t k = 5;
			size_t codeAt = string::npos; // code after `#mode=strict` on the same line keeps its line number
			auto skipWs = [&]() {
				while (k < text.size() && (text[k] == ' ' || text[k] == '\t' || text[k] == '\r'))
					k++;
			};
			skipWs();
			string word;
			bool ok = k < text.size() && text[k] == '=';
			if (ok) {
				k++;
				skipWs();
				while (k < text.size() && (isalnum((unsigned char)text[k]) || text[k] == '_'))
					word += text[k++];
				skipWs();
				if (k < text.size() && text[k] != '~') {
					if (k > 0 && (text[k - 1] == ' ' || text[k - 1] == '\t') && (word == "strict" || word == "dynamic"))
						codeAt = k; // code may follow the pragma after a space
					else
						ok = false; // junk after the mode name
				}
			}
			if (info.found) {
				info.errors.push_back(LangError("duplicate-mode-pragma", "the mode is already set by the '#mode' on line " + std::to_string(info.line), 0, pline, pcol)
												  .help("a file has one mode: remove this line"));
			} else if (!ok || (word != "strict" && word != "dynamic")) {
				string shown = ok ? word : text.substr(5);
				while (!shown.empty() && (shown.back() == '\r' || shown.back() == ' '))
					shown.pop_back();
				info.errors.push_back(LangError("unknown-mode", ok ? "unknown mode '" + shown + "'" : "malformed '#mode' line", 0, pline, pcol)
												  .help("known modes: strict, dynamic (write `#mode=strict` or `#mode=dynamic`)"));
			} else {
				info.found = true;
				info.strict = word == "strict";
				info.line = pline;
			}
			for (size_t q = start; q < start + (codeAt == string::npos ? text.size() : codeAt); q++)
				if (info.cleaned[q] != '\r')
					info.cleaned[q] = ' ';
			if (codeAt != string::npos)
				break; // code follows on this line: no later pragma
		} else
			break; // the first real token: no pragma may follow
	}
	return info;
}
