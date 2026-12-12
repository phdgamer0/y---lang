#include "ylang/lexer.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>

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

// macros currently being expanded (guards against macros that reference each other)
static thread_local vector<string> expandingMacros;

vector<Token> tokenize(const string &code, std::unordered_map<std::string, std::string>& macros) {
	vector<Token> tokens;
	size_t i = 0;
	int line = 1;
	int col = 1;
	int tokCol = 1; // 1-based column where the current token starts
	int multiLineString = 0; // line of the first string that ran over several lines (a missing quote's usual culprit)
	auto pushToken = [&](TokenType t, string v) {
		tokens.push_back({t, v, line, tokCol});
	};
	if (expandingMacros.empty() && code.compare(0, 2, "#!") == 0) { // shebang line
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
					put((char)v);
					col += (int)(j - i);
					i = j;
					continue;
				}
				if (nx == 'x') {
					if (i + 3 < code.size() && isxdigit((unsigned char)code[i + 2]) && isxdigit((unsigned char)code[i + 3])) {
						put((char)std::stoi(code.substr(i + 2, 2), nullptr, 16));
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
			i++;
			col++;
			while (i < code.size() && code[i] != '`') {
				if (code[i] == '\n') {
					line++;
					col = 1;
				} else {
					col++;
				}
				i++;
			}
			if (i < code.size()) {
				i++;
				col++;
			} else
				lexErrors.push_back(UnterminatedLiteralError("block comment is never closed", startLine, startCol)
											  .help("add a closing ` where the comment should end"));
			continue;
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
				string target = "";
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
						string replacement = "";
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
				isFloat = true;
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
		col += string(str).length();                    \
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
   return tokenize(code, macros);
}

// `#mode=strict` / `#mode=dynamic`: only a shebang line, blank lines and comments (`~...`, backtick blocks) may come before it
PragmaInfo scanPragma(const string &code) {
	PragmaInfo info;
	info.cleaned = code;
	size_t i = 0;
	int line = 1, col = 1;
	auto adv = [&]() {
		if (code[i] == '\n') {
			line++;
			col = 1;
		} else
			col++;
		i++;
	};
	if (code.compare(0, 2, "#!") == 0) // shebang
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
			adv();
			while (i < code.size() && code[i] != '`')
				adv();
			if (i < code.size())
				adv();
		} else if (c == '#' && code.compare(i, 5, "#mode") == 0 && (i + 5 >= code.size() || !(isalnum((unsigned char)code[i + 5]) || code[i + 5] == '_'))) {
			int pline = line, pcol = col;
			size_t start = i;
			while (i < code.size() && code[i] != '\n')
				adv();
			string text = code.substr(start, i - start);
			size_t k = 5;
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
				if (k < text.size() && text[k] != '~')
					ok = false; // junk after the mode name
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
			for (size_t q = start; q < start + text.size(); q++)
				if (info.cleaned[q] != '\r')
					info.cleaned[q] = ' ';
		} else
			break; // the first real token: no pragma may follow
	}
	return info;
}
