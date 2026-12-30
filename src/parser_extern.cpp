// `extern` blocks (docs/ffi.md). The parser does not keep a new statement kind: it rewrites the block into ordinary y-- source and
// goes on parsing that. For every declared function
//
//     let __ffib_N := __ffi_bind(H, "<key>")                       ~ loads the library and finds the symbol now (ImportError when missing)
//     define function f(x: float64) -> float64: { return __ffi_call(H, x) }
//
// where <key> is the declaration (src/ffi_sig.cpp) and H a 48-bit hash of it. The checker, the VM and the native backend recognise
// the function by FuncStmt::ffiKey (set in parseStmt); the types of the parameters are the user's own tokens, so the VM checks and
// converts arguments with the machinery every typed function has.
#include "ylang/features.hpp"
#include "ylang/parser.hpp"
#include "ylang/ffi.hpp"
#include <string>
#include <vector>

static std::string ffiEscape(const std::string &s) {
	std::string o;
	for (char c : s) {
		if (c == '\\') o += "\\\\";
		else if (c == '"') o += "\\\"";
		else if (c == '\n') o += "\\n";
		else o += c;
	}
	return o;
}

bool Parser::atExtern() {
	return peek().type == TokenType::IDENTIFIER && peek().value == "extern" && pos + 1 < tokens.size() &&
			 (tokens[pos + 1].type == TokenType::STRING || (tokens[pos + 1].type == TokenType::IDENTIFIER && tokens[pos + 1].value == "struct"));
}

void Parser::expandExtern() {
	Token ext = tokens[pos];
	size_t start = pos;
	advance(); // `extern`
	if (std::string out = ylang::leftOutFeature("extern"); !out.empty()) throw SyntaxError(out, ext.line, ext.col);
#if defined(__EMSCRIPTEN__) || defined(YLANG_WASM)
	throw SyntaxError("`extern` is not available on a WASM target: there is no dynamic library loader (S0055 ffi-unavailable-platform)", ext.line, ext.col)
		.help("import the function from JavaScript or WASI instead, or run the program with ymm on a desktop platform");
#endif
	if (peek().type == TokenType::IDENTIFIER && peek().value == "struct") {
		expandExternStruct(start, ext);
		return;
	}
	std::vector<string> libs;
	consume(TokenType::STRING, "Expected a library name after 'extern'");
	libs.push_back(tokens[pos - 1].value);
	while (match(TokenType::OR)) {
		consume(TokenType::STRING, "Expected another library name after '|'");
		libs.push_back(tokens[pos - 1].value);
	}
	string ns;
	if (peek().type == TokenType::IDENTIFIER && peek().value == "as") {
		advance();
		consume(TokenType::IDENTIFIER, "Expected a namespace name after 'as'");
		ns = tokens[pos - 1].value;
	}
	consume(TokenType::COLON, "Expected ':' after the library name of an extern block");
	consume(TokenType::LBRACE, "Expected '{' to open the extern block");
	struct Chunk { string text; int line, col; };
	std::vector<Chunk> binds, fns;
	std::vector<std::pair<string, string>> keys; // function name -> key
	while (!isAtEnd() && peek().type != TokenType::RBRACE) {
		int dline = peek().line, dcol = peek().col;
		consume(TokenType::DEFINE, "Only `define function name(...) -> T` declarations may appear in an extern block");
		consume(TokenType::FUNCTION, "Expected 'function' after 'define' in an extern block");
		consume(TokenType::IDENTIFIER, "Expected the function name");
		string fname = tokens[pos - 1].value;
		consume(TokenType::LPAREN, "Expected '(' after the function name");
		string sigParams, callArgs;
		std::vector<std::pair<string, string>> kparams;
		bool varargs = false;
		auto typeText = [&](size_t from, size_t to) { // the tokens [from, to) as spaced text, c_* aliases replaced
			string s;
			for (size_t i = from; i < to; i++) {
				string v = tokens[i].value;
				if (tokens[i].type == TokenType::IDENTIFIER) {
					string al = ffi::aliasFor(v);
					if (!al.empty()) v = al;
				}
				s += (s.empty() ? "" : " ") + v;
			}
			return s;
		};
		while (peek().type != TokenType::RPAREN) {
			if (match(TokenType::DOT_DOT_DOT)) {
				varargs = true;
				// D172: a strict file types the variadic arguments (C needs their exact width, so a plain int or float is refused): any fixed-width number, bool, str or ptr
				sigParams += (sigParams.empty() ? "" : ", ") + string("*args") +
					(strictFile ? string(": int8 | int16 | int32 | int64 | uint8 | uint16 | uint32 | uint64 | float32 | float64 | bool | str | ptr") : string());
				callArgs += ", *args";
				break;
			}
			string mods;
			while (peek().type == TokenType::AT || peek().type == TokenType::CONST || peek().type == TokenType::DOLLAR)
				mods += advance().value + " ";
			consume(TokenType::IDENTIFIER, "Expected the parameter name");
			string pname = tokens[pos - 1].value;
			consume(TokenType::COLON, "An extern parameter needs a type: `name: type`");
			size_t from = pos;
			int depth = 0;
			while (!isAtEnd() && !(depth == 0 && (peek().type == TokenType::COMMA || peek().type == TokenType::RPAREN))) {
				TokenType t = peek().type;
				if (t == TokenType::LPAREN || t == TokenType::LBRACKET) depth++;
				if (t == TokenType::RPAREN || t == TokenType::RBRACKET) depth--;
				advance();
			}
			size_t to = pos;
			string key = typeText(from, to);
			// the type the generated function declares: a callback becomes `function[(T, ...) -> R]`, the rest is written as given
			string declared;
			bool isRefType = false;
			size_t f2 = from;
			while (f2 < to && (tokens[f2].type == TokenType::AT || tokens[f2].type == TokenType::CONST)) {
				if (tokens[f2].type == TokenType::AT) isRefType = true;
				f2++;
			}
			if (f2 < to && tokens[f2].type == TokenType::IDENTIFIER && tokens[f2].value == "callback") {
				size_t i = f2 + 1;
				if (i >= to || tokens[i].type != TokenType::LPAREN)
					throw SyntaxError("callback needs a parameter list: callback(a: ptr, b: ptr) -> int32", tokens[f2].line, tokens[f2].col);
				i++;
				std::vector<string> cps;
				int d = 0;
				size_t ps = i;
				for (; i < to; i++) {
					TokenType t = tokens[i].type;
					if (t == TokenType::LPAREN || t == TokenType::LBRACKET) d++;
					if ((t == TokenType::RPAREN && d == 0) || (t == TokenType::COMMA && d == 0)) {
						size_t a = ps;
						if (a + 1 < i && tokens[a].type == TokenType::IDENTIFIER && tokens[a + 1].type == TokenType::COLON) a += 2;
						if (i > a) cps.push_back(typeText(a, i));
						ps = i + 1;
						if (t == TokenType::RPAREN) break;
						continue;
					}
					if (t == TokenType::RPAREN || t == TokenType::RBRACKET) d--;
				}
				i++; // `)`
				string ret = "None";
				if (i < to && tokens[i].type == TokenType::ARROW) {
					size_t r0 = ++i;
					while (i < to && !(tokens[i].type == TokenType::IDENTIFIER && tokens[i].value == "retained")) i++;
					ret = typeText(r0, i);
				}
				bool retained = i < to && tokens[i].type == TokenType::IDENTIFIER && tokens[i].value == "retained";
				declared = "function[(";
				for (size_t k = 0; k < cps.size(); k++) declared += (k ? ", " : "") + cps[k];
				declared += ") -> " + ret + "]";
				if (retained) declared += " | ptr"; // a retained callback is the pointer of an Ffi.callback (dynamic code may pass a bare function: it lives until the program ends)
			} else {
				declared = key;
				// a `bytes` buffer is written by the callee: bind it by reference (a plain parameter would be a copy), unless it is `const`
				bool isConstP = mods.find("const") != string::npos;
				for (size_t q = from; q < f2; q++)
					if (tokens[q].type == TokenType::CONST) isConstP = true;
				if (f2 < to && tokens[f2].type == TokenType::IDENTIFIER && tokens[f2].value == "bytes" && !isRefType && !isConstP && mods.find('@') == string::npos)
					declared = "@" + key;
			}
			(void)isRefType;
			sigParams += (sigParams.empty() ? "" : ", ") + mods + pname + ": " + declared;
			// `@x` parameters are passed on as references so the callee can write them back
			bool refParam = key.rfind('@', 0) == 0 || mods.find('@') != string::npos;
			callArgs += ", " + string(refParam ? "@" : "") + pname;
			kparams.push_back({pname, key});
			if (!match(TokenType::COMMA))
				break;
		}
		consume(TokenType::RPAREN, "Expected ')' after the parameters");
		string retKey = "None", retDeclared = "None", freeName, symbol = fname;
		bool errnoMark = false;
		if (match(TokenType::ARROW)) {
			size_t from = pos;
			while (!isAtEnd() && peek().type != TokenType::DEFINE && peek().type != TokenType::RBRACE &&
					 !(peek().type == TokenType::IDENTIFIER && (peek().value == "errno" || peek().value == "free" || peek().value == "as")))
				advance();
			retKey = typeText(from, pos);
			string d;
			for (size_t i = from; i < pos; i++) {
				string v = tokens[i].value;
				if (tokens[i].type == TokenType::IDENTIFIER) {
					string al = ffi::aliasFor(v);
					if (!al.empty()) v = al;
					if (v == "owned_str") v = "str";
				}
				d += (d.empty() ? "" : " ") + v;
			}
			retDeclared = d.empty() ? "None" : d;
			if (retKey.empty()) retKey = "None";
		}
		while (peek().type == TokenType::IDENTIFIER && (peek().value == "errno" || peek().value == "free" || peek().value == "as")) {
			string w = advance().value;
			if (w == "errno") {
				errnoMark = true;
			} else {
				consume(TokenType::STRING, "Expected a string after '" + w + "'");
				(w == "free" ? freeName : symbol) = tokens[pos - 1].value;
			}
		}
		string key = ffi::makeKey(libs, symbol, errnoMark, varargs, retKey, freeName, kparams);
		uint64_t h = ffi::keyHash(key);
		static int bindCounter = 0;
		binds.push_back({"let __ffib_" + std::to_string(++bindCounter) + " := __ffi_bind(" + std::to_string(h) + ", \"" + ffiEscape(key) + "\")\n", dline, dcol});
		fns.push_back({"define function " + fname + "(" + sigParams + ") -> " + retDeclared + ": { return __ffi_call(" + std::to_string(h) + callArgs + ") }\n", dline, dcol});
		keys.push_back({fname, key});
	}
	consume(TokenType::RBRACE, "Expected '}' to close the extern block");
	std::vector<Chunk> all = binds;
	if (keys.empty()) { // an empty block still loads its library
		std::vector<std::pair<string, string>> none;
		string key = ffi::makeKey(libs, "", false, false, "None", "", none);
		all.push_back({"let __ffib_0 := __ffi_bind(" + std::to_string(ffi::keyHash(key)) + ", \"" + ffiEscape(key) + "\")\n", ext.line, ext.col});
	}
	if (!ns.empty())
		all.push_back({"define class " + ns + ": {\n#public:\n", ext.line, ext.col});
	for (auto &c : fns)
		all.push_back(c);
	if (!ns.empty())
		all.push_back({"#private:\n#protected:\n}\n", ext.line, ext.col});
	for (auto &k : keys)
		ffiKeys[k.first] = k.second;
	std::vector<Token> gen;
	for (auto &c : all) {
		std::vector<Token> part = tokenize(c.text);
		if (!part.empty() && part.back().type == TokenType::END)
			part.pop_back();
		for (auto &t : part) {
			t.line = c.line;
			t.col = c.col;
		}
		gen.insert(gen.end(), part.begin(), part.end());
	}
	tokens.erase(tokens.begin() + start, tokens.begin() + pos);
	tokens.insert(tokens.begin() + start, gen.begin(), gen.end());
	pos = start;
}

// `extern struct Name`, `extern struct Name: [packed(n): | align(n):] { field: type ... }`: a class with typed fields and a copy hook (a record: every
// binding copies it, as for C) plus `__ffi_struct`, which registers the C layout. The checker and the VM find the class by ClassStmt::ffiKey.
// a count in an extern struct: a whole number from 1 to 2^30
static size_t externCount(const Token &t, const string &what) {
	size_t n = 0;
	for (char c : t.value) {
		if (c == '_') continue;
		if (!isdigit((unsigned char)c) || (n = n * 10 + (size_t)(c - '0')) > (size_t)1 << 30) { n = 0; break; }
	}
	if (n == 0) throw SyntaxError(what + " must be a whole number from 1 to 1073741824, got " + t.value, t.line, t.col);
	return n;
}

void Parser::expandExternStruct(size_t start, const Token &ext) {
	advance(); // `struct`
	consume(TokenType::IDENTIFIER, "Expected the struct name");
	string name = tokens[pos - 1].value;
	size_t pack = 0, alignAttr = 0;
	bool opaque = true;
	std::vector<std::vector<string>> fields; // name, type text, count
	std::vector<std::pair<string, string>> decls; // field name, the type the class declares
	if (match(TokenType::COLON)) {
		while (peek().type == TokenType::IDENTIFIER && (peek().value == "packed" || peek().value == "align") && pos + 1 < tokens.size() && tokens[pos + 1].type == TokenType::LPAREN) {
			string attr = advance().value;
			advance();
			consume(TokenType::NUMBER, "Expected a number in " + attr + "(...)");
			size_t n = externCount(tokens[pos - 1], attr + "(...)");
			consume(TokenType::RPAREN, "Expected ')'");
			if (n == 0 || (n & (n - 1)) != 0)
				throw SyntaxError(attr + "(" + std::to_string(n) + "): the number must be a power of two", tokens[pos - 1].line, tokens[pos - 1].col);
			(attr == "packed" ? pack : alignAttr) = n;
			consume(TokenType::COLON, "Expected ':' after " + attr + "(...)");
		}
		consume(TokenType::LBRACE, "Expected '{' to open the struct fields");
		opaque = false;
		while (!isAtEnd() && peek().type != TokenType::RBRACE) {
			consume(TokenType::IDENTIFIER, "Expected a field name");
			string fname = tokens[pos - 1].value;
			consume(TokenType::COLON, "A struct field needs a type: `name: type`");
			string decl;
			size_t count = 0;
			size_t from = pos;
			int depth = 0;
			while (!isAtEnd() && !(depth == 0 && (peek().type == TokenType::RBRACE || peek().type == TokenType::COMMA || (peek().type == TokenType::IDENTIFIER && pos + 1 < tokens.size() && tokens[pos + 1].type == TokenType::COLON && pos > from)))) {
				TokenType t = peek().type;
				if (t == TokenType::LBRACKET) depth++;
				if (t == TokenType::RBRACKET) depth--;
				advance();
			}
			std::vector<Token> tt(tokens.begin() + from, tokens.begin() + pos);
			string base;
			for (size_t q = 0; q < tt.size(); q++) {
				if (tt[q].type == TokenType::LBRACKET && q + 2 < tt.size() + 0 && tt[q + 1].type == TokenType::NUMBER && tt[q + 2].type == TokenType::RBRACKET && q + 3 == tt.size()) {
					count = externCount(tt[q + 1], "the array size of '" + fname + "'");
					break;
				}
				string v = tt[q].value;
				if (tt[q].type == TokenType::IDENTIFIER) {
					string al = ffi::aliasFor(v);
					if (!al.empty()) v = al;
				}
				base += (base.empty() ? "" : " ") + v;
			}
			if (base.empty())
				throw SyntaxError("The field '" + fname + "' has no type", ext.line, ext.col);
			decl = count ? "list[" + base + "]" : base;
			fields.push_back({fname, base, std::to_string(count)});
			decls.push_back({fname, decl});
			match(TokenType::COMMA);
		}
		consume(TokenType::RBRACE, "Expected '}' to close the struct");
	}
	string key = ffi::makeStructKey(name, pack, alignAttr, opaque, fields);
	uint64_t h = ffi::keyHash(key);
	string cls = "define class " + name + ": {\n#public:\n";
	string params, body, copyArgs;
	for (auto &d : decls) {
		params += (params.empty() ? "" : ", ") + d.first + ": " + d.second;
		body += "let self." + d.first + ": " + d.second + " = " + d.first + "\n";
		copyArgs += (copyArgs.empty() ? "" : ", ") + string("self.") + d.first;
	}
	cls += "define function __construct__(" + params + ") -> object: { " + (body.empty() ? "" : body) + " }\n";
	if (!decls.empty())
		cls += "define function __copy__() -> " + name + ": { return " + name + "(" + copyArgs + ") }\n";
	cls += "#private:\n#protected:\n}\n";
	string reg = "let __ffis_" + name + " := __ffi_struct(" + std::to_string(h) + ", \"" + ffiEscape(key) + "\", " + name + ")\n";
	ffiStructs[name] = key;
	classNames.insert(name);
	std::vector<Token> gen;
	for (const string &text : {cls, reg}) {
		std::vector<Token> part = tokenize(text);
		if (!part.empty() && part.back().type == TokenType::END)
			part.pop_back();
		for (auto &t : part) {
			t.line = ext.line;
			t.col = ext.col;
		}
		gen.insert(gen.end(), part.begin(), part.end());
	}
	tokens.erase(tokens.begin() + start, tokens.begin() + pos);
	tokens.insert(tokens.begin() + start, gen.begin(), gen.end());
	pos = start;
}
