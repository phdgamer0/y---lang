#include "ylang/int128.hpp"
#include "ylang/parser.hpp"
#include "ylang/compiler.hpp"
#include "ylang/serialization.hpp"
#include <algorithm>
#include <set>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>
#include "ylang/lexer.hpp"
#include "installed_ymm.hpp"

// the left side of an assignment must be something that can hold a value
static void checkAssignTarget(Expr *e, int line, int col) {
	if (dynamic_cast<VarExpr *>(e) || dynamic_cast<IndexExpr *>(e) || dynamic_cast<GetExpr *>(e) ||
		 dynamic_cast<OwnershipExpr *>(e))
		return;
	string why = "Cannot assign to this expression; the left side of '=' must be a variable, an index or a field";
	if (dynamic_cast<CallExpr *>(e) || dynamic_cast<MethodCallExpr *>(e))
		why = "Cannot assign to a function call; the left side of '=' must be a variable, an index or a field";
	else if (auto b = dynamic_cast<BinExpr *>(e)) {
		if (b->op == TokenType::MINUS && dynamic_cast<VarExpr *>(b->left))
			why += ". Names cannot contain '-': write 'my_var' instead of 'my-var'";
	}
	throw SyntaxError(why, line, col);
}

#include "ylang/diagnostics.hpp"
#include <optional>

// Does control always leave this block (return, throw, exit, an endless loop, every branch of an if/try/switch)? A function that declares a result
// type must not be able to fall off its end (the result would be None, not the declared type).
static bool blockHasBreak(const vector<Stmt *> &b) { // a `break` of this loop (nested loops keep their own)
	for (Stmt *s : b) {
		if (!s)
			continue;
		if (s->type == StmtType::BREAK)
			return true;
		if (s->type == StmtType::RETURN || s->type == StmtType::THROW)
			return false; // the rest is never reached
		if (s->type == StmtType::IF) {
			auto *i = static_cast<IfStmt *>(s);
			if (blockHasBreak(i->body) || blockHasBreak(i->elseBody))
				return true;
			for (auto &e : i->elifs)
				if (blockHasBreak(e.second))
					return true;
		} else if (s->type == StmtType::TRY) {
			auto *t = static_cast<TryStmt *>(s);
			if (blockHasBreak(t->tryBlock) || blockHasBreak(t->elseBlock) || blockHasBreak(t->finallyBlock))
				return true;
			for (auto &c : t->catches)
				if (blockHasBreak(c.body))
					return true;
		} else if (s->type == StmtType::SWITCH) {
			auto *w = static_cast<SwitchStmt *>(s);
			if (blockHasBreak(w->defaultBody))
				return true;
			for (auto &c : w->cases)
				if (blockHasBreak(c.body))
					return true;
		}
	}
	return false;
}
bool blockLeaves(const vector<Stmt *> &body) {
	for (Stmt *s : body) {
		if (!s)
			continue;
		switch (s->type) {
		case StmtType::RETURN:
		case StmtType::THROW:
			return true;
		case StmtType::IF: {
			auto *i = static_cast<IfStmt *>(s);
			if (i->condition && i->condition->type == ExprType::BOOL && static_cast<BoolExpr *>(i->condition)->value && blockLeaves(i->body))
				return true;
			if (i->elseBody.empty())
				break;
			bool all = blockLeaves(i->body) && blockLeaves(i->elseBody);
			for (auto &e : i->elifs)
				all = all && blockLeaves(e.second);
			if (all)
				return true;
			break;
		}
		case StmtType::WHILE:
		case StmtType::DO_WHILE: {
			Expr *c = s->type == StmtType::WHILE ? static_cast<WhileStmt *>(s)->condition : static_cast<DoWhileStmt *>(s)->condition;
			const auto &b = s->type == StmtType::WHILE ? static_cast<WhileStmt *>(s)->body : static_cast<DoWhileStmt *>(s)->body;
			if (c && c->type == ExprType::BOOL && static_cast<BoolExpr *>(c)->value && !blockHasBreak(b))
				return true;
			break;
		}
		case StmtType::EXPR: {
			auto *e = static_cast<ExprStmt *>(s)->expr;
			if (e && e->type == ExprType::CALL && !static_cast<CallExpr *>(e)->callee && static_cast<CallExpr *>(e)->name == "exit")
				return true;
			break;
		}
		case StmtType::TRY: {
			auto *t = static_cast<TryStmt *>(s);
			if (blockLeaves(t->finallyBlock))
				return true;
			bool all = blockLeaves(t->tryBlock) || blockLeaves(t->elseBlock);
			for (auto &c : t->catches)
				all = all && blockLeaves(c.body);
			if (all)
				return true;
			break;
		}
		case StmtType::SWITCH: {
			auto *w = static_cast<SwitchStmt *>(s);
			if (w->defaultBody.empty())
				break;
			bool all = blockLeaves(w->defaultBody) && !blockHasBreak(w->defaultBody); // a `break` on the way ends the switch and goes on after it
			for (auto &c : w->cases)
				all = all && blockLeaves(c.body) && !blockHasBreak(c.body);
			if (all)
				return true;
			break;
		}
		default:
			break;
		}
	}
	return false;
}

#include "ylang/fixed_kinds.hpp"
#include "ylang/ffi.hpp"

// the names `x is NAME` takes as a type test (the same list as ylang_tt::isTypeName in type_test.hpp)
static bool isTypeNameWord(const std::string &n) {
	static const char *names[] = {"int", "float", "str", "string", "bool", "bigint", "list", "dict", "set", "tuple", "vector", "range", "bytes", "int8", "int16", "int32", "int64", "uint8", "uint16", "uint32", "uint64", "byte", "float32", "float64", "ptr"};
	for (auto *s : names)
		if (n == s)
			return true;
	return false;
}

static bool startsStatement(TokenType t) {
	switch (t) {
	case TokenType::DEFINE:
	case TokenType::CLASS:
	case TokenType::LET:
	case TokenType::CONST:
	case TokenType::IF:
	case TokenType::WHILE:
	case TokenType::FOR:
	case TokenType::TRY:
	case TokenType::SWITCH:
	case TokenType::RETURN:
	case TokenType::IMPORT:
	case TokenType::THROW:
	case TokenType::ASSERT:
	case TokenType::BREAK:
	case TokenType::CONTINUE:
	case TokenType::IDENTIFIER:
		return true;
	default:
		return false;
	}
}

// skip to where the next statement probably starts: a statement-like token on a later line, outside every
// brace the broken statement opened (counted from stmtStart). In a block, stop before the '}' that closes it.
void Parser::synchronize(bool inBlock, size_t stmtStart) {
	int lastLine = pos > 0 ? tokens[pos - 1].line : 0;
	int depth = 0;
	for (size_t i = stmtStart; i < pos && i < tokens.size(); i++)
		if (tokens[i].type == TokenType::LBRACE)
			depth++;
		else if (tokens[i].type == TokenType::RBRACE && depth > 0)
			depth--;
	while (!isAtEnd()) {
		const Token &t = peek();
		if (depth == 0 && t.type == TokenType::RBRACE && inBlock)
			return;
		if (depth == 0 && t.line > lastLine && startsStatement(t.type))
			return;
		if (t.type == TokenType::LBRACE)
			depth++;
		else if (t.type == TokenType::RBRACE && depth > 0)
			depth--;
		advance();
	}
}

static const std::vector<string> &keywordList() {
	static const std::vector<string> k = {"let", "define", "function", "return", "if", "elif", "else", "for", "while", "do",
		"then", "break", "continue", "try", "catch", "throw", "finally", "assert", "switch", "case", "default", "import",
		"from", "class", "inherits", "public", "private", "protected", "const", "lambda", "cached", "in"};
	return k;
}

// parse one statement; on a syntax error record it, skip past the broken statement and return nullptr
static Expr *cloneSimple(Expr *e) { // a place without side effects: a name, a field, an element at a name / number / string
	if (auto *v = dynamic_cast<VarExpr *>(e)) {
		auto *n = new VarExpr(v->name);
		n->line = v->line; n->col = v->col;
		return n;
	}
	if (auto *g = dynamic_cast<GetExpr *>(e)) {
		Expr *o = cloneSimple(g->object);
		if (!o) return nullptr;
		auto *n = new GetExpr(o, g->name);
		n->line = g->line; n->col = g->col;
		return n;
	}
	if (auto *i = dynamic_cast<IndexExpr *>(e)) {
		Expr *b = cloneSimple(i->base);
		Expr *x = dynamic_cast<NumberExpr *>(i->index) || dynamic_cast<StringExpr *>(i->index) ? i->index : cloneSimple(i->index);
		if (!b || !x) return nullptr;
		auto *n = new IndexExpr(b, x);
		n->line = i->line; n->col = i->col;
		return n;
	}
	return nullptr;
}

Stmt *Parser::parseAsBinding(Expr *cond) {
	if (!(peek().type == TokenType::IDENTIFIER && peek().value == "as"))
		return nullptr;
	Token at = advance();
	Expr *src = nullptr;
	if (auto *chain = dynamic_cast<BinExpr *>(cond); chain && chain->op == TokenType::OR && chain->left && chain->right) { // `v is Num as n` (Num is a union): v is int or v is float
		Expr *l = chain->left;
		for (auto *c2 = dynamic_cast<BinExpr *>(l); c2 && c2->op == TokenType::OR && c2->left; c2 = dynamic_cast<BinExpr *>(l)) l = c2->left;
		if (auto *first = dynamic_cast<BinExpr *>(l); first && first->op == TokenType::IS) { src = first->left; cond = first; }
	}
	if (src) {
	} else if (auto *b = dynamic_cast<BinExpr *>(cond); b && b->left && b->right) {
		auto isNone = [](Expr *e) { auto *v = dynamic_cast<VarExpr *>(e); return v && v->name == "None"; };
		if (b->op == TokenType::IS && !isNone(b->right) && (dynamic_cast<VarExpr *>(b->right) || (b->right->type == ExprType::GET && static_cast<GetExpr *>(b->right)->object->type == ExprType::VAR))) // `is Shape`, `is Raylib.Image`
			src = b->left;
		else if ((b->op == TokenType::IS_NOT || b->op == TokenType::STRICT_NEQ) && isNone(b->right))
			src = b->left;
		else if (b->op == TokenType::STRICT_EQ && b->right->type == ExprType::STRING)
			if (auto *c = dynamic_cast<CallExpr *>(b->left); c && !c->callee && c->name == "typeof" && c->args.size() == 1)
				src = c->args[0];
	}
	if (!src)
		throw SyntaxError("`as` needs a type test of one value before it", at.line, at.col)
			.help("write `if v is int as n:`, `if typeof(v) === \"integer\" as n:` or `if v !== None as n:`");
	Expr *copy = cloneSimple(src);
	if (!copy)
		throw SyntaxError("`as` needs a variable, a field or an element at a name, number or string before it", at.line, at.col);
	bool isConst = false;
	CopyMode mode = CopyMode::SHALLOW;
	if (match(TokenType::CONST))
		isConst = true;
	else if (match(TokenType::AT)) {
		mode = CopyMode::REF;
		if (match(TokenType::CONST))
			isConst = true;
	} else if (match(TokenType::DOLLAR))
		mode = CopyMode::DEEP;
	consume(TokenType::IDENTIFIER, "Expected a name after `as`");
	Token nameTok = tokens[pos - 1];
	Expr *val = copy;
	if (mode == CopyMode::SHALLOW)
		if (auto *b = dynamic_cast<BinExpr *>(cond); b && b->op == TokenType::IS)
			if (auto *tv = dynamic_cast<VarExpr *>(b->right); tv && fwFromName(tv->name) != FW_NONE) { // `v is uint8 as n`: n is a plain uint8 (it raises on overflow even if v widens)
				vector<CopyMode> cm(1, CopyMode::SHALLOW);
				val = new CallExpr(tv->name, {copy}, cm);
				val->line = at.line; val->col = at.col;
			}
	if (mode != CopyMode::SHALLOW) {
		val = new OwnershipExpr(mode, copy);
		val->line = at.line; val->col = at.col;
	}
	auto *let = new LetStmt(nameTok.value, val, isConst, false, AccessLevel::PUBLIC);
	let->asNarrow = true;
	return setPos(let, nameTok);
}

static void privateTopNames(Stmt *st, std::set<string> &out) {
	if (!st)
		return;
	if (st->type == StmtType::FUNC)
		out.insert(static_cast<FuncStmt *>(st)->name);
	else if (st->type == StmtType::CLASS)
		out.insert(static_cast<ClassStmt *>(st)->name);
	else if (st->type == StmtType::LET)
		out.insert(static_cast<LetStmt *>(st)->name);
	else if (st->type == StmtType::MULTI_LET)
		for (auto &n : static_cast<MultiLetStmt *>(st)->names)
			out.insert(n);
}

Stmt *Parser::parseStmtRecovering(bool inBlock) {
	size_t start = pos;
	try {
		if (!inBlock && classDepth == 0 && peek().type == TokenType::HASHTAG && pos + 1 < tokens.size() &&
			 (tokens[pos + 1].type == TokenType::PUBLIC || tokens[pos + 1].type == TokenType::PRIVATE || tokens[pos + 1].type == TokenType::PROTECTED)) {
			// a top-level access section (a module's `#public:` / `#private:`): not a statement, it sets the access of what follows
			Token hash = advance();
			Token kind = advance();
			if (kind.type == TokenType::PROTECTED) {
				SyntaxError e("'#protected:' has no meaning at the top level of a file", hash.line, hash.col);
				e.help("a file has `#public:` and `#private:` sections (`#protected:` is for classes)");
				throw e;
			}
			if (!moduleFile) {
				SyntaxError e(string("'#") + (kind.type == TokenType::PRIVATE ? "private" : "public") + ":' sections need a '#module' file", hash.line, hash.col);
				e.help("add `#module` at the top of the file (before any code) to make it a module with a public and a private part; a plain file has no access sections");
				throw e;
			}
			consume(TokenType::COLON, "Expected ':' after access modifier tag");
			topPrivate = kind.type == TokenType::PRIVATE;
			return nullptr;
		}
		if (!inBlock && classDepth == 0 && peek().type == TokenType::HASHTAG && pos + 1 < tokens.size() && tokens[pos + 1].type == TokenType::IDENTIFIER && tokens[pos + 1].value == "constraint") {
			parseConstraintLine(); // a named constraint: not a statement
			return nullptr;
		}
		if (!inBlock && classDepth == 0 && isAliasLine(pos)) { // `define type Name[P] = ...`: not a statement (the name is replaced where it is used, see aliasDefs)
			Token d = advance();
			advance();
			Token name = advance();
			checkAliasName(name);
			int line = tokens[pos - 1].line;
			while (!isAtEnd() && peek().line == line) advance();
			if (topPrivate) privateNames.insert(name.value);
			(void)d;
			return nullptr;
		}
		Stmt *st = parseStmt();
		if (aliasOnlyImport) { // `import Number from Types`: the names were types, nothing is imported at run time
			aliasOnlyImport = false;
			return nullptr;
		}
		if (!inBlock && classDepth == 0 && topPrivate)
			privateTopNames(st, privateNames);
		return st;
	} catch (LangError &e) {
		const Token &first = tokens[start];
		// `defin function f()`: a statement that starts with a misspelt keyword
		if (first.type == TokenType::IDENTIFIER && e.line == first.line && e.helps.empty()) {
			string kw = closestMatch(first.value, keywordList());
			// only when a word follows: `retrun x`, `defin function` (not `lenght(x)` or `x = 1`)
			if (!kw.empty() && start + 1 < tokens.size() && !tokens[start + 1].value.empty() &&
				 (std::isalpha((unsigned char)tokens[start + 1].value[0]) || tokens[start + 1].value[0] == '_') &&
				 tokens[start + 1].type != TokenType::STRING && tokens[start + 1].type != TokenType::FSTRING)
{
				e.help("'" + first.value + "' is not a keyword; did you mean '" + kw + "'?");
				e.fix(first.line, first.col, first.value, kw, "write `" + kw + "`");
			}
		}
		bool sameLine = !errors.empty() && errors.back().line == e.line;
		if (!sameLine && errors.size() < 100)
			errors.push_back(e); // one error per line: the rest are usually echoes of the first
		else if (!sameLine)
			droppedErrors++;
		synchronize(inBlock, start);
		if (pos == start && !isAtEnd()) { // the statement could not even begin: drop its first token
			advance();
			synchronize(inBlock, start);
		}
		return nullptr;
	}
}

static string describe(const Token &t) {
	if (t.type == TokenType::END)
		return "end of file";
	if (t.type == TokenType::STRING)
		return "string \"" + t.value + "\"";
	return "'" + t.value + "'";
}

[[noreturn]] void Parser::error(const string &message) {
	Token t = peek();
	SyntaxError e(message, t.line, t.col);
	e.label = "found " + describe(t);
	// a reserved word where a name is wanted: say so, the word looks like a name
	if (t.type != TokenType::IDENTIFIER && t.type != TokenType::STRING && t.type != TokenType::FSTRING && !t.value.empty() && std::isalpha((unsigned char)t.value[0]) && message.rfind("Expected ", 0) == 0 &&
		(message.find("name") != string::npos || message.find("loop variable") != string::npos))
		e.help("'" + t.value + "' is a reserved word of the language and cannot be a name: choose another one, such as '" + t.value + "_'");
	if (message.rfind("'in' cannot be used on its own", 0) == 0)
		e.fix(t.line, t.col, "in", "is in", "write `is in`");
	// "Expected ':' after try": say what to write
	if (message.rfind("Expected '", 0) == 0) {
		size_t close = message.find('\'', 10);
		if (close != string::npos)
			e.help("add '" + message.substr(10, close - 10) + "' before " + describe(t));
		if (message.rfind("Expected ':'", 0) == 0 && t.value == "{")
			e.fix(t.line, t.col, "", ":", "add the missing ':'");
	}
	throw e;
}

Token Parser::consume(TokenType type, const string &message) {
		if (peek().type == type)
			return advance();
		error(message);
	}

// generics across import: `import first, Stack from "m.ymm"` names the generics of that file that this file may write type arguments for
static void probeImportedGenerics(const string &modulePath, const std::set<string> &wanted, bool all, std::set<string> &out) {
	if (modulePath.size() < 5 || modulePath.compare(modulePath.size() - 4, 4, ".ymm") != 0) return;
	std::filesystem::path fp(modulePath);
	if (fp.is_relative() && !lexSourcePath.empty()) fp = std::filesystem::path(lexSourcePath).parent_path() / fp;
	std::ifstream in(fp, std::ios::binary);
	if (!in) { in.clear(); in.open(modulePath, std::ios::binary); } // then as it is written, then an installed library: the order of StrictTc::loadModule
	if (!in) { std::string inst = installedYmmPath(modulePath); if (!inst.empty()) { in.clear(); in.open(inst, std::ios::binary); } }
	if (!in) return;
	std::stringstream ss;
	ss << in.rdbuf();
	string text = ss.str();
	static const std::regex re("define\\s+(?:cached\\s+)?(?:class|function)\\s+([A-Za-z_][A-Za-z0-9_]*)\\s*\\[");
	std::set<string> found;
	for (auto it = std::sregex_iterator(text.begin(), text.end(), re); it != std::sregex_iterator(); ++it) found.insert((*it)[1].str());
	bool hit = all;
	for (auto &n : found) hit = hit || wanted.count(n);
	if (hit) // a generic of the module is imported: its generic methods (`s.mapped[float](f)`) and the module's other generics are written with type arguments too
		out.insert(found.begin(), found.end());
}

// generics 7: `define type` lines
bool Parser::isAliasLine(size_t i) const {
	return i + 3 < tokens.size() && tokens[i].type == TokenType::DEFINE && tokens[i + 1].type == TokenType::IDENTIFIER && tokens[i + 1].value == "type" && tokens[i + 2].type == TokenType::IDENTIFIER &&
			 (tokens[i + 3].type == TokenType::ASSIGN || tokens[i + 3].type == TokenType::LBRACKET);
}
void Parser::collectAliases(const vector<Token> &toks, const string &module, const std::set<string> *wanted, bool all, const string &prefix) {
	int brace = 0;
	bool priv = false;
	for (size_t i = 0; i + 3 < toks.size(); i++) {
		if (toks[i].type == TokenType::LBRACE) brace++;
		else if (toks[i].type == TokenType::RBRACE) brace--;
		else if (brace == 0 && toks[i].type == TokenType::HASHTAG && (toks[i + 1].type == TokenType::PRIVATE || toks[i + 1].type == TokenType::PUBLIC)) priv = toks[i + 1].type == TokenType::PRIVATE;
		if (brace != 0 || toks[i].type != TokenType::DEFINE) continue;
		if (!(toks[i + 1].type == TokenType::IDENTIFIER && toks[i + 1].value == "type" && toks[i + 2].type == TokenType::IDENTIFIER && (toks[i + 3].type == TokenType::ASSIGN || toks[i + 3].type == TokenType::LBRACKET))) continue;
		AliasDef d;
		const string name = toks[i + 2].value;
		size_t k = i + 3;
		if (toks[k].type == TokenType::LBRACKET) {
			k++;
			while (k < toks.size() && toks[k].type != TokenType::RBRACKET) {
				if (toks[k].type == TokenType::IDENTIFIER) d.params.push_back(toks[k].value);
				k++;
			}
			k++;
		}
		if (k >= toks.size() || toks[k].type != TokenType::ASSIGN) continue;
		int line = toks[k].line;
		for (k++; k < toks.size() && toks[k].type != TokenType::END && toks[k].line == line; k++) d.body.push_back(toks[k]);
		d.module = module;
		d.priv = priv;
		d.line = toks[i + 2].line;
		d.col = toks[i + 2].col;
		if (!module.empty()) {
			if (!all && !(wanted && wanted->count(name))) continue;
			if (priv) { privateAliases[name] = module; continue; }
			aliasDefs.emplace(prefix.empty() ? name : prefix + "." + name, d);
		} else
			aliasDefs.emplace(name, d); // the first definition wins; a second one is an error where it is read (checkAliasName)
	}
}
void Parser::checkAliasName(const Token &name) {
	bool builtin = false;
	try { typeNameToValueType(name.value, name); builtin = true; } catch (SyntaxError &) {}
	if (builtin || classNames.count(name.value) || genericNames.count(name.value) || name.value == "json" || name.value == "pair")
		throw SyntaxError("the type name '" + name.value + "' is already a type or a class", name.line, name.col).help("pick another name");
	auto it = aliasDefs.find(name.value);
	if (it != aliasDefs.end() && (it->second.line != name.line || it->second.col != name.col || !it->second.module.empty()))
		throw SyntaxError("the type name '" + name.value + "' is defined twice", name.line, name.col).help("give the second one another name");
	if (constraintDefs.count(name.value) && !constraintOnly.count(name.value))
		throw SyntaxError("the type name '" + name.value + "' is already a `#constraint`", name.line, name.col).help("pick another name");
}
std::shared_ptr<TypeSpec> Parser::parseAliasBody(const AliasDef &d, const string &key, const std::map<string, std::shared_ptr<TypeSpec>> &args, bool asBound) {
	vector<Token> toks = d.body;
	toks.push_back(Token{TokenType::END, "", d.line, d.col, {}});
	Parser p(toks);
	p.classNames = classNames;
	p.genericNames = genericNames;
	p.constraintDefs = constraintDefs;
	p.constraintOnly = constraintOnly;
	p.aliasDefs = aliasDefs;
	p.modNames = modNames;
	p.strictFile = strictFile;
	p.anyClassType = anyClassType;
	p.aliasStack = aliasStack;
	p.aliasStack.push_back(key);
	p.asubst = args;
	auto r = asBound ? p.parseTypeBound() : p.parseTypeSpec(false, true);
	if (!p.isAtEnd()) throw SyntaxError("the right side of the type name '" + key + "' is not a type: found " + describe(p.peek()), d.line, d.col);
	return r;
}
std::shared_ptr<TypeSpec> Parser::expandAlias(const string &key, const Token &at) {
	const AliasDef &d = aliasDefs.at(key);
	if (std::find(aliasStack.begin(), aliasStack.end(), key) != aliasStack.end()) {
		string chain;
		for (auto &n : aliasStack) chain += n + " -> ";
		throw SyntaxError("the type name '" + key + "' is defined by itself (" + chain + key + ")", at.line, at.col)
			.help("a type name cannot use itself, directly or through other names: this version has no recursive types");
	}
	std::map<string, std::shared_ptr<TypeSpec>> args;
	if (!d.params.empty()) {
		if (peek().type != TokenType::LBRACKET) throw SyntaxError("the type name '" + key + "' takes " + std::to_string(d.params.size()) + " type argument(s): write " + key + "[" + d.params[0] + "...]", at.line, at.col);
		advance();
		auto given = parseTypeArgs();
		if (given.size() != d.params.size()) throw SyntaxError("the type name '" + key + "' takes " + std::to_string(d.params.size()) + " type argument(s), got " + std::to_string(given.size()), at.line, at.col);
		for (size_t i = 0; i < given.size(); i++) args[d.params[i]] = given[i];
	}
	if (constraintOnly.count(key))
		throw SyntaxError("'" + key + "' names a constraint, not a type: it can only be used as `[T: " + key + "]`", at.line, at.col)
			.help("a type name whose right side uses `has`, `not` or `and` limits a type parameter; to declare a variable, write the type itself");
	return parseAliasBody(d, key, args, false);
}
Parser::Parser(vector<Token> &t) : tokens(t) {
	for (const char *n : {"Channel", "Atomic", "Mutex", "RwLock"}) // built-in generic constructors: `Channel[int](4)` (the element type travels as a marker string, see concTypeMarker)
		genericNames.insert(n);
	for (size_t i = 0; i + 1 < tokens.size(); i++) // `import "file.ymm"` (the namespace form): `m.first[int](xs)` writes type arguments for any generic of the module
		if (tokens[i].type == TokenType::IMPORT && tokens[i + 1].type == TokenType::STRING && (i + 2 >= tokens.size() || tokens[i + 2].type != TokenType::FROM))
			probeImportedGenerics(tokens[i + 1].value, {}, true, genericNames);
	for (size_t i = 0; i + 3 < tokens.size(); i++) // `import a, b from "file.ymm"` / `import * from "file.ymm"`
		if (tokens[i].type == TokenType::IMPORT) {
			size_t k = i + 1;
			std::set<string> names;
			bool all = false;
			while (k < tokens.size() && (tokens[k].type == TokenType::IDENTIFIER || tokens[k].type == TokenType::STAR || tokens[k].type == TokenType::COMMA)) {
				if (tokens[k].type == TokenType::STAR) all = true;
				else if (tokens[k].type == TokenType::IDENTIFIER) names.insert(tokens[k].value);
				k++;
			}
			if (k + 1 < tokens.size() && tokens[k].type == TokenType::FROM && tokens[k + 1].type == TokenType::STRING && (all || !names.empty()))
				probeImportedGenerics(tokens[k + 1].value, names, all, genericNames);
		}
	for (size_t i = 0; i + 1 < tokens.size(); i++)
		if (tokens[i].type == TokenType::CLASS && tokens[i + 1].type == TokenType::IDENTIFIER)
			classNames.insert(tokens[i + 1].value), gUserDeclared.insert(tokens[i + 1].value);
	for (size_t i = 0; i + 3 < tokens.size(); i++) // `define class X[` / `define [cached] function f[`
		if (tokens[i].type == TokenType::DEFINE) {
			size_t k = i + 1;
			if (tokens[k].type == TokenType::CACHED) k++;
			if ((tokens[k].type == TokenType::CLASS || tokens[k].type == TokenType::FUNCTION) && k + 2 < tokens.size() && tokens[k + 1].type == TokenType::IDENTIFIER && tokens[k + 2].type == TokenType::LBRACKET)
				genericNames.insert(tokens[k + 1].value);
		}
	collectAliases(tokens, "", nullptr, true, "");
	for (size_t i = 0; i + 1 < tokens.size(); i++) // `import "file.ymm"` / `import a, B from "file.ymm"`: the type names of that file
		if (tokens[i].type == TokenType::IMPORT) {
			size_t k = i + 1;
			std::set<string> names;
			bool all = false;
			while (k < tokens.size() && (tokens[k].type == TokenType::IDENTIFIER || tokens[k].type == TokenType::STAR || tokens[k].type == TokenType::COMMA)) {
				if (tokens[k].type == TokenType::STAR) all = true;
				else if (tokens[k].type == TokenType::IDENTIFIER) names.insert(tokens[k].value);
				k++;
			}
			static thread_local int depth = 0;
			if (depth > 4) continue;
			string mod;
			bool ns = false;
			if (k + 1 < tokens.size() && tokens[k].type == TokenType::FROM && tokens[k + 1].type == TokenType::STRING && (all || !names.empty())) mod = tokens[k + 1].value;
			else if (k < tokens.size() && tokens[k].type == TokenType::STRING && k == i + 1 && (k + 1 >= tokens.size() || tokens[k + 1].type != TokenType::FROM)) mod = tokens[k].value, ns = true;
			if (mod.size() < 5 || mod.compare(mod.size() - 4, 4, ".ymm") != 0) continue;
			std::filesystem::path fp(mod);
			if (fp.is_relative() && !lexSourcePath.empty()) fp = std::filesystem::path(lexSourcePath).parent_path() / fp;
			std::ifstream in(fp, std::ios::binary);
			if (!in) { in.clear(); in.open(mod, std::ios::binary); }
			if (!in) { std::string inst = installedYmmPath(mod); if (!inst.empty()) { in.clear(); in.open(inst, std::ios::binary); } }
			if (!in) continue;
			std::stringstream ss;
			ss << in.rdbuf();
			if (ss.str().find("define type") == string::npos && ss.str().find("define\ttype") == string::npos) continue;
			vector<Token> mt;
			try {
				std::unordered_map<std::string, std::string> noMacros;
				static const std::regex pragma("(^|\n)(?:\xEF\xBB\xBF)?[ \t]*#(mode|module)[^\n]*"); // the pragma lines are blanked before lexing, as scanPragma does
				mt = tokenize(std::regex_replace(ss.str(), pragma, "$1"), noMacros);
			} catch (LangError &) { continue; }
			size_t sl = mod.find_last_of("/\\");
			string base = sl == string::npos ? mod : mod.substr(sl + 1);
			depth++;
			try { collectAliases(mt, base.substr(0, base.size() - 4), ns ? nullptr : &names, ns || all, ns ? base.substr(0, base.size() - 4) : ""); } catch (...) { depth--; throw; }
			depth--;
		}
	for (int pass = 0; pass < 2; pass++) // the right side is a constraint (`has`, `not`, `and`): parsed now, so `[T: Name]` finds it
		for (auto &kv : aliasDefs) {
			bool cons = false;
			const auto &b = kv.second.body;
			int depthP = 0;
			for (size_t j = 0; j < b.size(); j++) {
				if (b[j].type == TokenType::LBRACKET || b[j].type == TokenType::LPAREN) depthP++;
				else if (b[j].type == TokenType::RBRACKET || b[j].type == TokenType::RPAREN) depthP--;
				else if (depthP == 0 && (b[j].type == TokenType::NOT || b[j].type == TokenType::AND)) cons = true;
			}
			if (!b.empty() && b[0].type == TokenType::IDENTIFIER && ((b[0].value == "has" && b.size() > 1 && b[1].type == TokenType::IDENTIFIER) || (b.size() == 1 && constraintDefs.count(b[0].value)))) cons = true;
			if (!cons || !kv.second.params.empty() || constraintDefs.count(kv.first)) continue;
			try {
				auto c = parseAliasBody(kv.second, kv.first, {}, true);
				if (c) { constraintDefs[kv.first] = c; constraintOnly.insert(kv.first); }
			} catch (LangError &) {}
		}
	for (size_t i = 0; i + 3 < tokens.size(); i++) // `#constraint Num = has __plus__`: found first, so a generic written above it can use the name
		if (tokens[i].type == TokenType::HASHTAG && tokens[i + 1].type == TokenType::IDENTIFIER && tokens[i + 1].value == "constraint" && tokens[i + 2].type == TokenType::IDENTIFIER && tokens[i + 3].type == TokenType::ASSIGN) {
			size_t save = pos;
			pos = i + 4;
			try { constraintDefs[tokens[i + 2].value] = parseConstraintBody(); } catch (LangError &) {}
			pos = save;
		}
}

vector<std::shared_ptr<TypeSpec>> Parser::parseTypeArgs() {
	vector<std::shared_ptr<TypeSpec>> r;
	do {
		r.push_back(parseTypeSpec(false, true));
	} while (match(TokenType::COMMA));
	consume(TokenType::RBRACKET, "Expected ']' after the type arguments");
	return r;
}
std::shared_ptr<GenericSrc> Parser::captureGeneric(size_t from) {
	auto g = std::make_shared<GenericSrc>();
	g->tokens.assign(tokens.begin() + from, tokens.begin() + pos);
	g->tokens.push_back(tokens.back()); // the END token
	g->classNames = classNames;
	g->genericNames = genericNames;
	g->constraintDefs = constraintDefs;
	g->aliasDefs = aliasDefs;
	g->constraintOnly = constraintOnly;
	return g;
}
Stmt *Parser::instantiate(const GenericSrc &src, const std::map<string, std::shared_ptr<TypeSpec>> &bound, const string &name) {
	vector<Token> toks = src.tokens;
	Parser p(toks);
	p.classNames = src.classNames;
	p.genericNames = src.genericNames;
	p.constraintDefs = src.constraintDefs;
	p.aliasDefs = src.aliasDefs;
	p.constraintOnly = src.constraintOnly;
	p.tsubst = bound;
	p.instName = name;
	p.checkFallOff = false;
	return p.parseStmt();
}

bool Parser::isAtEnd() { return peek().type == TokenType::END; }

Token &Parser::peek() { return tokens[pos]; }

Token &Parser::advance() { return tokens[pos++]; }

bool Parser::match(TokenType t) {
		if (peek().type == t) {
			advance();
			return true;
		}
		return false;
	}

struct ParseNestGuard {
	int &d;
	ParseNestGuard(int &depth, const Token &at) : d(depth) {
		if (++d > 1000) {
			d--;
			throw SyntaxError("Nesting is too deep (more than 1000 levels)", at.line, at.col);
		}
	}
	~ParseNestGuard() { d--; }
};

Expr *Parser::parseExpr(bool inVector) {
		ParseNestGuard g(nestDepth, peek());
		struct Restore {
			bool &flag, old;
			~Restore() { flag = old; }
		} gt{allowGT, allowGT};
		allowGT = !inVector; // brackets inside the element (`<xs[a > b], f(c > d)>`) parse an expression of their own
		Expr *e = parseTernary();
		int chain = 0; // a long a+b+c... chain is a deep left spine that later passes recurse through
		for (Expr *c = e; c && c->type == ExprType::BINARY; c = static_cast<BinExpr *>(c)->left)
			if (++chain > 4000)
				throw SyntaxError("Expression is too long (more than 4000 chained operators)", peek().line, peek().col);
		return e;
	}

Expr *Parser::parseTernary() {
		Expr *expr = parseRange();
		if (peek().type == TokenType::IF) {
			size_t current = pos + 1;
			int openParens = 0;
			bool hasElse = false;
			while (current < tokens.size()) {
				TokenType t = tokens[current].type;
				if (t == TokenType::LPAREN || t == TokenType::LBRACE ||
					 t == TokenType::LBRACKET)
					openParens++;
				if (t == TokenType::RPAREN || t == TokenType::RBRACE ||
					 t == TokenType::RBRACKET)
					openParens--;
				if (openParens < 0) // the bracket that holds this `if` (a comprehension filter) ends here: an `else` after it is not ours
					break;
				if (openParens == 0 && t == TokenType::ELSE) {
					hasElse = true;
					break;
				}
				if (openParens == 0 &&
					 (t == TokenType::THEN || t == TokenType::DO ||
						 t == TokenType::COLON || t == TokenType::RBRACE ||
						 t == TokenType::END)) {
					break;
				}
				current++;
			}
			if (!hasElse)
				return expr;
			advance();
			Token opToken = tokens[pos - 1];
			ParseNestGuard g(nestDepth, opToken); // `a if c else b if d else ...` recurses; brackets are counted by parseExpr
			Expr *condition = parseTernary();
			consume(TokenType::ELSE, "Expected 'else' in ternary operator");
			Expr *falseBranch = parseTernary();
			return setPos(new TernaryExpr(condition, expr, falseBranch), opToken);
		}
		return expr;
	}

Expr *Parser::parseRange() {
		Token startTok = peek();
		Expr *start = nullptr;
		bool startImplied = false;
		if (peek().type == TokenType::DOT_DOT ||
			 peek().type == TokenType::DOT_DOT_DOT) {
			start = new NumberExpr(0, false);
			startImplied = true;
		} else {
			size_t startPos = pos;
			start = parseOr();
			auto *cmp = dynamic_cast<BinExpr *>(start);
			if (cmp && (cmp->op == TokenType::IS_IN || cmp->op == TokenType::IS_NOT_IN) &&
				 tokens[startPos].type != TokenType::LPAREN &&
				 (peek().type == TokenType::DOT_DOT || peek().type == TokenType::DOT_DOT_DOT))
				error("A range after 'is in' needs parentheses: write 'x is in (a..b)', since '..' binds looser than 'is in'");
		}
		if (peek().type == TokenType::DOT_DOT ||
			 peek().type == TokenType::DOT_DOT_DOT) {
			Token opToken = advance();
			bool inclusive = (opToken.type == TokenType::DOT_DOT_DOT);
			Expr *end = parseOr();
			Expr *step = nullptr;
			if (peek().type == TokenType::DOT_DOT ||
				 peek().type == TokenType::DOT_DOT_DOT) {
				advance();
				step = parseOr();
			}
			return setPos(new RangeExpr(start, end, step, true, inclusive), startTok);
		}
		if (startImplied)
			error("Unexpected range operator without end value");
		return start;
	}

// `let self.a, self.b = 1, 2` is one `let` per field; a statement of any other kind stays as it is
static void pushStmt(vector<Stmt *> &body, Stmt *st, bool classLevel) {
	auto *ml = st && st->type == StmtType::MULTI_LET ? static_cast<MultiLetStmt *>(st) : nullptr;
	if (!ml || (!classLevel && std::none_of(ml->names.begin(), ml->names.end(), [](const string &n) { return n.find('.') != string::npos; }))) {
		body.push_back(st);
		return;
	}
	if (ml->unpack)
		throw SyntaxError("One value cannot be unpacked into fields", ml->line, ml->col).help("unpack into plain names first (`let a, b = pair`), then set the fields");
	for (size_t i = 0; i < ml->names.size(); i++) {
		auto *let = new LetStmt(ml->names[i], ml->values[i], ml->isConsts[i], ml->isLocked, ml->accesses[i]);
		let->spec = ml->specs[i];
		let->accessExplicit = ml->accesses[i] != AccessLevel::PUBLIC;
		let->eqLine = ml->eqLine;
		let->eqCol = ml->eqCol;
		let->line = ml->line;
		let->col = ml->col;
		body.push_back(let);
	}
}

vector<Stmt *> Parser::parseBlock() {
		ParseNestGuard g(nestDepth, peek());
		vector<Stmt *> body;
		scopeDepth++;
		if (match(TokenType::LBRACE)) {
			Token open = tokens[pos - 1];
			while (!isAtEnd() && peek().type != TokenType::RBRACE) {
				if (Stmt *st = parseStmtRecovering(true))
					pushStmt(body, st, false);
			}
			if (peek().type != TokenType::RBRACE) {
				SyntaxError e("Expected '}' to close block", peek().line, peek().col);
				e.label = "found " + describe(peek());
				e.note("the block was opened at line " + std::to_string(open.line) + ", column " + std::to_string(open.col));
				throw e;
			}
			advance();
			scopeDepth--;
			return body;
		}
		pushStmt(body, parseStmt(), false);
		scopeDepth--;
		return body;
	}

// `let g = mod`, `let g = @mod`, `g = mod`: the only alias of an imported module is `let const d = @mod` (owner ruling 2026-12-15)
void Parser::checkModuleAlias(Expr *val, bool constAlias) {
	if (!val || modNames.empty())
		return;
	bool ref = false;
	if (val->type == ExprType::OWNERSHIP) {
		auto *o = static_cast<OwnershipExpr *>(val);
		ref = o->mode == CopyMode::REF;
		val = o->expr;
	}
	if (!val || val->type != ExprType::VAR || !modNames.count(static_cast<VarExpr *>(val)->name))
		return;
	if (ref && constAlias)
		return;
	throw SyntaxError("'" + static_cast<VarExpr *>(val)->name + "' is an imported module: it cannot be copied, assigned or passed as a value", val->line, val->col)
		.help("the only alias of a module is `let const alias = @" + static_cast<VarExpr *>(val)->name + "`");
}

Expr *Parser::parseOr() {
		Expr *left = parseXor();
		while (peek().type == TokenType::OR || peek().type == TokenType::NOR) {
			Token opToken = advance();
			Expr *right = parseXor();
			left = setPos(new BinExpr(left, right, opToken.type), opToken);
			static_cast<BinExpr *>(left)->bar = opToken.value == "|";
		}
		return left;
	}

Expr *Parser::parseXor() {
		Expr *left = parseAnd();
		while (peek().type == TokenType::XOR || peek().type == TokenType::NXOR) {
			Token opToken = advance();
			Expr *right = parseAnd();
			left = setPos(new BinExpr(left, right, opToken.type), opToken);
			static_cast<BinExpr *>(left)->bar = opToken.value == "^";
		}
		return left;
	}

Expr *Parser::parseAnd() {
		Expr *left = parseBitwiseOr();
		while (peek().type == TokenType::AND || peek().type == TokenType::NAND) {
			Token opToken = advance();
			Expr *right = parseBitwiseOr();
			left = setPos(new BinExpr(left, right, opToken.type), opToken);
			static_cast<BinExpr *>(left)->bar = opToken.value == "&";
		}
		return left;
	}

Expr *Parser::parseBitwiseOr() {
		Expr *left = parseBitwiseXor();
		while (peek().type == TokenType::BITWISE_OR) {
			Token opToken = advance();
			Expr *right = parseBitwiseXor();
			left = setPos(new BinExpr(left, right, opToken.type), opToken);
		}
		return left;
	}

Expr *Parser::parseBitwiseXor() {
		Expr *left = parseBitwiseAnd();
		while (peek().type == TokenType::BITWISE_XOR) {
			Token opToken = advance();
			Expr *right = parseBitwiseAnd();
			left = setPos(new BinExpr(left, right, opToken.type), opToken);
		}
		return left;
	}

Expr *Parser::parseBitwiseAnd() {
		Expr *left = parseCompare();
		while (peek().type == TokenType::BITWISE_AND) {
			Token opToken = advance();
			Expr *right = parseCompare();
			left = setPos(new BinExpr(left, right, opToken.type), opToken);
		}
		return left;
	}

Expr *Parser::parseCompare() {
		Expr *left = parseShift();
		while (peek().type == TokenType::GT || peek().type == TokenType::LT ||
				 peek().type == TokenType::GTE || peek().type == TokenType::LTE ||
				 peek().type == TokenType::EQ || peek().type == TokenType::NEQ ||
				 peek().type == TokenType::STRICT_EQ ||
				 peek().type == TokenType::STRICT_NEQ ||
				 peek().type == TokenType::IS) {
			if (!allowGT && peek().type == TokenType::GT)
				break;
			Token opToken = peek();
			TokenType op;
			if (match(TokenType::IS)) {
				opToken = tokens[pos - 1];
				if (match(TokenType::NOT)) {
					if (match(TokenType::IN))
						op = TokenType::IS_NOT_IN;
					else
						op = TokenType::IS_NOT;
				} else if (match(TokenType::IN))
					op = TokenType::IS_IN;
				else
					op = TokenType::IS;
			} else {
				opToken = advance();
				op = opToken.type;
			}
			Expr *right;
			if ((op == TokenType::IS || op == TokenType::IS_NOT) && peek().type == TokenType::IDENTIFIER && aliasDefs.count(peek().value) && !tvars.count(peek().value)) { // generics 7: `x is Num` tests each member of the named type: `x is int or x is float`
				Token nameTok = advance();
				auto spec = expandAlias(nameTok.value, nameTok);
				vector<std::shared_ptr<TypeSpec>> members;
				if (!spec->alts.empty() && !spec->isJson) members = spec->alts; else members.push_back(spec);
				vector<Expr *> tests;
				for (size_t mi = 0; mi < members.size(); mi++) {
					auto &m = members[mi];
					Expr *subject = mi == 0 ? left : cloneSimple(left);
					if (!subject) throw SyntaxError("`is " + nameTok.value + "` on this value needs a variable, a field or an element", nameTok.line, nameTok.col).help("keep the value in a variable first: `let v = ...` then `v is " + nameTok.value + "`");
					string nm = m->base == ValueType::INSTANCE ? m->className : m->str();
					if (nm.size() > 2 && nm.compare(nm.size() - 2, 2, "()") == 0) nm.resize(nm.size() - 2);
					bool coll = m->base == ValueType::LIST || m->base == ValueType::SET || m->base == ValueType::DICT || m->base == ValueType::TUPLE || m->base == ValueType::VECTOR;
					if (coll) nm = m->base == ValueType::LIST ? "list" : m->base == ValueType::SET ? "set" : m->base == ValueType::DICT ? "dict" : m->base == ValueType::TUPLE ? "tuple" : "vector";
					auto *v = new VarExpr(nm);
					if (coll && !m->args.empty()) v->isSpec = m;
					setPos(v, nameTok);
					tests.push_back(setPos(new BinExpr(subject, v, op == TokenType::IS ? TokenType::IS : TokenType::IS_NOT), opToken));
				}
				Expr *all = tests[0];
				for (size_t ti = 1; ti < tests.size(); ti++) all = setPos(new BinExpr(all, tests[ti], op == TokenType::IS ? TokenType::OR : TokenType::AND), opToken);
				left = all;
				continue;
			}
			if ((op == TokenType::IS || op == TokenType::IS_NOT) && peek().type == TokenType::IDENTIFIER && pos + 1 < tokens.size() && tokens[pos + 1].type == TokenType::LBRACKET &&
				 (peek().value == "list" || peek().value == "dict" || peek().value == "set" || peek().value == "tuple" || peek().value == "vector")) { // generics 6: `x is list[int]`
				Token nameTok = peek();
				singleAlt = true;
				auto spec = parseTypeSpec(false);
				auto *v = new VarExpr(nameTok.value);
				v->isSpec = spec;
				right = setPos(v, nameTok);
			} else
				right = parseShift();
			// ruling 9 (2026-12-14): `x is int()` is the type check `x is int` (every backend sees the same tree)
			if ((op == TokenType::IS || op == TokenType::IS_NOT) && right->type == ExprType::CALL) {
				auto *rc = static_cast<CallExpr *>(right);
				if (!rc->callee && rc->args.empty() && isTypeNameWord(rc->name))
					right = setPos(new VarExpr(rc->name), opToken);
			}
			left = setPos(new BinExpr(left, right, op), opToken);
		}
		if (peek().type == TokenType::IN)
			error("'in' cannot be used on its own; write 'is in' to test membership (and 'is not in' for the opposite)");
		return left;
	}

Expr *Parser::parseShift() {
		Expr *left = parseAdd();
		while (peek().type == TokenType::BITWISE_SHL || peek().type == TokenType::BITWISE_SHR) {
			Token opToken = advance();
			Expr *right = parseAdd();
			left = setPos(new BinExpr(left, right, opToken.type), opToken);
		}
		return left;
	}

Expr *Parser::parseAdd() {
		Expr *left = parseMul();
		while (peek().type == TokenType::PLUS ||
				 peek().type == TokenType::MINUS) {
			Token opToken = advance();
			Expr *right = parseMul();
			left = setPos(new BinExpr(left, right, opToken.type), opToken);
		}
		return left;
	}

Expr *Parser::parseMul() {
		Expr *left = parsePower();
		while (peek().type == TokenType::STAR ||
				 peek().type == TokenType::SLASH ||
				 peek().type == TokenType::FLOOR_DIV ||
				 peek().type == TokenType::MOD) {
			Token opToken = advance();
			Expr *right = parsePower();
			left = setPos(new BinExpr(left, right, opToken.type), opToken);
		}
		return left;
	}

Expr *Parser::parsePower() {
		Expr *left = parseUnary();
		if (match(TokenType::POW)) {
			Token opToken = tokens[pos - 1];
			ParseNestGuard g(nestDepth, opToken);
			Expr *right = parsePower();
			return setPos(new BinExpr(left, right, TokenType::POW), opToken);
		}
		return left;
	}

static size_t fwSuffixAt(const string &v) { // where the fixed-width suffix of a number token starts (npos: none)
	if (v.empty() || !isdigit((unsigned char)v.back()))
		return string::npos;
	size_t j = v.size();
	while (j > 0 && isdigit((unsigned char)v[j - 1]))
		j--;
	if (j == 0 || j == v.size() || (v[j - 1] != 'i' && v[j - 1] != 'u' && v[j - 1] != 'f'))
		return string::npos;
	if (v.find_first_of("xXbBoO") == 1 && v[j - 1] == 'f' && v[0] == '0')
		return string::npos; // `0x1f32` is a hex number
	return j - 1;
}
bool Parser::hasFwSuffix(const string &v) { return fwSuffixAt(v) != string::npos; }
// `255u8`, `-3i16`, `1.5f32`: the value is checked here, so a literal that does not fit is a compile-time error
Expr *Parser::fixedLiteral(const string &text, const Token &tok) {
	size_t at = fwSuffixAt(text);
	string digits = text.substr(0, at), suffix = text.substr(at);
	uint8_t k = fwFromName(suffix[0] == 'i' ? "int" + suffix.substr(1) : suffix[0] == 'u' ? "uint" + suffix.substr(1) : "float" + suffix.substr(1));
	if (fwIsFloat(k)) {
		double d = std::strtod(digits.c_str(), nullptr);
		if (std::isinf(d) || (k == FW_F32 && std::fabs(d) > 3.4028234663852886e38))
			throw SyntaxError("float literal '" + text + "' is out of range for " + fwName(k), tok.line, tok.col).help("the largest " + string(fwName(k)) + " is about " + (k == FW_F32 ? "3.4e38" : "1.8e308"));
		auto *n = new NumberExpr(d, true, digits);
		n->fw = k;
		return setPos(n, tok);
	}
	if (digits.find_first_of(".eE") != string::npos)
		throw SyntaxError("integer suffix '" + suffix + "' on the float literal '" + digits + "'", tok.line, tok.col).help("an integer suffix goes on a whole number");
	bool neg = digits[0] == '-';
	string mag = neg ? digits.substr(1) : digits;
	size_t nz = mag.find_first_not_of('0');
	mag = nz == string::npos ? "0" : mag.substr(nz);
	y_i128 v = 0;
	bool big = mag.size() > 38;
	for (size_t i = 0; !big && i < mag.size(); i++)
		v = v * 10 + (mag[i] - '0');
	if (neg)
		v = -v;
	if (big || !fwFits(k, v))
		throw SyntaxError("integer literal '" + text + "' does not fit " + fwRangeText(k), tok.line, tok.col).help("use a wider type, or a plain int literal");
	auto *n = new NumberExpr((double)v, false, fwI128ToString(v));
	n->fw = k;
	return setPos(n, tok);
}

Expr *Parser::parseUnary() {
		std::optional<ParseNestGuard> nest; // a prefix operator recurses: `- - - x`, `not not x`
		switch (peek().type) {
		case TokenType::MINUS: case TokenType::DOLLAR: case TokenType::NOT: case TokenType::BITWISE_NOT: case TokenType::PLUS_PLUS: case TokenType::MINUS_MINUS:
			nest.emplace(nestDepth, peek());
			break;
		default:
			break;
		}
		if (match(TokenType::MINUS)) {
			Token opToken = tokens[pos - 1];
			if (peek().type == TokenType::NUMBER && hasFwSuffix(peek().value) && !(pos + 1 < tokens.size() && tokens[pos + 1].type == TokenType::POW)) {
				advance(); // `-128i8`: the sign belongs to the literal (128i8 alone does not fit), but `-2u8 ** 2` stays -(2u8 ** 2)
				return fixedLiteral("-" + tokens[pos - 1].value, tokens[pos - 1]);
			}
			Expr *right = parsePower();
			auto *neg = new BinExpr(setPos(new NumberExpr(0, false), opToken), right, TokenType::MINUS);
			neg->unary = true;
			return setPos(neg, opToken);
		}
		if (match(TokenType::AT)) {
			Token opToken = tokens[pos - 1];
			Expr *target = parsePrimary();
			if (!dynamic_cast<VarExpr *>(target) &&
				 !dynamic_cast<IndexExpr *>(target) &&
				 !dynamic_cast<GetExpr *>(target)) {
				throw OwnershipError("Cannot take reference of non-lvalue (only variables, list/dict elements and properties can be referenced)",
					opToken.line, opToken.col);
			}
			return setPos(new OwnershipExpr(CopyMode::REF, target), opToken);
		}
		if (match(TokenType::DOLLAR)) {
			Token opToken = tokens[pos - 1];
			return setPos(new OwnershipExpr(CopyMode::DEEP, parseUnary()),
				opToken);
		}
		if (match(TokenType::NOT)) {
			Token opToken = tokens[pos - 1];
			if (peek().type == TokenType::IN)
				error("'not in' is not an operator; write 'is not in' to test that something is missing");
			Expr *right = parseUnary();
			return setPos(new BinExpr(nullptr, right, TokenType::NOT), opToken);
		}
		if (match(TokenType::BITWISE_NOT)) {
			Token opToken = tokens[pos - 1];
			Expr *right = parseUnary();
			return setPos(new BinExpr(nullptr, right, TokenType::BITWISE_NOT), opToken);
		}
		if (match(TokenType::PLUS_PLUS)) {
			Token opToken = tokens[pos - 1];
			Expr *right = parseUnary();
			return setPos(new IncDecExpr(right, true, true), opToken);
		}
		if (match(TokenType::MINUS_MINUS)) {
			Token opToken = tokens[pos - 1];
			Expr *right = parseUnary();
			return setPos(new IncDecExpr(right, false, true), opToken);
		}
		return parsePrimary();
	}

Expr *Parser::parseFString() {
		Token t = tokens[pos - 1];
		const string &raw = t.value;
		auto posAt = [&](size_t idx) -> std::pair<int, int> {
			if (idx < t.map.size())
				return t.map[idx];
			return {t.line, t.col};
		};
		// the text of a field is parsed by this parser on its own tokens, so it knows the generics, classes and type parameters of the file
		auto onTokens = [&](vector<Token> &toks, size_t at, auto &&run) {
			struct Swap {
				Parser &p;
				vector<Token> &other;
				size_t old;
				~Swap() { p.tokens.swap(other); p.pos = old; }
			} back{*this, toks, pos};
			tokens.swap(toks);
			pos = at;
			run();
		};
		vector<Expr *> parts;
		string buffer;
		size_t n = raw.size();
		for (size_t i = 0; i < n; i++) {
			char ch = raw[i];
			if (ch == '{' && i + 1 < n && raw[i + 1] == '{') { // {{ is a literal brace
				buffer += '{';
				i++;
				continue;
			}
			if (ch == '}') {
				if (i + 1 < n && raw[i + 1] == '}') {
					buffer += '}';
					i++;
					continue;
				}
				auto pp = posAt(i);
				throw SyntaxError("Single '}' in f-string; write '}}' for a literal brace", pp.first, pp.second);
			}
			if (ch != '{') {
				buffer += ch;
				continue;
			}
			if (!buffer.empty()) {
				parts.push_back(setPos(new StringExpr(buffer), t));
				buffer.clear();
			}
			auto open = posAt(i);
			size_t start = i + 1, j = start;
			int depth = 1;
			long specAt = -1; // top-level ':' that starts the format spec
			while (j < n) {
				char cj = raw[j];
				if (cj == '"' || cj == '\'') { // a string literal inside the expression
					size_t k = j + 1;
					while (k < n && raw[k] != cj) {
						if (raw[k] == '\\' && k + 1 < n)
							k++;
						k++;
					}
					j = k + 1;
					continue;
				}
				if (cj == '~' && specAt < 0) { // (in a format spec '~' is an ordinary fill character)
					auto pp = posAt(j);
					throw SyntaxError("'~' starts a comment and cannot be used inside an f-string field", pp.first, pp.second);
				}
				if (cj == '(' || cj == '[' || cj == '{')
					depth++;
				else if (cj == ')' || cj == ']' || cj == '}') {
					depth--;
					if (depth == 0)
						break;
				} else if (cj == ':' && depth == 1 && specAt < 0)
					specAt = (long)j;
				j++;
			}
			if (j >= n)
				throw SyntaxError("Unterminated '{' in f-string (a literal brace is written '{{')", open.first, open.second);
			size_t exprEnd = specAt >= 0 ? (size_t)specAt : j;
			string code = raw.substr(start, exprEnd - start);
			string spec = specAt >= 0 ? raw.substr(specAt + 1, j - specAt - 1) : "";
			if (code.find_first_not_of(" \t\r\n") == string::npos)
				throw SyntaxError("Empty expression in f-string; put a value inside '{}' or write '{{}}' for literal braces", open.first, open.second);
			size_t lexBefore = lexErrors.size();
			std::unordered_map<std::string, std::string> noMacros; // -D names do not apply inside f-strings or type text
			auto subTokens = tokenize(code, noMacros);
			auto base = posAt(start);
			for (size_t k = lexBefore; k < lexErrors.size(); k++) { // lexer errors inside the expression too
				bool firstLine = lexErrors[k].line == 1;
				lexErrors[k].line = base.first + lexErrors[k].line - 1;
				if (firstLine)
					lexErrors[k].col += base.second - 1;
			}
			for (auto &tk : subTokens) { // report positions in the real file, not inside the sub-lexer
				bool firstLine = tk.line == 1;
				tk.line = base.first + tk.line - 1;
				if (firstLine)
					tk.col += base.second - 1;
			}
			Expr *e = nullptr;
			onTokens(subTokens, 0, [&] {
				try {
					e = parseExpr();
				} catch (SyntaxError &err) { // the end of the tokens is the end of the field, not of the file
					if (err.label == "found end of file")
						err.label = "found the end of the {} field";
					throw;
				}
				if (!isAtEnd()) {
					Token &bad = peek();
					throw SyntaxError("Unexpected '" + bad.value + "' in f-string expression",
						bad.line, bad.col);
				}
			});
			if (!spec.empty()) {
				Expr *specExpr = setPos(new StringExpr(spec), t);
				if (spec.find('{') != string::npos) { // nested fields: {x:{w}.{p}f} builds the spec at run time
					Token ft{TokenType::FSTRING, spec, open.first, open.second};
					vector<Token> ftoks{ft};
					onTokens(ftoks, 1, [&] { specExpr = parseFString(); });
				}
				vector<Expr *> args{e, specExpr};
				vector<CopyMode> modes(2, CopyMode::SHALLOW);
				Token at{TokenType::IDENTIFIER, "", open.first, open.second};
				e = setPos(new CallExpr("__format__", args, modes), at);
			}
			parts.push_back(e);
			i = j;
		}
		if (!buffer.empty())
			parts.push_back(setPos(new StringExpr(buffer), t));
		return setPos(new FStringExpr(parts), t);
	}

// after `for`: `v in it [if c]`, then any number of further `for v in it` / `if c`, up to the closing bracket
void Parser::parseCompClauses(string &varName, Expr *&iterable, Expr *&filter, vector<CompClause> &rest) {
	consume(TokenType::IDENTIFIER, "Expected variable name after 'for'");
	varName = tokens[pos - 1].value;
	if (match(TokenType::COMMA)) { // `for k, v in d`: stored as "k,v" (dictionary entries)
		consume(TokenType::IDENTIFIER, "Expected variable name after ','");
		varName += "," + tokens[pos - 1].value;
	}
	consume(TokenType::IN, "Expected 'in'");
	iterable = parseExpr();
	while (true) {
		if (match(TokenType::IF)) {
			Expr *cond = parseExpr();
			if (!filter && rest.empty())
				filter = cond;
			else {
				CompClause c;
				c.cond = cond;
				rest.push_back(c);
			}
		} else if (match(TokenType::FOR)) {
			CompClause c;
			consume(TokenType::IDENTIFIER, "Expected variable name after 'for'");
			c.var = tokens[pos - 1].value;
			if (match(TokenType::COMMA)) {
				consume(TokenType::IDENTIFIER, "Expected variable name after ','");
				c.var += "," + tokens[pos - 1].value;
			}
			consume(TokenType::IN, "Expected 'in'");
			c.iterable = parseExpr();
			rest.push_back(c);
		} else
			break;
	}
}

bool Parser::parseCaptureList(vector<CaptureSpec> &out) {
	if (!match(TokenType::BITWISE_SHL))
		return false;
	std::set<string> seen;
	bool wildcard = false;
	if (peek().type != TokenType::BITWISE_SHR) {
		do {
			CaptureSpec c;
			c.line = peek().line;
			c.col = peek().col;
			if (match(TokenType::AT)) {
				c.mode = CopyMode::REF;
				if (match(TokenType::CONST))
					c.isConst = true;
			} else if (match(TokenType::DOLLAR))
				c.mode = CopyMode::DEEP;
			if (match(TokenType::STAR)) {
				if (c.isConst)
					throw SyntaxError("`@const` names one variable: write `<<@const a, @const b>>`", c.line, c.col);
				if (wildcard)
					throw SyntaxError("A capture list has one wildcard (`*`, `@*` or `$*`)", c.line, c.col);
				c.wildcard = wildcard = true;
			} else {
				consume(TokenType::IDENTIFIER, "Expected a name, `*`, `@*` or `$*` in the capture list");
				c.name = tokens[pos - 1].value;
				if (!seen.insert(c.name).second)
					throw SyntaxError("'" + c.name + "' is captured twice", c.line, c.col);
			}
			out.push_back(c);
		} while (match(TokenType::COMMA));
	}
	consume(TokenType::BITWISE_SHR, "Expected '>>' at the end of the capture list");
	return true;
}

// `at low`, `at normal`, `at high` after a spawn: 0, 1, 2; -1 when there is none
int Parser::parseSpawnPriority() {
	if (!(peek().type == TokenType::IDENTIFIER && peek().value == "at" && pos + 1 < tokens.size() && tokens[pos + 1].type == TokenType::IDENTIFIER && tokens[pos + 1].line == peek().line))
		return -1;
	const Token &lv = tokens[pos + 1];
	int prio = lv.value == "low" ? 0 : lv.value == "normal" ? 1 : lv.value == "high" ? 2 : -1;
	if (prio < 0)
		throw SyntaxError("a task priority is `low`, `normal` or `high` (`spawn work(5) at low`), not '" + lv.value + "'", lv.line, lv.col);
	advance();
	advance();
	return prio;
}
Expr *Parser::parsePrimary() {
		Expr *expr = nullptr;
		Token startTok = peek();
		bool isLambda = false;
		bool isCached = false;
		// `spawn<<caps>>: { body }` and `spawn f(args)` (concurrency): both become a call of the built-in __spawn
		if (startTok.type == TokenType::IDENTIFIER && startTok.value == "spawn" && pos + 1 < tokens.size() && tokens[pos + 1].line == startTok.line && !classNames.count("spawn")) {
			const Token &nx = tokens[pos + 1];
			if (nx.type == TokenType::BITWISE_SHL || nx.type == TokenType::IDENTIFIER)
				ByteCodeCompiler::programSpawns = g_ymcNeedsCaps = true;
			// `spawn detached<<f(args)>>` and `spawn detached<<caps>>: { body }`: a task nobody joins (no handle; the value is None)
			bool detached = nx.type == TokenType::IDENTIFIER && nx.value == "detached" && pos + 2 < tokens.size() && tokens[pos + 2].type == TokenType::BITWISE_SHL;
			if (detached) {
				advance();
				advance();
				if (pos + 2 < tokens.size() && tokens[pos + 1].type == TokenType::IDENTIFIER && tokens[pos + 2].type == TokenType::LPAREN) {
					advance(); // the `<<`
					Expr *target = parsePrimary();
					consume(TokenType::BITWISE_SHR, "Expected '>>' after the call (`spawn detached<<work(5)>>`)");
					auto *tc = dynamic_cast<CallExpr *>(target);
					if (!tc)
						throw SyntaxError("`spawn detached<<...>>` needs a function call (`spawn detached<<work(5)>>`)", startTok.line, startTok.col);
					vector<Expr *> sargs;
					vector<CopyMode> smodes;
					sargs.push_back(tc->callee ? tc->callee : static_cast<Expr *>(setPos(new VarExpr(tc->name), startTok)));
					smodes.push_back(CopyMode::SHALLOW);
					for (size_t i = 0; i < tc->args.size(); i++) {
						sargs.push_back(tc->args[i]);
						smodes.push_back(i < tc->modes.size() ? tc->modes[i] : CopyMode::SHALLOW);
					}
					return setPos(new CallExpr("__spawn_detached", sargs, smodes), startTok);
				}
				pos--; // back on the `<<` of a capture list: the block form below
			}
			if (nx.type == TokenType::BITWISE_SHL || detached) {
				advance();
				vector<CaptureSpec> caps;
				parseCaptureList(caps);
				int prio = detached ? -1 : parseSpawnPriority();
				consume(TokenType::COLON, "Expected ':' before the task body (`spawn<<captures>>: { ... }`)");
				const size_t bodyStart = pos;
				vector<Stmt *> body = parseBlock();
				bool returnsValue = false; // a `return x` anywhere in the body (a nested lambda counts too: then a strict file has to use `spawn f(x)`)
				for (size_t k = bodyStart; k + 1 < pos; k++)
					if (tokens[k].type == TokenType::RETURN && tokens[k + 1].type != TokenType::RBRACE && tokens[k + 1].line == tokens[k].line)
						returnsValue = true;
				auto *lam = new LambdaExpr({}, returnsValue ? ValueType::NOTYPE : ValueType::NONE, {}, false, body, false, false);
				lam->captures = std::move(caps);
				lam->hasCaptures = true;
				lam->retWritten = !returnsValue;
				lam->spawnBody = returnsValue; // a strict file infers the result type from the `return`s // a task body that returns nothing is `-> None` (a strict file needs no annotation)
				setPos(lam, startTok);
				vector<Expr *> sargs{lam};
				vector<CopyMode> smodes{CopyMode::SHALLOW};
				if (prio >= 0) { // `at low|normal|high`: the level goes in front as a number
					sargs.insert(sargs.begin(), setPos(new NumberExpr((double)prio, false, std::to_string(prio)), startTok));
					smodes.insert(smodes.begin(), CopyMode::SHALLOW);
				}
				return setPos(new CallExpr(detached ? "__spawn_block_detached" : prio >= 0 ? "__spawn_block_at" : "__spawn_block", sargs, smodes), startTok);
			}
			if (nx.type == TokenType::IDENTIFIER) {
				advance();
				Expr *target = parsePrimary();
				vector<Expr *> sargs;
				vector<CopyMode> smodes;
				if (auto *tc = dynamic_cast<CallExpr *>(target)) {
					Expr *callee = tc->callee ? tc->callee : static_cast<Expr *>(setPos(new VarExpr(tc->name), startTok));
					sargs.push_back(callee);
					smodes.push_back(CopyMode::SHALLOW);
					for (size_t i = 0; i < tc->args.size(); i++) {
						sargs.push_back(tc->args[i]);
						smodes.push_back(i < tc->modes.size() ? tc->modes[i] : CopyMode::SHALLOW);
					}
					int prio = parseSpawnPriority();
					if (prio >= 0) {
						sargs.insert(sargs.begin(), setPos(new NumberExpr((double)prio, false, std::to_string(prio)), startTok));
						smodes.insert(smodes.begin(), CopyMode::SHALLOW);
					}
					return setPos(new CallExpr(prio >= 0 ? "__spawn_at" : "__spawn", sargs, smodes), startTok);
				}
				throw SyntaxError("`spawn` needs a function call (`spawn work(5)`) or a capture list and a body (`spawn<<x>>: { ... }`)", startTok.line, startTok.col);
			}
		}
		// `Thread.start<<caps>>: { body }` (concurrency 1.1): a thread is a task with its own handle class; a plain `Thread.start(f, args)` is an ordinary method call
		if (startTok.type == TokenType::IDENTIFIER && startTok.value == "Thread" && pos + 3 < tokens.size() && tokens[pos + 1].type == TokenType::DOT && tokens[pos + 2].type == TokenType::IDENTIFIER && tokens[pos + 2].value == "start" && tokens[pos + 3].type == TokenType::BITWISE_SHL && !classNames.count("Thread")) {
			ByteCodeCompiler::programSpawns = g_ymcNeedsCaps = true;
			advance();
			advance();
			advance();
			vector<CaptureSpec> caps;
			parseCaptureList(caps);
			consume(TokenType::COLON, "Expected ':' before the thread body (`Thread.start<<captures>>: { ... }`)");
			const size_t bodyStart = pos;
			vector<Stmt *> body = parseBlock();
			bool returnsValue = false;
			for (size_t k = bodyStart; k + 1 < pos; k++)
				if (tokens[k].type == TokenType::RETURN && tokens[k + 1].type != TokenType::RBRACE && tokens[k + 1].line == tokens[k].line)
					returnsValue = true;
			auto *lam = new LambdaExpr({}, returnsValue ? ValueType::NOTYPE : ValueType::NONE, {}, false, body, false, false);
			lam->captures = std::move(caps);
			lam->hasCaptures = true;
			lam->retWritten = !returnsValue;
			lam->spawnBody = returnsValue;
			setPos(lam, startTok);
			vector<Expr *> sargs{lam};
			vector<CopyMode> smodes{CopyMode::SHALLOW};
			return setPos(new CallExpr("__thread_block", sargs, smodes), startTok);
		}
		if (match(TokenType::DEFINE)) {
			if (match(TokenType::CACHED)) {
				isCached = true;
			}
			if (match(TokenType::LAMBDA)) {
				if (match(TokenType::CACHED))
					isCached = true;
				consume(TokenType::FUNCTION, "Expected 'function' after 'lambda'");
				isLambda = true;
			} else {
				throw SyntaxError("Expected 'lambda' after 'define' in expression",
					tokens[pos - 1].line, tokens[pos - 1].col);
			}
		}
		if (isLambda) {
			vector<CaptureSpec> captures;
			bool hasCaptures = parseCaptureList(captures);
			consume(TokenType::LPAREN, "Expected '(' after lambda signature");
			vector<ParamSpec> params;
			bool seenDefault = false;
			bool seenVariadic = false;
			bool seenKwargs = false;
			std::set<string> paramNames;
			if (peek().type != TokenType::RPAREN) {
				do {
					CopyMode mode = CopyMode::SHALLOW;
					bool isConst = false;
					while (true) {
						if (match(TokenType::AT))
							mode = CopyMode::REF;
						else if (match(TokenType::DOLLAR))
							mode = CopyMode::DEEP;
						else if (match(TokenType::CONST))
							isConst = true;
						else
							break;
					}
					bool isVariadic = false;
					bool isKwargs = false;
					if (match(TokenType::POW)) {
						if (seenKwargs)
							error("Cannot have multiple **kwargs.");
						if (seenVariadic) { /* OK: **kwargs follows *args */
						}
						isKwargs = true;
						seenKwargs = true;
					}
					if (match(TokenType::STAR)) {
						if (seenVariadic)
							error("Cannot have multiple variadic (*args) parameters.");
						if (seenKwargs)
							error("*args cannot follow **kwargs.");
						isVariadic = true;
						seenVariadic = true;
					}
					if (!isVariadic && !isKwargs) {
						if (seenVariadic)
							error("Parameter cannot follow *args.");
						if (seenKwargs)
							error("Parameter cannot follow **kwargs.");
					}
					consume(TokenType::IDENTIFIER, "Expected parameter name");
					string pname = tokens[pos - 1].value;
					int pnameLine = tokens[pos - 1].line, pnameCol = tokens[pos - 1].col;
					bool pwritten = false;
					if (!paramNames.insert(pname).second)
						throw SyntaxError("Duplicate parameter name '" + pname + "'", tokens[pos - 1].line, tokens[pos - 1].col);
					std::shared_ptr<TypeSpec> pspec = nullptr;
					bool viaT = false;
					ValueType ptype = ValueType::NOTYPE;
					Expr *defaultExpr = nullptr;
					if (match(TokenType::COLON)) {
						pwritten = true;
						pspec = parseTypeSpec();
						TypeSpec *first = pspec->alts.empty() ? pspec.get() : nullptr;
						for (auto &alt : pspec->alts) // a union takes its default from the first alt that has one
							if (!first && !alt->defaults.empty())
								first = alt.get();
						ptype = pspec->alts.empty() ? pspec->base : ValueType::NOTYPE;
						if (first && !first->defaults.empty())
							defaultExpr = first->defaults[0];
						if (pspec->hasRef())
							mode = CopyMode::REF;
						if (pspec->alts.empty() && pspec->isConst)
							isConst = true;
						viaT = pspec->viaTvar();
						if (pspec->isPlain())
							pspec = nullptr;
					}
					if (defaultExpr == nullptr && match(TokenType::ASSIGN)) {
						if (isVariadic || isKwargs)
							error("Variadic/Kwargs cannot have default values.");
						defaultExpr = parseExpr();
						seenDefault = true;
					}
					if (!isVariadic && !isKwargs && !defaultExpr && seenDefault) {
						error("Non-default parameter '" + pname +
								"' cannot follow default parameters.");
					}
					params.push_back({pname, mode, ptype, defaultExpr, nullptr, isConst,
						isVariadic, isKwargs, pspec, pnameLine, pnameCol, pwritten});
					params.back().viaTvar = viaT;
				} while (match(TokenType::COMMA));
			}
			consume(TokenType::RPAREN, "Expected ')' after parameters");
			ValueType retType = ValueType::NOTYPE;
			std::shared_ptr<TypeSpec> returnSpec = nullptr;
			bool retConst = false;
			bool retRef = false;
			vector<Expr *> retArgs;
			bool retWritten = false, lamNeedsReturn = false;
			string lamRetText;
			if (match(TokenType::ARROW)) {
				retWritten = true;
				while (true) {
					if (match(TokenType::CONST))
						retConst = true;
					else if (match(TokenType::AT))
						retRef = true;
					else
						break;
				}
				std::shared_ptr<TypeSpec> rspec = parseTypeSpec();
				lamRetText = rspec->str();
				if (lamRetText.size() > 2 && lamRetText.compare(lamRetText.size() - 2, 2, "()") == 0)
					lamRetText.resize(lamRetText.size() - 2);
				{ // as for a named function: a declared result that is not None and has no written default needs a return on every path
					bool anyNone = false, anyDefault = !rspec->defaults.empty(), anyAny = false;
					if (rspec->alts.empty()) { anyNone = rspec->base == ValueType::NONE; anyAny = rspec->base == ValueType::NOTYPE; }
					for (auto &alt : rspec->alts) { if (alt->base == ValueType::NONE) anyNone = true; if (alt->base == ValueType::NOTYPE) anyAny = true; if (!alt->defaults.empty()) anyDefault = true; }
					lamNeedsReturn = !anyNone && !anyAny && !anyDefault;
				}
				TypeSpec *rfirst = rspec->alts.empty() ? rspec.get() : nullptr;
				for (auto &alt : rspec->alts)
					if (!rfirst && !alt->defaults.empty())
						rfirst = alt.get();
				retType = rspec->alts.empty() ? rspec->base : ValueType::NOTYPE;
				if (rfirst)
					retArgs = rfirst->defaults;
				if (rspec->alts.empty() && rspec->isRef)
					retRef = true;
				if (rspec->alts.empty() && rspec->isConst)
					retConst = true;
				if (!rspec->isPlain())
					returnSpec = rspec;
			}
			consume(TokenType::COLON, "Expected ':' before lambda body");
			vector<Stmt *> body = parseBlock();
			if (checkFallOff && lamNeedsReturn && !blockLeaves(body))
				throw SyntaxError("a lambda is declared `-> " + lamRetText + "` but can reach its end without returning a value", startTok.line, startTok.col)
					.help("every path must `return` a value, `throw`, or loop forever; a lambda that returns nothing is written `-> None`");
			auto *lam = new LambdaExpr(params, retType, retArgs, retConst, body, isCached, retRef);
			lam->captures = captures;
			lam->hasCaptures = hasCaptures;
			lam->returnSpec = returnSpec;
			lam->retWritten = retWritten;
			setPos(lam, startTok);
			if (peek().type == TokenType::LPAREN && peek().line == tokens[pos - 1].line) { // `define lambda function(...): {...}(5)`: called right away
				expr = lam;
				goto postfix;
			}
			return lam;
		}
		if (match(TokenType::OMIT)) {
			return new OmitExpr(tokens[pos - 1].line, tokens[pos - 1].col);
		}
		if (match(TokenType::FSTRING)) {
			expr = parseFString();
		} else if (peek().type == TokenType::NUMBER && hasFwSuffix(peek().value)) {
			advance();
			expr = fixedLiteral(tokens[pos - 1].value, tokens[pos - 1]);
		} else if (match(TokenType::NUMBER)) {
			string v = tokens[pos - 1].value;
			bool isFloat = v.find_first_of(".eE") != string::npos;
			if (!isFloat) v.erase(0, std::min(v.find_first_not_of('0'), v.size() - 1)); // `010` is ten: to the C++ of the native backends a leading 0 means octal
			double parsedVal = 0.0;
			parsedVal = std::strtod(v.c_str(), nullptr); // stod would throw on denormals; huge ints are re-read as BigInt
			expr = setPos(new NumberExpr(parsedVal, isFloat, v), tokens[pos - 1]);
		} else if (match(TokenType::STRING)) {
			expr = setPos(new StringExpr(tokens[pos - 1].value), tokens[pos - 1]);
		} else if (match(TokenType::BYTES)) {
			expr = setPos(new BytesExpr(tokens[pos - 1].value), tokens[pos - 1]);
		} else if (match(TokenType::TRUE)) {
			expr = setPos(new BoolExpr(true), tokens[pos - 1]);
		} else if (match(TokenType::FALSE)) {
			expr = setPos(new BoolExpr(false), tokens[pos - 1]);
		} else if (peek().type == TokenType::IDENTIFIER && (peek().value == "bitset" || peek().value == "ordered_map" || peek().value == "stack_array") && strictFile && pos + 1 < tokens.size() && tokens[pos + 1].type == TokenType::LBRACKET && !classNames.count(peek().value) && !genericNames.count(peek().value)) {
			// `bitset[N]()`, `bitset[N].from_uint64(x)`, `ordered_map[K, V]()` (D187): the constructor of a native container; the VM builds the library class
			Token nameTok = peek();
			auto spec = parseTypeSpec(false, false);
			bool bits = nameTok.value == "bitset";
			if (nameTok.value == "stack_array") { // `stack_array[T, N](xs)` (D191): a copy of the list, its length checked at run time
				consume(TokenType::LPAREN, "Expected '(' after the type: `stack_array[T, N](a_list)`");
				Expr *src = parseExpr();
				consume(TokenType::RPAREN, "Expected ')' to close the conversion to a stack_array");
				vector<CopyMode> m1(1, CopyMode::SHALLOW);
				auto *conv = new CallExpr("stack_array", {src}, m1);
				conv->nativeSpec = spec;
				expr = setPos(conv, nameTok);
			} else {
				vector<Expr *> cargs;
				if (bits)
					cargs.push_back(spec->sizeExpr);
				Expr *loadArg = nullptr;
				if (bits && match(TokenType::DOT)) {
					Token m = consume(TokenType::IDENTIFIER, "Expected 'from_uint64' after 'bitset[N].'");
					if (m.value != "from_uint64")
						throw SyntaxError("a bitset has the constructor from_uint64, not '" + m.value + "'", m.line, m.col);
					consume(TokenType::LPAREN, "Expected '(' after from_uint64");
					loadArg = parseExpr();
				} else {
					consume(TokenType::LPAREN, "Expected '(' after the type of a native container");
					if (peek().type != TokenType::RPAREN)
						throw SyntaxError("the constructor of " + nameTok.value + " takes no arguments", peek().line, peek().col);
				}
				consume(TokenType::RPAREN, "Expected ')' to close the constructor of a native container");
				vector<CopyMode> modes(cargs.size(), CopyMode::SHALLOW);
				auto *call = new CallExpr(bits ? "NativeBitSet" : "NativeOrderedMap", cargs, modes);
				call->nativeSpec = spec;
				expr = setPos(call, nameTok);
				if (loadArg)
					expr = setPos(new MethodCallExpr(expr, "from_uint64", {loadArg}), nameTok);
			}
		} else if (match(TokenType::IDENTIFIER)) {
			expr = setPos(new VarExpr(tokens[pos - 1].value), tokens[pos - 1]);
		} else if (match(TokenType::LPAREN)) {
			Token paren = tokens[pos - 1];
			if (match(TokenType::COMMA)) {
				consume(TokenType::RPAREN, "Expected ')' to close empty tuple");
				expr = setPos(new TupleExpr({}), paren);
				} else if (match(TokenType::RPAREN)) {
					expr = setPos(new TupleExpr({}), paren);
				} else {
				Expr *e = parseExpr();
				if (match(TokenType::FOR)) {
					string varName;
					Expr *iterable = nullptr, *filter = nullptr;
					vector<CompClause> rest;
					parseCompClauses(varName, iterable, filter, rest);
					consume(TokenType::RPAREN,
						"Expected ')' to close comprehension");
					auto *comp = new CompExpr(e, nullptr, varName, iterable, filter,
										  TokenType::LPAREN);
					comp->rest = rest;
					expr = setPos(comp, paren);
				} else if (match(TokenType::COMMA)) {
					vector<Expr *> tupleElems;
					tupleElems.push_back(e);
					if (peek().type != TokenType::RPAREN) {
						do {
							if (peek().type == TokenType::RPAREN)
								break;
							tupleElems.push_back(parseExpr());
						} while (match(TokenType::COMMA));
					}
					consume(TokenType::RPAREN, "Expected ')' to close tuple");
					expr = setPos(new TupleExpr(tupleElems), paren);
				} else {
					consume(TokenType::RPAREN, "Expected ')' to close grouping");
					expr = e;
				}
			}
		} else if (match(TokenType::LBRACE)) {
			Token brace = tokens[pos - 1];
			if (match(TokenType::COMMA)) {
				consume(TokenType::RBRACE, "Expected '}' to close empty set");
				expr = setPos(new SetExpr({}), brace);
			} else if (peek().type == TokenType::RBRACE) {
				advance();
				expr = setPos(new DictExpr({}), brace);
			} else {
				Expr *first = parseExpr();
				if (match(TokenType::COLON)) {
					Expr *val = parseExpr();
					if (match(TokenType::FOR)) {
						string varName;
						Expr *iterable = nullptr, *filter = nullptr;
						vector<CompClause> rest;
						parseCompClauses(varName, iterable, filter, rest);
						consume(TokenType::RBRACE,
							"Expected '}' to close dict comprehension");
						auto *comp = new CompExpr(first, val, varName, iterable,
											  filter, TokenType::LBRACE);
						comp->rest = rest;
						expr = setPos(comp, brace);
					} else {
						vector<std::pair<Expr *, Expr *>> items;
						items.push_back({first, val});
						while (match(TokenType::COMMA)) {
							Expr *k = parseExpr();
							consume(TokenType::COLON,
								"Expected ':' in dictionary entry");
							Expr *v = parseExpr();
							items.push_back({k, v});
						}
						consume(TokenType::RBRACE,
							"Expected '}' to close dictionary");
						expr = setPos(new DictExpr(items), brace);
					}
				} else if (match(TokenType::FOR)) {
					string varName;
						Expr *iterable = nullptr, *filter = nullptr;
						vector<CompClause> rest;
						parseCompClauses(varName, iterable, filter, rest);
					consume(TokenType::RBRACE,
						"Expected '}' to close set comprehension");
					auto *comp = new CompExpr(first, nullptr, varName, iterable,
										  filter, TokenType::LBRACE);
						comp->rest = rest;
						expr = setPos(comp, brace);
				} else {
					vector<Expr *> elems;
					elems.push_back(first);
					while (match(TokenType::COMMA))
						elems.push_back(parseExpr());
					consume(TokenType::RBRACE, "Expected '}' to close set");
					expr = setPos(new SetExpr(elems), brace);
				}
			}
		} else if (match(TokenType::LBRACKET)) {
			Token bracket = tokens[pos - 1];
			if (peek().type == TokenType::RBRACKET) {
				advance();
				expr = setPos(new ListExpr({}), bracket);
			} else {
				Expr *first = parseExpr();
				if (match(TokenType::FOR)) {
					string varName;
						Expr *iterable = nullptr, *filter = nullptr;
						vector<CompClause> rest;
						parseCompClauses(varName, iterable, filter, rest);
					consume(TokenType::RBRACKET,
						"Expected ']' to close list comprehension");
					auto *comp = new CompExpr(first, nullptr, varName, iterable,
										  filter, TokenType::LBRACKET);
						comp->rest = rest;
						expr = setPos(comp, bracket);
				} else {
					vector<Expr *> elems;
					elems.push_back(first);
					while (match(TokenType::COMMA))
						elems.push_back(parseExpr());
					consume(TokenType::RBRACKET, "Expected ']' to close list");
					expr = setPos(new ListExpr(elems), bracket);
				}
			}
		} else if (match(TokenType::LT)) {
			Token firstTok = tokens[pos - 1];
			vector<Expr *> elements;
			if (peek().type != TokenType::GT) {
				do {
					elements.push_back(parseExpr(true));
				} while (match(TokenType::COMMA));
			}
			consume(TokenType::GT, "Expected '>' to close vector literal");
			expr = setPos(new VectorExpr(elements), firstTok);
		} else {
			Token current = peek();
			Token prev = (pos > 0) ? tokens[pos - 1] : current;
			if (current.line > prev.line) {
				throw SyntaxError("Expected expression after '" + prev.value + "'",
					prev.line, prev.col + (int)prev.value.length());
			}
			if (!expr)
				error("Expected expression");
		}
	postfix:
		for (int chain = 0;; chain++) {
			if (chain > 4000) // the chain is a deep left spine that later passes recurse through
				throw SyntaxError("Expression is too long (more than 4000 chained operators)", peek().line, peek().col);
			if (expr && expr->type == ExprType::VAR && peek().type == TokenType::LBRACKET && peek().line == tokens[pos - 1].line) { // `Stack[int]`, `first[int]`: type arguments of a generic name
				auto *gv = static_cast<VarExpr *>(expr);
				if (gv->typeArgs.empty() && genericNames.count(gv->name)) {
					advance();
					gv->typeArgs = parseTypeArgs();
					continue;
				}
			}
			// a call or ++/-- on the next line starts a new statement
			bool sameLine = pos == 0 || peek().line == tokens[pos - 1].line;
			if (sameLine && match(TokenType::LPAREN)) {
				vector<Expr *> args;
				vector<CopyMode> modes;
					bool seenKeyword = false;
					if (peek().type != TokenType::RPAREN) {
						do {
							CopyMode mode = CopyMode::SHALLOW;
							if (peek().type == TokenType::STAR || peek().type == TokenType::POW) { // f(*list), f(**dict)
								Token st = advance();
								bool isDict = st.type == TokenType::POW;
								if (seenKeyword && !isDict)
									throw SyntaxError("'*' argument cannot follow a keyword argument", st.line, st.col);
								seenKeyword |= isDict;
								args.push_back(setPos(new SpreadExpr(parseExpr(), isDict), st));
								modes.push_back(mode);
								continue;
							}
							if (match(TokenType::AT))
								mode = CopyMode::REF;
							// a leading `$` stays part of the expression (parseUnary): `f($p is p)` copies p only, not the comparison
							Token argStart = peek();
							if (argStart.type == TokenType::MOD && mode != CopyMode::REF) { // `%name = value`: a named argument (a prefix % where an argument starts is never the modulo operator)
								seenKeyword = true;
								args.push_back(parsePercentArg());
								modes.push_back(mode);
								continue;
							}
							Expr *arg = parseExpr();
							if (match(TokenType::COLON) || match(TokenType::ASSIGN)) {
								seenKeyword = true;
								char form = tokens[pos - 1].type == TokenType::ASSIGN ? '=' : ':';
								Expr *val = parseExpr();
							if (auto v = dynamic_cast<VarExpr *>(arg)) {
								arg = setPos(new StringExpr(v->name), argStart);
							}
							arg = setPos(new BinExpr(arg, val, TokenType::COLON),
									argStart);
							static_cast<BinExpr *>(arg)->argForm = form;
							} else if (seenKeyword)
								throw SyntaxError("Positional argument cannot follow a keyword argument", argStart.line, argStart.col);
							if (mode == CopyMode::REF && !modNames.empty() && arg->type == ExprType::VAR && modNames.count(static_cast<VarExpr *>(arg)->name))
								checkModuleAlias(new OwnershipExpr(CopyMode::REF, arg), false);
							args.push_back(arg);
							modes.push_back(mode);
						} while (match(TokenType::COMMA));
					}
					consume(TokenType::RPAREN, "Expected ')' to close the call");
				if (auto v = dynamic_cast<VarExpr *>(expr)) {
					if (!v->typeArgs.empty() && (v->name == "Channel" || v->name == "Atomic" || v->name == "Mutex" || v->name == "RwLock") && !classNames.count(v->name)) { // the element type goes in front as a marker string
						args.insert(args.begin(), setPos(new StringExpr(string("\x01T:") + v->typeArgs[0]->str()), startTok));
						modes.insert(modes.begin(), CopyMode::SHALLOW);
					}
					auto *ce = new CallExpr(v->name, args, modes);
					ce->typeArgs = v->typeArgs;
					expr = setPos(ce, startTok);
				}
				else {
					auto *call = new CallExpr("", args, modes);
					call->callee = expr;
					expr = setPos(call, startTok);
				}
			} else if (match(TokenType::LBRACKET)) {
				Token bracket = tokens[pos - 1];
				Expr *start = nullptr;
				Expr *end = nullptr;
				Expr *step = nullptr;
				bool isSlice = false;
				if (match(TokenType::COLON)) {
					isSlice = true;
					if (peek().type != TokenType::COLON &&
						 peek().type != TokenType::RBRACKET)
						end = parseExpr();
					if (match(TokenType::COLON))
						if (peek().type != TokenType::RBRACKET)
							step = parseExpr();
				} else {
					Expr *first = parseExpr();
					if (match(TokenType::COLON)) {
						isSlice = true;
						start = first;
						if (peek().type != TokenType::COLON &&
							 peek().type != TokenType::RBRACKET)
							end = parseExpr();
						if (match(TokenType::COLON))
							if (peek().type != TokenType::RBRACKET)
								step = parseExpr();
					} else
						start = first;
				}
				consume(TokenType::RBRACKET, "Expected ']' to close index");
				if (isSlice)
					expr =
						setPos(new IndexExpr(expr, setPos(new SliceExpr(start, end, step), bracket)),
							bracket);
				else
					expr = setPos(new IndexExpr(expr, start), bracket);
			} else if (match(TokenType::DOT)) {
				Token dot = tokens[pos - 1];
				consume(TokenType::IDENTIFIER, "Expected method name after '.'");
				string method = tokens[pos - 1].value;
				vector<std::shared_ptr<TypeSpec>> methodTypeArgs;
				if (peek().type == TokenType::LBRACKET && genericNames.count(method)) { // `s.map[str](f)`: a generic method with its type arguments (a `[` then `](`)
					size_t k = pos + 1;
					int depth = 1;
					while (k < tokens.size() && depth > 0) {
						if (tokens[k].type == TokenType::LBRACKET) depth++;
						else if (tokens[k].type == TokenType::RBRACKET) depth--;
						k++;
					}
					if (depth == 0 && k < tokens.size() && tokens[k].type == TokenType::LPAREN) {
						advance();
						methodTypeArgs = parseTypeArgs();
					}
				}
				if (match(TokenType::LPAREN)) {
					vector<Expr *> args;
						bool seenKeyword = false;
						if (peek().type != TokenType::RPAREN)
							do {
								Token argStart = peek();
								if (argStart.type == TokenType::STAR || argStart.type == TokenType::POW) { // obj.m(*list), obj.m(**dict)
									Token st = advance();
									bool isDict = st.type == TokenType::POW;
									if (seenKeyword && !isDict)
										throw SyntaxError("'*' argument cannot follow a keyword argument", st.line, st.col);
									seenKeyword |= isDict;
									args.push_back(setPos(new SpreadExpr(parseExpr(), isDict), st));
									continue;
								}
								if (argStart.type == TokenType::MOD) { // `obj.m(%name = value)`
									seenKeyword = true;
									args.push_back(parsePercentArg());
									continue;
								}
								Expr *arg = parseExpr();
								if (match(TokenType::COLON) || match(TokenType::ASSIGN)) {
									seenKeyword = true;
									Token op = tokens[pos - 1];
								Expr *val = parseExpr();
								if (auto v = dynamic_cast<VarExpr *>(arg)) {
									arg = setPos(new StringExpr(v->name), argStart);
								}
								arg = setPos(new BinExpr(arg, val, TokenType::COLON), argStart);
								static_cast<BinExpr *>(arg)->argForm = op.type == TokenType::ASSIGN ? '=' : ':';
								} else if (seenKeyword)
									throw SyntaxError("Positional argument cannot follow a keyword argument", argStart.line, argStart.col);
								args.push_back(arg);
							} while (match(TokenType::COMMA));
						consume(TokenType::RPAREN, "Expected ')' to close the call");
					expr = setPos(new MethodCallExpr(expr, method, args), dot);
					static_cast<MethodCallExpr *>(expr)->typeArgs = methodTypeArgs;
				} else
					expr = setPos(new GetExpr(expr, method), dot);
			} else if (sameLine && match(TokenType::PLUS_PLUS)) {
				Token opToken = tokens[pos - 1];
				expr = setPos(new IncDecExpr(expr, true, false), opToken);
			} else if (sameLine && match(TokenType::MINUS_MINUS)) {
				Token opToken = tokens[pos - 1];
				expr = setPos(new IncDecExpr(expr, false, false), opToken);
			} else
				break;
		}
		return expr;
	}

// `%name = value` as an argument of a call: THE form of a named argument (the bare `name = value` of a user function still works and warns, W0051)
Expr *Parser::parsePercentArg() {
	Token pct = advance();
	Token nameTok = peek();
	if (nameTok.value.empty() || !(isalpha((unsigned char)nameTok.value[0]) || nameTok.value[0] == '_') || nameTok.type == TokenType::STRING)
		throw SyntaxError("Expected a parameter name after '%' in a named argument", nameTok.line, nameTok.col);
	advance();
	if (!match(TokenType::ASSIGN))
		throw SyntaxError("Expected '=' after the name in a named argument (`%" + nameTok.value + " = value`)", peek().line, peek().col);
	Expr *val = parseExpr();
	Expr *key = setPos(new StringExpr(nameTok.value), nameTok);
	Expr *arg = setPos(new BinExpr(key, val, TokenType::COLON), pct);
	static_cast<BinExpr *>(arg)->argForm = '%';
	return arg;
}

ValueType Parser::typeNameToValueType(const string &t, const Token &at) {
	static const std::unordered_map<string, ValueType> names = {
		{"int", ValueType::INT}, {"bigint", ValueType::BIGINT}, {"float", ValueType::FLOAT}, {"bool", ValueType::BOOL},
		{"string", ValueType::STRING}, {"str", ValueType::STRING}, {"list", ValueType::LIST},
		{"dict", ValueType::DICT}, {"dictionary", ValueType::DICT}, {"set", ValueType::SET},
		{"tuple", ValueType::TUPLE}, {"range", ValueType::RANGE}, {"vector", ValueType::VECTOR}, {"bytes", ValueType::BYTES},
		{"function", ValueType::FUNCTION}, {"lambda", ValueType::FUNCTION}, {"object", ValueType::INSTANCE},
		{"None", ValueType::NONE}, {"file", ValueType::FILE}, {"slice", ValueType::SLICE}, {"NoType", ValueType::NOTYPE}, {"class", ValueType::CLASS}};
	auto it = names.find(t);
	if (it == names.end()) {
		if (fwFromName(t) != FW_NONE)
			return ValueType::FIXED; // int8 .. float64, byte: the kind is set by parseTypeSpec
		throw SyntaxError("Unknown type '" + t + "'", at.line, at.col);
	}
	return it->second;
}

// type := alt ('|' alt)* ; alt := ('@' | 'const')* name '(' [defaults] ')' ['[' type (',' type)* ']']
// generics 4: the constraint of a type parameter: a type (`int | float`, `Shape`) or the operators it must support (`has __plus__ and __less__`)
// generics 5: `#constraint Num = has __plus__, __minus__` (or `= int | float`, `= Shape`) names a constraint; `[T: Num]` uses it, `[T: Num and Ord]` joins two `has` ones
// generics 6: one item of a `has` list: an operator method name (`__plus__`) or a method with its signature (`size() -> int`, `push(int) -> None`)
void Parser::parseHasItem(TypeSpec &s) {
	consume(TokenType::IDENTIFIER, "Expected an operator method name or a method signature after 'has' (`__plus__`, `size() -> int`, ...)");
	std::string name = tokens[pos - 1].value;
	auto named = constraintDefs.find(name);
	if (named != constraintDefs.end() && peek().type != TokenType::LPAREN && !named->second->has.empty()) { // a named constraint joined into this one
		auto other = *named->second;
		for (auto &n : other.has)
			if (std::find(s.has.begin(), s.has.end(), n) == s.has.end()) s.has.push_back(n);
		for (auto &hm : other.hasMethods) {
			bool dup = false;
			for (auto &m : s.hasMethods) dup = dup || m.name == hm.name;
			if (!dup) s.hasMethods.push_back(hm);
		}
		return;
	}
	if (peek().type == TokenType::LPAREN) {
		TypeSpec::HasMethod m;
		m.name = name;
		advance();
		if (peek().type != TokenType::RPAREN)
			do m.params.push_back(parseTypeSpec(false));
			while (match(TokenType::COMMA));
		consume(TokenType::RPAREN, "Expected ')' after the parameter types of the method in `has`");
		consume(TokenType::ARROW, "Expected '->' and the result type after the parameters of the method in `has` (write `-> None` for no result)");
		m.ret = parseTypeSpec(false);
		for (auto &o : s.hasMethods)
			if (o.name == name) throw SyntaxError("the method '" + name + "' appears twice in one `has` constraint", tokens[pos - 1].line, tokens[pos - 1].col);
		s.hasMethods.push_back(m);
	}
	if (std::find(s.has.begin(), s.has.end(), name) == s.has.end()) s.has.push_back(name);
}
std::shared_ptr<TypeSpec> Parser::parseConstraintBody() {
	if (peek().type == TokenType::IDENTIFIER && peek().value == "has" && pos + 1 < tokens.size() && tokens[pos + 1].type == TokenType::IDENTIFIER) {
		auto s = std::make_shared<TypeSpec>();
		s->className = std::to_string(peek().line) + ":" + std::to_string(peek().col);
		advance();
		do parseHasItem(*s);
		while (match(TokenType::COMMA) || match(TokenType::AND));
		return s;
	}
	return parseTypeSpec(false);
}
void Parser::parseConstraintLine() {
	Token hash = advance(); // `#`
	advance();				 // `constraint`
	if (peek().type != TokenType::IDENTIFIER)
		throw SyntaxError("Expected a name after '#constraint'", peek().line, peek().col).help("write `#constraint Num = has __plus__, __minus__`");
	Token name = advance();
	if (!match(TokenType::ASSIGN))
		throw SyntaxError("Expected '=' after the constraint name '" + name.value + "'", peek().line, peek().col).help("write `#constraint " + name.value + " = has __plus__, __minus__` (or `= int | float`, `= Shape`)");
	const size_t bodyFrom = pos;
	auto body = parseConstraintBody(); // the whole line first: an error below leaves the next line parseable
	if (!seenConstraints.insert(name.value).second) { // recorded, not thrown: the line is already consumed
		errors.push_back(SyntaxError("the constraint '" + name.value + "' is defined twice", name.line, name.col).help("give the second one another name"));
		return;
	}
	if (classNames.count(name.value) || genericNames.count(name.value) || name.value == "int" || name.value == "float" || name.value == "str" || name.value == "bool") {
		errors.push_back(SyntaxError("the constraint name '" + name.value + "' is already a type name", name.line, name.col).help("pick a name that is not a class or a type"));
		return;
	}
	constraintDefs[name.value] = body;
	{
		OldConstraint oc{hash.line, hash.col, name.value, {}};
		for (size_t j = bodyFrom; j < pos; j++)
			if (tokens[j].type == TokenType::COMMA && !body->has.empty()) oc.commas.push_back({tokens[j].line, tokens[j].col});
		oldConstraints.push_back(oc);
	}
}
std::shared_ptr<TypeSpec> Parser::parseTypeBound() {
	// generics 7: `not T` (also `not (int | float)`) joined by `and` to a type or to `has` items: `Number and not float`, `not int and not str`
	std::vector<std::shared_ptr<TypeSpec>> excl;
	const Token first = peek();
	auto notItem = [&]() {
		advance(); // `not`
		if (match(TokenType::LPAREN)) {
			excl.push_back(parseTypeSpec(false));
			consume(TokenType::RPAREN, "Expected ')' after the excluded types");
		} else {
			singleAlt = true;
			excl.push_back(parseTypeSpec(false));
		}
	};
	auto nextIsNot = [&]() { return peek().type == TokenType::AND && pos + 1 < tokens.size() && tokens[pos + 1].type == TokenType::NOT; };
	std::shared_ptr<TypeSpec> s;
	if (peek().type == TokenType::NOT) {
		notItem();
	} else if (peek().type == TokenType::IDENTIFIER && constraintDefs.count(peek().value) && !(pos + 1 < tokens.size() && (tokens[pos + 1].type == TokenType::LBRACKET || tokens[pos + 1].type == TokenType::DOT))) {
		s = std::make_shared<TypeSpec>(*constraintDefs[advance().value]);
		while (peek().type == TokenType::AND && pos + 1 < tokens.size() && tokens[pos + 1].type == TokenType::IDENTIFIER) { // `Num and Ord`, `Sized and __plus__`, `Sized and push(int) -> None`
			if (s->has.empty()) break;
			advance();
			if (constraintDefs.count(peek().value) && constraintDefs[peek().value]->has.empty() && !constraintDefs[peek().value]->excluded.empty()) { // `Ord and NotInt`: the exclusions of a named constraint
				for (auto &e : constraintDefs[advance().value]->excluded) excl.push_back(e);
				continue;
			}
			parseHasItem(*s);
		}
	} else if (peek().type == TokenType::IDENTIFIER && peek().value == "has" && pos + 1 < tokens.size() && tokens[pos + 1].type == TokenType::IDENTIFIER) {
		s = std::make_shared<TypeSpec>();
		s->className = std::to_string(peek().line) + ":" + std::to_string(peek().col); // where the constraint is written (an error about it points here)
		advance();
		do parseHasItem(*s);
		while (peek().type == TokenType::AND && !nextIsNot() && match(TokenType::AND));
	} else {
		s = parseTypeSpec(false);
		if (peek().type == TokenType::AND && !nextIsNot() && pos + 1 < tokens.size() && tokens[pos + 1].type == TokenType::IDENTIFIER && constraintDefs.count(tokens[pos + 1].value))
			throw SyntaxError("a type and a `has` constraint cannot be joined with `and`", peek().line, peek().col).help("write the type alone (`[T: int | float]`) or the `has` items alone (`[T: has __plus__ and __less__]`); `and not X` is allowed after either");
	}
	while (nextIsNot()) {
		advance(); // `and`
		notItem();
	}
	if (!excl.empty()) {
		s = s ? std::make_shared<TypeSpec>(*s) : std::make_shared<TypeSpec>();
		if (s->className.empty() && s->alts.empty() && s->base == ValueType::NOTYPE) s->className = std::to_string(first.line) + ":" + std::to_string(first.col);
		for (auto &e : excl) s->excluded.push_back(e);
	}
	return s;
}
std::shared_ptr<TypeSpec> Parser::parseTypeSpec(bool topLevel, bool elemConst) {
	vector<std::shared_ptr<TypeSpec>> alts;
	const bool single = singleAlt;
	singleAlt = false;
	do {
		auto a = std::make_shared<TypeSpec>();
		while (true) {
			if (match(TokenType::AT))
				a->isRef = true;
			else if (match(TokenType::CONST)) {
				if (!topLevel && !elemConst) // ruling 7 (2026-12-14): `list[const str]` is allowed: the elements of the list are const
					error("'const' applies to a parameter or variable, or to the element type of a list, set or dict, not to a function type");
				a->isConst = true;
			} else
				break;
		}
		Token nameTok = peek();
		string t;
		if (match(TokenType::FUNCTION))
			t = "function";
		else if (match(TokenType::LAMBDA))
			t = "lambda";
		else if (match(TokenType::CLASS))
			t = "class";
		else {
			consume(TokenType::IDENTIFIER, "Expected type name");
			t = tokens[pos - 1].value;
			if (modNames.count(t) && peek().type == TokenType::DOT && pos + 1 < tokens.size() && tokens[pos + 1].type == TokenType::IDENTIFIER && aliasDefs.count(t + "." + tokens[pos + 1].value) && !tvars.count(t)) { // `m.Num`: a type name of the module
				advance();
				string key = t + "." + advance().value;
				auto b = std::make_shared<TypeSpec>(*expandAlias(key, nameTok));
				b->isRef |= a->isRef;
				b->isConst |= a->isConst;
				b->alias = key;
				alts.push_back(b);
				continue;
			}
			if (modNames.count(t) && peek().type == TokenType::DOT && pos + 1 < tokens.size() && tokens[pos + 1].type == TokenType::IDENTIFIER) { // `m.Stack[int]`: a class of the module imported as `import "m.ymm"`
				advance();
				t = advance().value;
				a->nsQual = true;
			}
			if (t.size() > 2 && t[0] == 'c' && t[1] == '_') { // c_int, c_long, c_size, ...: the C type of this platform (include/ylang/ffi.hpp)
				std::string al = ffi::aliasFor(t);
				if (!al.empty()) t = al;
			}
			if (tsubst.count(t)) { // making an instance: the type parameter is the type it is bound to
				auto b = std::make_shared<TypeSpec>(*tsubst[t]);
				b->fromTvar = true;
				b->isRef |= a->isRef;
				b->isConst |= a->isConst;
				alts.push_back(b);
				continue;
			}
			if (asubst.count(t)) { // expanding a `define type`: its parameter is the type it is given
				auto b = std::make_shared<TypeSpec>(*asubst[t]);
				b->isRef |= a->isRef;
				b->isConst |= a->isConst;
				alts.push_back(b);
				continue;
			}
			if (aliasDefs.count(t) && !tvars.count(t)) { // generics 7: a `define type` name
				auto b = std::make_shared<TypeSpec>(*expandAlias(t, nameTok));
				b->isRef |= a->isRef;
				b->isConst |= a->isConst;
				b->alias = t;
				alts.push_back(b);
				continue;
			}
			if (tvars.count(t)) { // a type parameter: no run-time check
				a->base = ValueType::NOTYPE;
				a->tvar = t;
				a->strictTvar = strictFile;
				if (tbounds.count(t)) a->tbound = tbounds[t];
				alts.push_back(a);
				continue;
			}
			gTypeNames.insert(t);
			// a library class or enum: `KitTest.Buffer` (the module name, then the name inside it)
			while (isupper((unsigned char)t[0]) && peek().type == TokenType::DOT && pos + 1 < tokens.size() && tokens[pos + 1].type == TokenType::IDENTIFIER) {
				advance();
				t += "." + advance().value;
			}
		}
		if ((t == "stack_array" || t == "span" || t == "bitset" || t == "ordered_map") && !classNames.count(t) && !genericNames.count(t)) { // the strict native containers (D187)
			if (!strictFile && !anyClassType) // (the text of a type in a compiled file)
				throw SyntaxError("'" + t + "' is a native container type: it needs a '#mode=strict' file", nameTok.line, nameTok.col)
					.help("put `#mode=strict` on the first line, or use list / dict / Collections.FixedArray / Collections.BitSet / Collections.OrderedMap in a dynamic file");
			a->nativeKind = t;
			consume(TokenType::LBRACKET, "Expected '[' after '" + t + "'");
			if (t == "bitset") {
				a->base = ValueType::INSTANCE; // the VM runs a bitset as the library class (src/stdymm/bitset.ymm); the copy hook gives it the value semantics
				a->className = "NativeBitSet";
				a->sizeExpr = parseExpr();
			} else if (t == "ordered_map") {
				a->base = ValueType::INSTANCE; // the VM runs it as the library class (src/stdymm/orderedmap.ymm)
				a->className = "NativeOrderedMap";
				a->typeArgs.push_back(parseTypeSpec(false, true)); // the VM checks only the class; the strict checker reads K and V here
				consume(TokenType::COMMA, "ordered_map[K, V] takes a key type and a value type");
				a->typeArgs.push_back(parseTypeSpec(false, true));
			} else {
				a->base = ValueType::LIST;
				a->args.push_back(parseTypeSpec(false, false));
				if (t == "stack_array" && !(anyClassType && peek().type == TokenType::RBRACKET)) { // (a compiled file has no size: the checker proved it)
					consume(TokenType::COMMA, "stack_array[T, N] takes an element type and a size");
					a->sizeExpr = parseExpr();
				}
			}
			consume(TokenType::RBRACKET, "Expected ']' after the type arguments of " + t);
			alts.push_back(a);
			continue;
		}
		try {
			a->base = typeNameToValueType(t, nameTok);
			if (a->base == ValueType::FIXED)
				a->fw = fwFromName(t);
		} catch (SyntaxError &) {
			if (t == "json" && !classNames.count(t)) { // the built-in JSON value type: what the VM checks is the top level; the strict checker types the nesting
				a->isJson = true;
				for (ValueType vt : {ValueType::NONE, ValueType::BOOL, ValueType::INT, ValueType::BIGINT, ValueType::FLOAT, ValueType::STRING, ValueType::LIST, ValueType::DICT}) {
					auto m = std::make_shared<TypeSpec>();
					m->base = vt;
					a->alts.push_back(m);
				}
			} else if (t == "pair" && !classNames.count(t)) { // `pair[K, V]`: the opaque object `pair(keys, values)` returns (checked as a whole by the VM; the strict checker types K and V)
				a->base = ValueType::PAIRED;
			} else {
				if (!anyClassType && !classNames.count(t) && !isupper((unsigned char)t[0]))
					throw;
				a->base = ValueType::INSTANCE; // a class name
				a->className = t;
				if (!instName.empty()) a->nsQual = true; // the text of an instance is the module's own: its bare class names are right there
			}
		}
		bool hasParens = match(TokenType::LPAREN); // lambdas allowed `-> int` without ()
		if (hasParens && peek().type != TokenType::RPAREN) {
			do {
				Expr *arg = parseExpr();
				if (match(TokenType::COLON)) { // dict defaults: `dict("k": 1)`
					Token op = tokens[pos - 1];
					arg = setPos(new BinExpr(arg, parseExpr(), TokenType::COLON), op);
				}
				a->defaults.push_back(arg);
			} while (match(TokenType::COMMA));
		}
		if (hasParens)
			consume(TokenType::RPAREN, "Expected ')' after type definition");
		if (a->base == ValueType::FUNCTION && peek().type == TokenType::LBRACKET) { // function[(int, str) -> int]
			advance();
			consume(TokenType::LPAREN, "Expected '(' to start the parameter types of a function type");
			if (peek().type != TokenType::RPAREN) {
				do {
					a->fnParams.push_back(parseTypeSpec(false));
				} while (match(TokenType::COMMA));
			}
			consume(TokenType::RPAREN, "Expected ')' after the parameter types of a function type");
			consume(TokenType::ARROW, "Expected '->' and the result type in a function type");
			a->fnRet = parseTypeSpec(false);
			consume(TokenType::RBRACKET, "Expected ']' to close the function type");
			a->hasSig = true;
		} else if (a->base == ValueType::CLASS && match(TokenType::LBRACKET)) { // class[Shape]: a class that is Shape or inherits from it
			consume(TokenType::IDENTIFIER, "Expected a class name in class[...]");
			a->className = tokens[pos - 1].value;
			consume(TokenType::RBRACKET, "Expected ']' after the class name");
		} else if (a->base == ValueType::INSTANCE && peek().type == TokenType::LBRACKET && !a->className.empty()) { // Stack[int]
			advance();
			a->typeArgs = parseTypeArgs();
		} else if (a->base == ValueType::FIXED && a->fw == FW_PTR && match(TokenType::LBRACKET)) { // ptr[T]: the element type is documentation and, in strict files, checked by the FFI declarations; the value is an address
			parseTypeSpec(false);
			consume(TokenType::RBRACKET, "Expected ']' after the element type of ptr");
		} else if (match(TokenType::LBRACKET)) {
			if (a->base != ValueType::LIST && a->base != ValueType::SET && a->base != ValueType::VECTOR &&
				 a->base != ValueType::TUPLE && a->base != ValueType::DICT && a->base != ValueType::PAIRED)
				throw SyntaxError("'" + t + "()' takes no element types", nameTok.line, nameTok.col);
			do {
				a->args.push_back(parseTypeSpec(false, true));
				if (a->base == ValueType::TUPLE && a->args.size() == 1 && peek().type == TokenType::COMMA && pos + 1 < tokens.size() && tokens[pos + 1].type == TokenType::DOT_DOT_DOT) {
					advance();
					advance();
					a->variadic = true; // tuple[int, ...]
					break;
				}
			} while (match(TokenType::COMMA));
			consume(TokenType::RBRACKET, "Expected ']' after element types");
			if (peek().type == TokenType::LPAREN && peek().line == tokens[pos - 1].line)
				throw SyntaxError("a default value goes before the element types", peek().line, peek().col)
					.help("write " + t + "(...)[...] instead of " + t + "[...](...)");
			if (a->base == ValueType::DICT && a->args.size() != 2)
				throw SyntaxError("dict()[K, V] takes a key type and a value type", nameTok.line, nameTok.col);
			if (a->base == ValueType::PAIRED && a->args.size() != 2)
				throw SyntaxError("pair[K, V] takes a key type and a value type", nameTok.line, nameTok.col);
		}
		alts.push_back(a);
	} while (!single && match(TokenType::OR));
	if (alts.size() == 1)
		return alts[0];
	{ // generics 7: a type name that is a union, written inside a union (`Num | str`): its members join this one; a duplicate is dropped
		vector<std::shared_ptr<TypeSpec>> flat;
		for (auto &a : alts) {
			if (!a->alts.empty() && !a->isJson && a->tvar.empty() && !a->isRef && !a->isConst) {
				for (auto &m : a->alts) flat.push_back(m);
			} else
				flat.push_back(a);
		}
		alts.clear();
		for (auto &a : flat) {
			bool dup = false;
			if (a->isPlain() || !a->fw)
				for (auto &b : alts) dup = dup || (b->str() == a->str() && b->isRef == a->isRef && b->isConst == a->isConst);
			if (!dup) alts.push_back(a);
		}
		if (alts.size() == 1) return alts[0];
	}
	{ // a union has one fixed member order, the strict checker's (owner, 2026-12-19): scalars, bigint, None, then collections; the written order is not kept, so a store error lists
	  // the members the same way everywhere and an int is never taken by an earlier `float`. Unions with a class, a fixed-width kind or `any` keep the written order.
		auto rank = [](const TypeSpec &t) {
			if (!t.alts.empty() || t.fw) return -1;
			switch (t.base) {
			case ValueType::INT: return 0; case ValueType::FLOAT: return 1; case ValueType::BOOL: return 2; case ValueType::STRING: return 3; case ValueType::BIGINT: return 4;
			case ValueType::NONE: return 5; case ValueType::LIST: return 6; case ValueType::SET: return 7; case ValueType::DICT: return 8; case ValueType::TUPLE: return 9;
			case ValueType::VECTOR: return 10; case ValueType::RANGE: return 11; default: return -1;
			}
		};
		bool all = true;
		for (auto &a : alts) all = all && rank(*a) >= 0 && a->className.empty();
		if (all) std::stable_sort(alts.begin(), alts.end(), [&](const std::shared_ptr<TypeSpec> &x, const std::shared_ptr<TypeSpec> &y) { int rx = rank(*x), ry = rank(*y); return rx != ry ? rx < ry : x->str() < y->str(); });
	}
	auto u = std::make_shared<TypeSpec>();
	u->alts = std::move(alts);
	return u;
}

Stmt *Parser::parseForStep() {
		Token firstTok = peek();
		Expr *e = parseExpr();
		if (match(TokenType::ASSIGN) || match(TokenType::COLON_EQ)) {
			Token op = tokens[pos - 1];
			checkAssignTarget(e, firstTok.line, firstTok.col);
			Expr *val = parseExpr();
			checkModuleAlias(val, false);
			return setPos(new AssignStmt(e, TokenType::ASSIGN, val), op);
		}
		if (peek().type == TokenType::BITWISE_NOT_EQ)
			error("'!!=' is not an operator: write 'a = !!a' instead");
		TokenType type = peek().type;
		if (type == TokenType::PLUS_EQ || type == TokenType::MINUS_EQ ||
			 type == TokenType::STAR_EQ || type == TokenType::DIV_EQ ||
			 type == TokenType::MOD_EQ || type == TokenType::POW_EQ ||
			 type == TokenType::FLOOR_DIV_EQ || type == TokenType::AND_EQ ||
			 type == TokenType::OR_EQ || type == TokenType::XOR_EQ ||
			 type == TokenType::BITWISE_AND_EQ || type == TokenType::BITWISE_OR_EQ ||
			 type == TokenType::BITWISE_XOR_EQ ||
			 type == TokenType::BITWISE_SHL_EQ || type == TokenType::BITWISE_SHR_EQ) {
			Token op = advance();
			checkAssignTarget(e, firstTok.line, firstTok.col);
			Expr *val = parseExpr();
			return setPos(new AssignStmt(e, type, val), op);
		}
		if (match(TokenType::INCREMENT)) {
			Token op = tokens[pos - 1];
			return setPos(new AssignStmt(e, TokenType::PLUS_EQ,
								  setPos(new NumberExpr(1, false), op)),
				op);
		}
		if (match(TokenType::DECREMENT)) {
			Token op = tokens[pos - 1];
			return setPos(new AssignStmt(e, TokenType::MINUS_EQ,
								  setPos(new NumberExpr(1, false), op)),
				op);
		}
		if (auto as = dynamic_cast<AssignStmt *>(e))
			return as;
		Stmt *s = new ExprStmt(e);
		s->line = e->line;
		s->col = e->col;
		return s;
	}

// select: { when ch.recv() as x: { ... }  when ch.send(v): { ... }  after SECONDS: { ... }  else: { ... } }
// becomes a scoped block of calls on a hidden select object (src/conc.cpp):
//   let __selN = __select_new(has_else, seconds or None); __selN.recv(ch); __selN.send(ch, v); let __selNi = __selN.wait()
//   if __selNi === 0: { let x = __selN.value() ... } elif __selNi === 1: { ... } else: { the after / else body }
Stmt *Parser::parseSelect() {
	Token st = advance();
	consume(TokenType::COLON, "Expected ':' after select");
	consume(TokenType::LBRACE, "Expected '{' to open the select block");
	struct SelCase {
		bool isSend;
		Expr *ch, *val;
		string binding;
		vector<Stmt *> body;
		Token tok;
	};
	vector<SelCase> cases;
	Expr *afterE = nullptr;
	vector<Stmt *> afterBody, elseBody;
	bool hasElse = false;
	while (!isAtEnd() && peek().type != TokenType::RBRACE) {
		Token t = peek();
		if (t.type == TokenType::IDENTIFIER && t.value == "when") {
			advance();
			Expr *e = parseExpr();
			auto *m = dynamic_cast<MethodCallExpr *>(e);
			if (!m || (m->method != "recv" && m->method != "send") || (m->method == "recv" && !m->args.empty()) || (m->method == "send" && m->args.size() != 1))
				throw SyntaxError("a `when` case is a channel receive `when ch.recv() as x:` or a send `when ch.send(value):`", t.line, t.col);
			SelCase c{m->method == "send", m->object, m->method == "send" ? m->args[0] : nullptr, "", {}, t};
			if (peek().type == TokenType::IDENTIFIER && peek().value == "as") {
				if (c.isSend)
					throw SyntaxError("a send case binds nothing: write `when ch.send(v): { ... }`", peek().line, peek().col);
				advance();
				consume(TokenType::IDENTIFIER, "Expected a name after 'as'");
				c.binding = tokens[pos - 1].value;
			}
			consume(TokenType::COLON, "Expected ':' after the select case");
			c.body = parseBlock();
			cases.push_back(c);
		} else if (t.type == TokenType::IDENTIFIER && t.value == "after") {
			if (afterE)
				throw SyntaxError("a select has one `after` case", t.line, t.col);
			advance();
			afterE = parseExpr();
			consume(TokenType::COLON, "Expected ':' after the timeout of `after`");
			afterBody = parseBlock();
		} else if (match(TokenType::ELSE)) {
			if (hasElse)
				throw SyntaxError("a select has one `else` case", t.line, t.col);
			consume(TokenType::COLON, "Expected ':' after 'else'");
			elseBody = parseBlock();
			hasElse = true;
		} else
			throw SyntaxError("a select block holds `when` cases, one `after` and one `else` case", t.line, t.col);
	}
	consume(TokenType::RBRACE, "Expected '}' to close the select block");
	if (cases.empty() && !hasElse)
		throw SyntaxError("a select needs at least one `when` case", st.line, st.col);
	if (hasElse && afterE)
		throw SyntaxError("`else` (never waits) cannot be combined with `after` (waits at most that long)", st.line, st.col);
	auto V = [&](const string &n) { return static_cast<Expr *>(setPos(new VarExpr(n), st)); };
	auto call = [&](Expr *obj, const string &name, vector<Expr *> args) { return static_cast<Expr *>(setPos(new MethodCallExpr(obj, name, args), st)); };
	vector<Stmt *> out;
	if (cases.empty()) { // `else` only: a plain block
		vector<Expr *> none;
		return setPos(new IfStmt(new BoolExpr(true), elseBody, {}, {}), st);
	}
	string sel = "__sel" + std::to_string(selectCounter++), idx = sel + "i";
	{
		vector<Expr *> args{setPos(new BoolExpr(hasElse), st), afterE ? afterE : V("None")};
		vector<CopyMode> modes(args.size(), CopyMode::SHALLOW);
		out.push_back(setPos(new LetStmt(sel, setPos(new CallExpr("__select_new", args, modes), st), false, true, AccessLevel::PUBLIC), st));
	}
	for (auto &c : cases) {
		vector<Expr *> args{c.ch};
		if (c.isSend)
			args.push_back(c.val);
		out.push_back(setPos(new ExprStmt(call(V(sel), c.isSend ? "send" : "recv", args)), c.tok));
	}
	out.push_back(setPos(new LetStmt(idx, call(V(sel), "wait", {}), false, true, AccessLevel::PUBLIC), st));
	auto isIdx = [&](int i) { return static_cast<Expr *>(setPos(new BinExpr(V(idx), setPos(new NumberExpr((double)i, false, std::to_string(i)), st), TokenType::STRICT_EQ), st)); };
	vector<Stmt *> first;
	vector<std::pair<Expr *, vector<Stmt *>>> elifs;
	for (size_t i = 0; i < cases.size(); i++) {
		vector<Stmt *> body;
		if (!cases[i].binding.empty())
			body.push_back(setPos(new LetStmt(cases[i].binding, call(V(sel), "value", {setPos(new NumberExpr((double)i, false, std::to_string(i)), st)}), true, true, AccessLevel::PUBLIC), cases[i].tok)); // a received value is read-only in its case
		body.insert(body.end(), cases[i].body.begin(), cases[i].body.end());
		if (i == 0)
			first = body;
		else
			elifs.push_back({isIdx((int)i), body});
	}
	out.push_back(setPos(new IfStmt(isIdx(0), first, elifs, hasElse ? elseBody : afterBody), st));
	return setPos(new IfStmt(new BoolExpr(true), out, {}, {}), st);
}

Stmt *Parser::parseStmt() {
		if (atExtern()) { // `extern "m": { ... }` is rewritten into ordinary tokens (src/parser_extern.cpp) and parsed as such
			expandExtern();
			return parseStmt();
		}
		// `x := v` and `x : T = v` declare like `let`
		if (pos + 2 < tokens.size() && peek().type == TokenType::IDENTIFIER) {
			TokenType n1 = tokens[pos + 1].type, n2 = tokens[pos + 2].type;
			bool typed = n1 == TokenType::COLON &&
							 (n2 == TokenType::AT || n2 == TokenType::CONST || n2 == TokenType::FUNCTION || n2 == TokenType::LAMBDA || n2 == TokenType::CLASS ||
							  (n2 == TokenType::IDENTIFIER && pos + 3 < tokens.size() && (tokens[pos + 3].type == TokenType::LPAREN || tokens[pos + 3].type == TokenType::LBRACKET || tokens[pos + 3].type == TokenType::ASSIGN || tokens[pos + 3].type == TokenType::OR)));
			if (n1 == TokenType::COLON_EQ || typed)
				tokens.insert(tokens.begin() + pos, Token{TokenType::LET, "let", peek().line, peek().col});
		}
		if (peek().type == TokenType::ELSE)
			error("'else' without a matching 'if' (an if-statement can have only one 'else', and it must come last)");
		if (peek().type == TokenType::ELSE_IF)
			error("'elif' without a matching 'if' (an 'elif' must directly follow an 'if' or another 'elif')");
		if (!isReplMode && scopeDepth == 0 && classDepth == 0 && !isAtEnd()) {
			TokenType t = peek().type;
			if (t != TokenType::IMPORT && t != TokenType::LET && t != TokenType::DEFINE && t != TokenType::CLASS) {
				if (t == TokenType::RBRACE)
					error("Unmatched '}': no block is open here; remove it");
				string hint;
				if (t == TokenType::FROM)
					hint = " (to import names write 'import Sin, Cos from Math')";
				else if (t == TokenType::IDENTIFIER && peek().value == "main" && pos + 1 < tokens.size() && tokens[pos + 1].type == TokenType::LPAREN)
					hint = " (`main` is called by itself when the program starts: remove this call)";
				else if (t == TokenType::CONST)
					hint = " (a global constant is written 'let const NAME = value')";
				error("Only 'let', 'define' (functions and classes) and 'import' may appear at the top level of a file; put other statements inside a function such as main()" + hint);
			}
		}
		if (peek().type == TokenType::IDENTIFIER && peek().value == "select" && pos + 2 < tokens.size() && tokens[pos + 1].type == TokenType::COLON && tokens[pos + 2].type == TokenType::LBRACE && !classNames.count("select"))
			return parseSelect();
		if (match(TokenType::SWITCH)) {
			Token t = tokens[pos - 1];
			Expr *target = parseExpr();
			consume(TokenType::COLON, "Expected ':' after switch value");
			consume(TokenType::LBRACE, "Expected '{' to open switch block");
			vector<Case> cases;
			bool expectingMore = true;
			while (match(TokenType::CASE)) {
				if (!expectingMore) {
					Token errTok = tokens[pos - 1];
					throw SyntaxError(
						"Unreachable case: the case before it ends with 'do', which closes the switch. "
						"Write 'case X then do: { ... }' on every case except the last.",
						errTok.line, errTok.col);
				}
				Expr *val = parseExpr();
				if (match(TokenType::THEN)) {
					consume(TokenType::DO, "Expected 'do' after 'then'");
					expectingMore = true;
				} else {
					consume(TokenType::DO,
						"Expected 'do' or 'then do' after case value");
					expectingMore = false;
				}
				consume(TokenType::COLON, "Expected ':' after case declaration");
				cases.push_back({val, parseBlock()});
			}
			consume(TokenType::DEFAULT,
				"Expected 'default' block. Default is required.");
			consume(TokenType::DO, "Expected 'do' after default");
			consume(TokenType::COLON, "Expected ':' after default");
			vector<Stmt *> defaultBody = parseBlock();
			consume(TokenType::RBRACE, "Expected '}' to close switch block");
			return setPos(new SwitchStmt(target, cases, defaultBody), t);
		}
		if (match(TokenType::DELETE)) {
			Token t = tokens[pos - 1];
			Expr *e = parseExpr();
			if (!dynamic_cast<VarExpr *>(e) && !dynamic_cast<IndexExpr *>(e) &&
				 !dynamic_cast<GetExpr *>(e) && !dynamic_cast<OwnershipExpr *>(e)) {
				throw SyntaxError(
					"Invalid delete target. Can only delete variables, indices, or "
					"properties.",
					t.line, t.col);
			}
			return setPos(new DeleteStmt(e), t);
		}
		if (match(TokenType::IMPORT)) {
			Token t = tokens[pos - 1];
			vector<string> symbols;
			auto noAs = [&]() {
				if (peek().type == TokenType::IDENTIFIER && peek().value == "as" && peek().line == tokens[pos - 1].line)
					throw SyntaxError("'as' is not part of the import syntax: a module cannot be renamed", peek().line, peek().col)
						.help("import it as it is (`import Math`, `import \"file.ymm\"`) or pick names with `import Sin from Math`");
			};
			if (peek().type == TokenType::IDENTIFIER || peek().type == TokenType::STAR) {
				string firstWord = advance().value;
				if (peek().type == TokenType::COMMA ||
					 peek().type == TokenType::FROM) {
					symbols.push_back(firstWord);
					while (match(TokenType::COMMA)) {
						consume(TokenType::IDENTIFIER, "Expected function name");
						symbols.push_back(tokens[pos - 1].value);
					}
					consume(TokenType::FROM, "Expected 'from' keyword");
					string libName;
					if (match(TokenType::STRING))
						libName = tokens[pos - 1].value;
					else {
						consume(TokenType::IDENTIFIER, "Expected library name");
						libName = tokens[pos - 1].value;
					}
					noAs();
					for (auto &sy : symbols)
						if (privateAliases.count(sy) && !aliasDefs.count(sy))
							throw SyntaxError("'" + sy + "' is private in the module '" + privateAliases[sy] + "': a `#private:` type name cannot be imported", t.line, t.col).help("make it public in the module (put it after `#public:`)");
					{
						vector<string> keep;
						for (auto &sy : symbols)
							if (!aliasDefs.count(sy) || aliasDefs[sy].module.empty()) keep.push_back(sy); // a type name of that file needs no import at run time
						if (keep.empty()) aliasOnlyImport = true;
						symbols = std::move(keep);
					}
					return setPos(new ImportStmt(libName, symbols), t);
				}
				if (peek().type == TokenType::COLON)
					throw SyntaxError("Expected 'from' after the imported names (write `import Name from " + firstWord + "`)", peek().line, peek().col);
				noAs();
				return setPos(new ImportStmt(firstWord, {}), t);
			} else if (match(TokenType::STRING)) {
				noAs();
				{
					string mp = tokens[pos - 1].value;
					size_t sl = mp.find_last_of("/\\");
					string base = sl == string::npos ? mp : mp.substr(sl + 1);
					if (base.size() > 4 && base.compare(base.size() - 4, 4, ".ymm") == 0)
						modNames.insert(base.substr(0, base.size() - 4));
				}
				return setPos(new ImportStmt(tokens[pos - 1].value, {}), t);
			} else
				throw SyntaxError("Expected library name or identifier after 'import'", t.line, t.col);
		}
		if (peek().type == TokenType::CONST && pos + 1 < tokens.size() && tokens[pos + 1].type == TokenType::IDENTIFIER)
			throw SyntaxError("'const' needs 'let' before it", peek().line, peek().col).help("write `let const " + tokens[pos + 1].value + " = ...`");
		if (match(TokenType::LET)) {
			Token t = tokens[pos - 1];
			vector<string> names;
			vector<bool> consts;
			vector<AccessLevel> accesses;
			vector<Expr *> values;
			vector<std::shared_ptr<TypeSpec>> specs;
			bool isLocked = false;
			bool tagged = false;
			bool acyclicField = false; // `let acyclic self.next: ...` (a promise for the native cycle warning)
			bool weakField = false; // `let weak self.parent: Node | None = None`: `weak` is a contextual keyword (a variable may be called weak)
			bool allConst = false; // `let const a, b = ...`: the `const` of the first name covers every name (31 Dec 2026)
			do {
				bool isConst = allConst;
				AccessLevel access = AccessLevel::PUBLIC;
				if (peek().type == TokenType::IDENTIFIER && (peek().value == "weak" || peek().value == "acyclic") && pos + 2 < tokens.size() && tokens[pos + 1].type == TokenType::IDENTIFIER &&
					 (tokens[pos + 1].value == "self" || tokens[pos + 1].value == "obj") && tokens[pos + 2].type == TokenType::DOT) {
					(peek().value == "weak" ? weakField : acyclicField) = true;
					pos++;
				}
				while (peek().type == TokenType::CONST || peek().type == TokenType::PUBLIC ||
						 peek().type == TokenType::PRIVATE || peek().type == TokenType::PROTECTED) {
					tagged = tagged || peek().type != TokenType::CONST;
					if (match(TokenType::CONST))
						isConst = true;
					else if (match(TokenType::PRIVATE))
						access = AccessLevel::PRIVATE;
					else if (match(TokenType::PROTECTED))
						access = AccessLevel::PROTECTED;
					else if (match(TokenType::PUBLIC))
						access = AccessLevel::PUBLIC;
				}

				const bool constWord = isConst; // (a `const` in the type does not cover the other names)
				consume(TokenType::IDENTIFIER, "Expected variable name");
				std::string name = tokens[pos - 1].value;
				if (match(TokenType::DOT)) {
					consume(TokenType::IDENTIFIER, "Expected property name after '.'");
					string prop = tokens[pos - 1].value;
					if (classDepth == 0) {
						throw SyntaxError("'let " + name + "." + prop + "' only works inside a class body; to set a field of an existing object write '" +
												name + "." + prop + " = ...'",
							t.line, t.col);
					}
					if (name != "self" && name != "obj")
						throw SyntaxError("'let' declares variables, not properties of '" + name + "'", t.line, t.col)
							.help("assign the property instead: " + name + "." + prop + " = ...");
					name += "." + prop;
				} else if (classDepth == 0 && (name == "self" || name == "obj")) {
					throw SyntaxError("'" + name + "' is reserved: it names the current object inside class methods, so it cannot be used as a variable name", t.line, t.col);
				}
				std::shared_ptr<TypeSpec> lspec = nullptr;
				if (peek().type == TokenType::COLON && pos + 1 < tokens.size() && tokens[pos + 1].type != TokenType::ASSIGN) {
					match(TokenType::COLON);
					lspec = parseTypeSpec();
					isLocked = lspec->alts.empty(); // a union may switch between its types
					if (lspec->isConst)
						isConst = true;
				}
				specs.push_back(lspec);
				names.push_back(name);
				consts.push_back(isConst);
				accesses.push_back(access);
				if (names.size() == 1)
					allConst = constWord;
			} while (match(TokenType::COMMA));
			for (size_t k = names.size(); k-- > 0;) // `let u, v: int`: the type covers the untyped names before it
				if (!specs[k] && k + 1 < specs.size() && specs[k + 1])
					specs[k] = specs[k + 1];
			bool hasAssign = false;
			int eqLine = 0, eqCol = 0; // where the `=` of `let x = v` is (strict mode offers `:=`)
				if (peek().type == TokenType::MINUS && peek().line == tokens[pos - 1].line && pos + 1 < tokens.size() &&
					 tokens[pos + 1].type == TokenType::IDENTIFIER)
					error("Variable names cannot contain '-': write 'my_var' instead of 'my-var'");
				if (match(TokenType::COLON_EQ)) {
				isLocked = true;
				hasAssign = true;
			} else if (match(TokenType::ASSIGN)) {
				eqLine = tokens[pos - 1].line;
				eqCol = tokens[pos - 1].col;
				isLocked = false;
				hasAssign = true;
			}
			if (hasAssign) {
				do {
					const size_t from = pos;
					values.push_back(parseExpr());
					for (size_t i = from; names.size() > 1 && i + 2 < pos; i++) // fields are set one after the other (splitLets)
						for (size_t k = 0; k + 1 < values.size() && k < names.size(); k++)
							if (tokens[i + 1].type == TokenType::DOT && names[k] == tokens[i].value + "." + tokens[i + 2].value)
								throw SyntaxError("'" + names[k] + "' is read here after this `let` has set it", tokens[i].line, tokens[i].col)
									.help("write one `let` per field, in the order you mean");
				} while (match(TokenType::COMMA));
			}
			auto canUnpack = [&]() { // one value for several plain names: unpacked at run time
				if (values.size() != 1 || !values[0] || isLocked)
					return false;
				for (size_t k = 0; k < names.size(); k++)
					if (specs[k] || consts[k] != consts[0]) // (const names unpack when all of them are const)
						return false;
				return true;
			};
			if (values.empty())
				for (size_t i = 0; i < names.size(); i++)
					values.push_back(nullptr);
			else if (names.size() != values.size() && !canUnpack()) {
				if (values.size() == 1 && values[0])
					throw SyntaxError("Typed or locked names, or a mix of const and plain names, cannot be unpacked from one value", t.line, t.col)
						.help("unpack into plain names (let a, b = pair), or give one value per name");
				throw SyntaxError("Mismatch in number of variables and values",
					t.line, t.col);
			}
			if (names.size() == 1) {
				checkModuleAlias(values[0], consts[0]);
				modNames.erase(names[0]);
				auto *let = new LetStmt(names[0], values[0], consts[0], isLocked, accesses[0]);
				let->spec = specs[0];
				let->accessExplicit = tagged;
				let->isWeak = weakField;
				let->isAcyclic = acyclicField;
				if (weakField) {
					bool none = false, obj = false;
					if (specs[0])
						for (auto &alt : specs[0]->alts) {
							none = none || alt->base == ValueType::NONE;
							obj = obj || (alt->base == ValueType::INSTANCE && !alt->className.empty());
						}
					if (!none || !obj)
						throw SyntaxError("a `weak` field needs a declared type that holds an object of a class and None", t.line, t.col)
							.help("a weak field reads None once its object is gone: write `let weak self." + names[0].substr(names[0].find('.') + 1) + ": Class | None = None`");
				}
				let->eqLine = eqLine;
				let->eqCol = eqCol;
				return setPos(let, t);
			}
			if (weakField || acyclicField)
				throw SyntaxError("`weak` and `acyclic` take exactly one field: `let weak self.name: Class | None = None`", t.line, t.col);
			bool unpackOne = names.size() != values.size();
			if (unpackOne)
				values.resize(names.size(), nullptr);
			auto *ml = new MultiLetStmt(names, values, consts, isLocked, accesses);
			ml->unpack = unpackOne;
			ml->specs = std::move(specs);
			ml->eqLine = eqLine;
			ml->eqCol = eqCol;
			return setPos(ml, t);
		}
		if (match(TokenType::RETURN)) {
			Token t = tokens[pos - 1];
			Expr *value = nullptr;
			TokenType next = peek().type;
			if (peek().line == t.line && next != TokenType::RBRACE && next != TokenType::LET &&
				 next != TokenType::IF && next != TokenType::FOR &&
				 next != TokenType::WHILE && next != TokenType::DO &&
				 next != TokenType::BREAK && next != TokenType::CONTINUE &&
				 next != TokenType::RETURN && next != TokenType::END) {
				value = parseExpr();
			}
			return setPos(new ReturnStmt(value), t);
		}
		if (match(TokenType::BREAK))
			return setPos(new BreakStmt(), tokens[pos - 1]);
		if (match(TokenType::CONTINUE))
			return setPos(new ContinueStmt(), tokens[pos - 1]);
		if (match(TokenType::SKIP)) {
			Token t = tokens[pos - 1];
			// ruling 8 (2026-12-14): the count must be on the same line; a bare `skip` is `skip 1`
			TokenType next = peek().type;
			Expr *count;
			if (peek().line == t.line && next != TokenType::RBRACE && next != TokenType::LET && next != TokenType::IF && next != TokenType::FOR &&
				 next != TokenType::WHILE && next != TokenType::DO && next != TokenType::BREAK && next != TokenType::CONTINUE &&
				 next != TokenType::RETURN && next != TokenType::END && next != TokenType::SKIP)
				count = parseExpr();
			else {
				count = new NumberExpr(1, false);
				setPos(count, t);
			}
			return setPos(new SkipStmt(count), t);
		}
		bool isNamedFunction = false;
		bool isClass = false;
		if (peek().type == TokenType::DEFINE) {
			int offset = 1;
			if (tokens[pos + offset].type == TokenType::CLASS)
				isClass = true;
			else {
				if (tokens[pos + offset].type == TokenType::CACHED)
					offset++;
				if (tokens[pos + offset].type == TokenType::FUNCTION)
					isNamedFunction = true;
			}
		}
		if (isClass) {
			size_t declFrom = pos;
			Token startTok = advance();
			consume(TokenType::CLASS, "Expected 'class' keyword");
			consume(TokenType::IDENTIFIER, "Expected class name");
			string className = tokens[pos - 1].value;
			string genericName = className;
			vector<string> typeParams;
			vector<std::shared_ptr<TypeSpec>> typeBounds, typeDefaults;
			const std::set<string> tvarsBefore = tvars;
			if (match(TokenType::LBRACKET)) { // define class Stack[T]
				do {
					consume(TokenType::IDENTIFIER, "Expected a type parameter name");
					typeParams.push_back(tokens[pos - 1].value);
					tvars.insert(typeParams.back()); // a default may name an earlier parameter (`[K, V = K]`); dropped again after the list
					typeBounds.push_back(match(TokenType::COLON) ? parseTypeBound() : nullptr); // `[T: int | float]`, `[T: Shape]`, `[T: has __plus__ and __less__]`, `[T: Num]`
					typeDefaults.push_back(match(TokenType::ASSIGN) ? parseTypeSpec(false) : nullptr); // `[K, V = int]`
					if (!typeDefaults.back() && typeDefaults.size() > 1 && typeDefaults[typeDefaults.size() - 2])
						throw SyntaxError("the type parameter '" + typeParams.back() + "' has no default but an earlier one has", tokens[pos - 1].line, tokens[pos - 1].col).help("give it a default too, or move it before the parameters that have one");
				} while (match(TokenType::COMMA));
				consume(TokenType::RBRACKET, "Expected ']' after the type parameters");
				tvars = tvarsBefore;
			}
			bool isInstance = !instName.empty() && declFrom == 0;
			if (isInstance) {
				className = instName;
				typeParams.clear();
			}
			std::set<string> savedTvars = tvars;
			auto savedBounds = tbounds;
			for (size_t bi = 0; bi < typeParams.size(); bi++) {
				tvars.insert(typeParams[bi]);
				if (bi < typeBounds.size() && typeBounds[bi]) tbounds[typeParams[bi]] = typeBounds[bi];
				else tbounds.erase(typeParams[bi]);
			}
			consume(TokenType::COLON, "Expected ':' after class name");
			vector<string> parents;
			vector<vector<std::shared_ptr<TypeSpec>>> parentArgs;
			if (match(TokenType::INHERITS)) {
				do {
					consume(TokenType::IDENTIFIER, "Expected parent class name");
					parents.push_back(tokens[pos - 1].value);
					parentArgs.emplace_back();
					if (match(TokenType::LBRACKET)) // inherits Base[int]
						parentArgs.back() = parseTypeArgs();
				} while (match(TokenType::COMMA));
				consume(TokenType::COLON,
					"Expected ':' after inheritance declaration");
			}
			consume(TokenType::LBRACE, "Expected '{' to open class body");
			classDepth++;
			size_t errorsBefore = errors.size(); // an error inside the body already explains missing blocks
			vector<Stmt *> publicBody;
			vector<Stmt *> privateBody;
			vector<Stmt *> protectedBody;
			bool seenPublic = false;
			bool seenPrivate = false;
			bool seenProtected = false;
			TokenType currentMode = TokenType::END;
			while (!isAtEnd() && peek().type != TokenType::RBRACE) {
				if (match(TokenType::HASHTAG)) {
					if (match(TokenType::PUBLIC)) {
						currentMode = TokenType::PUBLIC;
						seenPublic = true;
					} else if (match(TokenType::PRIVATE)) {
						currentMode = TokenType::PRIVATE;
						seenPrivate = true;
					} else if (match(TokenType::PROTECTED)) {
						currentMode = TokenType::PROTECTED;
						seenProtected = true;
					} else
						error(
							"Expected 'public', 'private', or 'protected' after '#'");
					consume(TokenType::COLON,
						"Expected ':' after access modifier tag");
					continue;
				}
				if (currentMode == TokenType::END) {
					error(
						"All class statements must be inside a #public, #private, "
						"or "
						"#protected block.");
				}
				const Token first = peek();
				Stmt *stmt = parseStmtRecovering(true);
				if (!stmt)
					continue;
				if (stmt->type != StmtType::LET && stmt->type != StmtType::MULTI_LET && stmt->type != StmtType::FUNC && stmt->type != StmtType::CLASS) { // it would never run (ruling of 2 Jan 2027)
					SyntaxError e("only `let` and `define` can stand directly in a class body: this statement would never run", first.line, first.col);
					if (first.value == "static") e.help("a static field has no keyword of its own: `let n: int = 0` directly in a section is one, `let self.n` in `__construct__` is a field of each object");
					else e.help("move it into `__construct__` (it then runs for every new object) or into a method");
					if (errors.size() < 100) errors.push_back(e);
					else droppedErrors++;
					continue;
				}
				if (currentMode == TokenType::PUBLIC)
					pushStmt(publicBody, stmt, true);
				else if (currentMode == TokenType::PRIVATE)
					pushStmt(privateBody, stmt, true);
				else if (currentMode == TokenType::PROTECTED)
					pushStmt(protectedBody, stmt, true);
			}
			consume(TokenType::RBRACE, "Expected '}' to close class body");
			classDepth--;
			if ((!seenPublic || !seenPrivate || !seenProtected) && errors.size() == errorsBefore) {
				throw SyntaxError(
					"Class definition must contain #public, #private, and "
					"#protected "
					"blocks.",
					startTok.line, startTok.col);
			}
			tvars = savedTvars;
			tbounds = savedBounds;
			auto *cls = new ClassStmt(className, parents, publicBody, privateBody, protectedBody);
			if (!ffiStructs.empty() && ffiStructs.count(className)) cls->ffiKey = ffiStructs[className];
			cls->typeParams = typeParams;
			cls->typeBounds = typeBounds;
			cls->typeDefaults = typeDefaults;
			bool anyArgs = false;
			for (auto &pa : parentArgs) anyArgs |= !pa.empty();
			if (anyArgs) cls->parentArgs = std::move(parentArgs);
			if (!typeParams.empty()) cls->gsrc = captureGeneric(declFrom);
			if (isInstance) cls->genericOrigin = genericName;
			return setPos(cls, startTok);
		}
		if (isNamedFunction) {
			size_t declFrom = pos;
			Token defTok = advance();
			bool isCached = false;
			if (match(TokenType::CACHED))
				isCached = true;
			consume(TokenType::FUNCTION, "Expected 'function' keyword");
			consume(TokenType::IDENTIFIER, "Expected function name");
			string fname = tokens[pos - 1].value;
			int fnameLine = tokens[pos - 1].line, fnameCol = tokens[pos - 1].col;
			string genericName = fname;
			vector<string> typeParams;
			vector<std::shared_ptr<TypeSpec>> typeBounds, typeDefaults;
			const std::set<string> tvarsBefore = tvars;
			if (match(TokenType::LBRACKET)) { // define function first[T](...)
				do {
					consume(TokenType::IDENTIFIER, "Expected a type parameter name");
					typeParams.push_back(tokens[pos - 1].value);
					tvars.insert(typeParams.back()); // a default may name an earlier parameter (`[K, V = K]`); dropped again after the list
					typeBounds.push_back(match(TokenType::COLON) ? parseTypeBound() : nullptr); // `[T: int | float]`, `[T: Shape]`, `[T: has __plus__ and __less__]`, `[T: Num]`
					typeDefaults.push_back(match(TokenType::ASSIGN) ? parseTypeSpec(false) : nullptr); // `[K, V = int]`
					if (!typeDefaults.back() && typeDefaults.size() > 1 && typeDefaults[typeDefaults.size() - 2])
						throw SyntaxError("the type parameter '" + typeParams.back() + "' has no default but an earlier one has", tokens[pos - 1].line, tokens[pos - 1].col).help("give it a default too, or move it before the parameters that have one");
				} while (match(TokenType::COMMA));
				consume(TokenType::RBRACKET, "Expected ']' after the type parameters");
				tvars = tvarsBefore;
			}
			bool isInstance = !instName.empty() && declFrom == 0;
			if (isInstance) {
				fname = instName;
				typeParams.clear();
			}
			std::set<string> savedTvars = tvars;
			auto savedBounds = tbounds;
			for (size_t bi = 0; bi < typeParams.size(); bi++) {
				tvars.insert(typeParams[bi]);
				if (bi < typeBounds.size() && typeBounds[bi]) tbounds[typeParams[bi]] = typeBounds[bi];
				else tbounds.erase(typeParams[bi]);
			}
			vector<CaptureSpec> fcaptures;
			bool fHasCaptures = parseCaptureList(fcaptures);
			ValueType retType = ValueType::NOTYPE;
			std::shared_ptr<TypeSpec> returnSpec = nullptr;
			match(TokenType::LPAREN);
			vector<ParamSpec> params;
			bool seenDefault = false;
			bool seenVariadic = false;
			bool seenKwargs = false;
			std::set<string> paramNames;
			if (peek().type != TokenType::RPAREN) {
				do {
					CopyMode mode = CopyMode::SHALLOW;
					bool isConst = false;
					while (true) {
						if (match(TokenType::AT))
							mode = CopyMode::REF;
						else if (match(TokenType::DOLLAR))
							mode = CopyMode::DEEP;
						else if (match(TokenType::CONST))
							isConst = true;
						else
							break;
					}
					bool isVariadic = false;
					bool isKwargs = false;
					if (match(TokenType::POW)) {
						if (seenKwargs)
							error("Cannot have multiple **kwargs.");
						if (seenVariadic) {
						}
						isKwargs = true;
						seenKwargs = true;
					} else if (match(TokenType::STAR)) {
						if (seenVariadic)
							error("Cannot have multiple *args.");
						if (seenKwargs)
							error("*args cannot follow **kwargs.");
						isVariadic = true;
						seenVariadic = true;
					}
					if (!isVariadic && !isKwargs) {
						if (seenVariadic)
							error("Parameter cannot follow *args.");
						if (seenKwargs)
							error("Parameter cannot follow **kwargs.");
					}
					consume(TokenType::IDENTIFIER, "Expected parameter name");
					string pname = tokens[pos - 1].value;
					int pnameLine = tokens[pos - 1].line, pnameCol = tokens[pos - 1].col;
					bool pwritten = false;
					if (!paramNames.insert(pname).second)
						throw SyntaxError("Duplicate parameter name '" + pname + "'", tokens[pos - 1].line, tokens[pos - 1].col);
					std::shared_ptr<TypeSpec> pspec = nullptr;
					bool viaT = false;
					ValueType ptype = ValueType::NOTYPE;
					Expr *defaultExpr = nullptr;
					if (match(TokenType::COLON)) {
						pwritten = true;
						pspec = parseTypeSpec();
						if (isInstance) // a copy of a function for one member of a union parameter
							if (auto u = tsubst.find("__U" + std::to_string(params.size())); u != tsubst.end()) pspec = std::make_shared<TypeSpec>(*u->second);
						TypeSpec *first = pspec->alts.empty() ? pspec.get() : nullptr;
						for (auto &alt : pspec->alts) // a union takes its default from the first alt that has one
							if (!first && !alt->defaults.empty())
								first = alt.get();
						ptype = pspec->alts.empty() ? pspec->base : ValueType::NOTYPE;
						if (first && !first->defaults.empty())
							defaultExpr = first->defaults[0];
						if (pspec->hasRef())
							mode = CopyMode::REF;
						if (pspec->alts.empty() && pspec->isConst)
							isConst = true;
						viaT = pspec->viaTvar();
						if (pspec->isPlain())
							pspec = nullptr;
					}
					if (defaultExpr == nullptr && match(TokenType::ASSIGN)) {
						if (isVariadic || isKwargs)
							error("Variadic/Kwargs cannot have default values.");
						defaultExpr = parseExpr();
						seenDefault = true;
					}
					if (!isVariadic && !isKwargs && !defaultExpr && seenDefault) {
						error("Non-default parameter '" + pname +
								"' cannot follow default parameters.");
					}
					params.push_back({pname, mode, ptype, defaultExpr, nullptr, isConst,
						isVariadic, isKwargs, pspec, pnameLine, pnameCol, pwritten});
					params.back().viaTvar = viaT;
				} while (match(TokenType::COMMA));
			}
			consume(TokenType::RPAREN, "Expected ')' after function parameters");
			bool retConst = false;
			bool retRef = false;
			vector<Expr *> retArgs;
			bool retWritten = false;
			bool retNeedsReturn = false;
			string retText;
			if (match(TokenType::ARROW)) {
				retWritten = true;
				while (true) {
					if (match(TokenType::CONST))
						retConst = true;
					else if (match(TokenType::AT))
						retRef = true;
					else
						break;
				}
				std::shared_ptr<TypeSpec> rspec = parseTypeSpec();
				retText = rspec->str();
				if (retText.size() > 2 && retText.compare(retText.size() - 2, 2, "()") == 0)
					retText.resize(retText.size() - 2); // `-> int` is stored as `int()`
				{ // a declared result that is not None and has no written default value (`-> int(5)` says what falling off the end gives)
					bool anyNone = false, anyDefault = !rspec->defaults.empty(), anyAny = false;
					if (rspec->alts.empty()) { anyNone = rspec->base == ValueType::NONE; anyAny = rspec->base == ValueType::NOTYPE; }
					for (auto &alt : rspec->alts) { if (alt->base == ValueType::NONE) anyNone = true; if (alt->base == ValueType::NOTYPE) anyAny = true; if (!alt->defaults.empty()) anyDefault = true; }
					retNeedsReturn = !anyNone && !anyAny && !anyDefault;
				}
				TypeSpec *rfirst = rspec->alts.empty() ? rspec.get() : nullptr;
				for (auto &alt : rspec->alts)
					if (!rfirst && !alt->defaults.empty())
						rfirst = alt.get();
				retType = rspec->alts.empty() ? rspec->base : ValueType::NOTYPE;
				if (rfirst)
					retArgs = rfirst->defaults;
				if (rspec->alts.empty() && rspec->isRef)
					retRef = true;
				if (rspec->alts.empty() && rspec->isConst)
					retConst = true;
				if (!rspec->isPlain())
					returnSpec = rspec;
			}
			consume(TokenType::COLON, "Expected ':' after function signature");
			if (classDepth == 0) gUserDeclared.insert(fname);
			if (classDepth == 0) { // remember which parameters are `@x` so a plain call `f(n)` can bind a reference
				auto &marks = gRefParams[fname];
				if (marks.size() < params.size())
					marks.resize(params.size());
				for (size_t k = 0; k < params.size(); k++)
					if (params[k].mode == CopyMode::REF && !params[k].isVariadic && !params[k].isKwargs)
						marks[k] = true;
			}
			vector<Stmt *> body = parseBlock();
			if (checkFallOff && retNeedsReturn && fname != "__construct__" && fname != "__destruct__" && !blockLeaves(body))
				throw SyntaxError("'" + fname + "' is declared `-> " + retText + "` but can reach its end without returning a value", fnameLine, fnameCol)
					.help("every path must `return` a value, `throw`, or loop forever; a function that returns nothing is written `-> None`");
			tvars = savedTvars;
			tbounds = savedBounds;
			auto *fn = new FuncStmt(fname, params, retArgs, body, retType, retConst, isCached, retRef);
			fn->typeParams = typeParams;
			fn->typeBounds = typeBounds;
			fn->typeDefaults = typeDefaults;
			bool unionParam = false;
			if (keepUnionSrc && classDepth == 0)
				for (auto &p : params) unionParam = unionParam || (p.spec && !p.spec->alts.empty());
			if (!typeParams.empty() || unionParam) fn->gsrc = captureGeneric(declFrom);
			if (isInstance) fn->genericOrigin = genericName;
			fn->captures = std::move(fcaptures);
			fn->hasCaptures = fHasCaptures;
			fn->returnSpec = std::move(returnSpec);
			if (!ffiKeys.empty() && body.size() == 1 && body[0]->type == StmtType::RETURN) {
				auto *rs = static_cast<ReturnStmt *>(body[0]);
				auto it = ffiKeys.find(fname);
				if (it != ffiKeys.end() && rs->value && rs->value->type == ExprType::CALL && static_cast<CallExpr *>(rs->value)->name == "__ffi_call")
					fn->ffiKey = it->second;
			}
			fn->retWritten = retWritten;
			fn->nameLine = fnameLine;
			fn->nameCol = fnameCol;
			return setPos(fn, defTok);
		}
		if (match(TokenType::WHILE)) {
			Token t = tokens[pos - 1];
			Expr *cond = parseExpr();
			Stmt *asLet = parseAsBinding(cond);
			consume(TokenType::DO, "Expected 'do' after while condition");
			consume(TokenType::COLON, "Expected ':' after do");
			vector<Stmt *> body = parseBlock();
			if (asLet)
				body.insert(body.begin(), asLet);
			return setPos(new WhileStmt(cond, body), t);
		}
		if (match(TokenType::DO)) {
			Token t = tokens[pos - 1];
			consume(TokenType::COLON, "Expected ':' after do");
			vector<Stmt *> body = parseBlock();
			consume(TokenType::WHILE, "Expected 'while' after do block");
			Expr *cond = parseExpr();
			return setPos(new DoWhileStmt(body, cond), t);
		}
		if (match(TokenType::FOR)) {
			Token t = tokens[pos - 1];
			bool isCStyle = false;
			if (peek().type == TokenType::LET || peek().type == TokenType::OMIT)
				isCStyle = true;
			else {
				int look = 0;
				while (tokens[pos + look].type == TokenType::IDENTIFIER ||
						 tokens[pos + look].type == TokenType::COMMA || tokens[pos + look].type == TokenType::AT ||
						 tokens[pos + look].type == TokenType::CONST) {
					look++;
				}
				if (tokens[pos + look].type != TokenType::IN)
					isCStyle = true;
			}
			if (!isCStyle) {
				vector<string> loopVars;
				vector<bool> refs, consts;
				do {
					bool r = false, c = false;
					while (true) {
						if (match(TokenType::AT))
							r = true;
						else if (match(TokenType::CONST))
							c = true;
						else
							break;
					}
					consume(TokenType::IDENTIFIER, "Expected loop variable");
					loopVars.push_back(tokens[pos - 1].value);
					refs.push_back(r);
					consts.push_back(c);
				} while (match(TokenType::COMMA));
				if (loopVars.size() > 7)
					throw SyntaxError("A for loop takes at most 7 loop variables", t.line, t.col);
				consume(TokenType::IN, "Expected 'in' after loop variables");
				vector<Expr *> collections;
				do {
					collections.push_back(parseExpr());
				} while (match(TokenType::COMMA));
				consume(TokenType::DO, "Expected 'do'");
				consume(TokenType::COLON, "Expected ':'");
				vector<Stmt *> body = parseBlock();
				auto *fe = new ForEachStmt(loopVars, collections, body);
				fe->isRef = std::move(refs);
				fe->isConst = std::move(consts);
				return setPos(fe, t);
			}
			vector<Stmt *> inits;
			if (!match(TokenType::OMIT)) {
				if (match(TokenType::LET)) {
					bool isMultiMode = false;
					if (tokens[pos].type == TokenType::IDENTIFIER &&
						 tokens[pos + 1].type == TokenType::COMMA) {
						isMultiMode = true;
					}

					if (isMultiMode) {
						vector<string> names;
						do {
							consume(TokenType::IDENTIFIER, "Expected variable name");
							names.push_back(tokens[pos - 1].value);
						} while (match(TokenType::COMMA));
						bool isLocked = false;
						if (match(TokenType::COLON_EQ)) {
							isLocked = true;
						} else {
							consume(TokenType::ASSIGN, "Expected '=' or ':=' after variable names");
						}
						vector<Expr *> values;
						do {
							values.push_back(parseExpr());
						} while (match(TokenType::COMMA));
						if (names.size() != values.size()) {
							error("Mismatch: " + std::to_string(names.size()) +
									" variables but " + std::to_string(values.size()) +
									" values.");
						}
						for (size_t k = 0; k < names.size(); k++) {
							inits.push_back(
								new LetStmt(names[k], values[k], false, isLocked, AccessLevel::PUBLIC));
						}
					} else {
						do {
							consume(TokenType::IDENTIFIER, "Expected variable name");
							string name = tokens[pos - 1].value;
							Expr *val = nullptr;
							bool isLocked = false;
							if (match(TokenType::COLON_EQ)) {
								isLocked = true;
								val = parseExpr();
							} else if (match(TokenType::ASSIGN)) {
								val = parseExpr();
							} else {
								val = new NumberExpr(0, false);
							}
							inits.push_back(new LetStmt(name, val, false, isLocked, AccessLevel::PUBLIC));
						} while (match(TokenType::COMMA));
					}
				} else {
					do {
						inits.push_back(parseForStep());
					} while (match(TokenType::COMMA));
				}
			}
			consume(TokenType::IF, "Expected 'if' in for loop");
			Expr *condition = nullptr;
			if (!match(TokenType::OMIT)) {
				condition = parseExpr();
			}
			vector<Stmt *> steps;
			if (match(TokenType::THEN)) {
				if (!match(TokenType::OMIT)) {
					do {
						steps.push_back(parseForStep());
					} while (match(TokenType::COMMA));
				}
				consume(TokenType::DO, "Expected 'do' after loop steps");
			} else {
				consume(TokenType::DO, "Expected 'do' after loop condition");
			}
			consume(TokenType::COLON, "Expected ':'");
			vector<Stmt *> body = parseBlock();

			return setPos(new ForStmt(inits, condition, steps, body), t);
		}
		if (match(TokenType::ASSERT)) {
			Token t = tokens[pos - 1];
			Expr *condition = parseExpr();
			Expr *message = nullptr;
			if (match(TokenType::COMMA))
				message = parseExpr();
			return setPos(new AssertStmt(condition, message), t);
		}
		if (match(TokenType::IF)) {
			Token t = tokens[pos - 1];
			if (peek().type == TokenType::COLON)
				error("'if' needs a condition before ':'");
			if (pos >= 2 && tokens[pos - 2].line == t.line) { // `let r = a if c` with no else: the `if` after a value starts no statement
				TokenType before = tokens[pos - 2].type;
				if (before == TokenType::IDENTIFIER || before == TokenType::NUMBER || before == TokenType::STRING || before == TokenType::RPAREN || before == TokenType::RBRACKET || before == TokenType::TRUE || before == TokenType::FALSE)
					throw SyntaxError("A conditional expression needs 'else' (value if condition else other)", t.line, t.col);
			}
			Expr *cond = parseExpr();
			if (peek().type == TokenType::ASSIGN) {
				SyntaxError e("Expected ':' after the if condition; '=' assigns and cannot be used as a condition", peek().line, peek().col);
				e.label = "found '='";
				throw e.help("to compare, write `===` (same value) or `==` (both truthy or both falsy)");
			}
			Stmt *asLet = parseAsBinding(cond);
			consume(TokenType::COLON, "Expected ':' after the if condition");
			vector<Stmt *> body = parseBlock();
			if (asLet)
				body.insert(body.begin(), asLet);
			vector<std::pair<Expr *, vector<Stmt *>>> elifs;
			while (match(TokenType::ELSE_IF)) {
				if (peek().type == TokenType::COLON)
					error("'elif' needs a condition before ':'");
				Expr *ec = parseExpr();
				Stmt *asBind = parseAsBinding(ec);
				consume(TokenType::COLON, "Expected ':' after the elif condition");
				elifs.push_back({ec, parseBlock()});
				if (asBind)
					elifs.back().second.insert(elifs.back().second.begin(), asBind);
			}
			vector<Stmt *> elseBody;
			if (match(TokenType::ELSE)) {
				if (peek().type != TokenType::IF) // 'else if' is still accepted without a colon
					consume(TokenType::COLON, "Expected ':' after 'else'");
				elseBody = parseBlock();
			}
			return setPos(new IfStmt{cond, body, elifs, elseBody}, t);
		}
		if (match(TokenType::TRY)) {
			Token t = tokens[pos - 1];
			consume(TokenType::COLON, "Expected ':' after try");
			vector<Stmt *> tryBody = parseBlock();
			vector<CatchBlock> catches;
			bool expectingMore = true;
			while (match(TokenType::CATCH)) {
				if (!expectingMore) {
					error(
						"Unreachable catch block: the catch before it ends with 'do', which closes the try. "
						"To chain several catches, write 'catch X then do: { ... }' on every catch except the last.");
				}
				Token catchTok = tokens[pos - 1];
				vector<string> types;
				do {
					if (peek().type == TokenType::LPAREN)
						throw SyntaxError("Expected error type (write several types without parentheses: catch ValueError, TypeError as e do: { ... })", peek().line, peek().col);
					consume(TokenType::IDENTIFIER, "Expected error type");
					types.push_back(tokens[pos - 1].value);
				} while (match(TokenType::COMMA));
				string binding;
				// `as` is contextual: it stays a valid identifier everywhere else
				if (peek().type == TokenType::IDENTIFIER && peek().value == "as") {
					advance();
					binding = consume(TokenType::IDENTIFIER, "Expected a name after 'as' (catch ValueError as e do: ...)").value;
				}
				if (match(TokenType::THEN)) {
					consume(TokenType::DO, "Expected 'do' after 'then'");
					expectingMore = true;
				} else {
					consume(TokenType::DO,
						"Expected 'do' or 'then do' after catch types");
					expectingMore = false;
				}
				consume(TokenType::COLON, "Expected ':'");
				catches.push_back({types, parseBlock(), binding, catchTok.line, catchTok.col});
			}
			if (expectingMore && !catches.empty()) {
				error("Expected another 'catch' block after 'then do'.");
			}
			vector<Stmt *> elseBody;
			bool hasElse = false, hasFinally = false;
			if (match(TokenType::ELSE)) {
				hasElse = true;
				consume(TokenType::DO, "Expected 'do' after else");
				consume(TokenType::COLON, "Expected ':'");
				elseBody = parseBlock();
			}
			vector<Stmt *> finallyBody;
			if (match(TokenType::FINALLY)) {
				hasFinally = true;
				consume(TokenType::DO, "Expected 'do' after finally");
				consume(TokenType::COLON, "Expected ':'");
				finallyBody = parseBlock();
			}
			if (hasElse && peek().type == TokenType::CATCH)
				error("'else' must come after the last 'catch' block");
			if (hasElse && peek().type == TokenType::ELSE)
				error("only one 'else' is allowed after a try");
			if (hasFinally && peek().type == TokenType::FINALLY)
				error("only one 'finally' is allowed after a try");
			if (hasFinally && (peek().type == TokenType::CATCH || peek().type == TokenType::ELSE))
				error("'finally' must be the last block of a try");
			if (catches.empty() && (!hasFinally || hasElse))
				throw SyntaxError(hasElse ? "'else' after 'try' needs at least one 'catch' block" : "'try' needs at least one 'catch' or a 'finally' block", t.line, t.col)
					.help("add `catch Error do: { ... }` after the try block");
			return setPos(new TryStmt(tryBody, catches, elseBody, finallyBody), t);
		}
		if (match(TokenType::THROW)) {
			Token t = tokens[pos - 1];
			// `throw Type, message` or `throw <error instance>` (e.g. throw HttpError("x", 404), or a caught `e`)
			if (peek().type == TokenType::IDENTIFIER && pos + 1 < tokens.size() && tokens[pos + 1].type == TokenType::COMMA) {
				Token typeTok = advance();
				advance();
				Expr *msg = parseExpr();
				if (findErrorType(typeTok.value))
					return setPos(new ThrowStmt(typeTok.value, msg), t);
				// a user error class: `throw HttpError, "msg"` is `throw HttpError("msg")`
				vector<CopyMode> modes{CopyMode::SHALLOW};
				return setPos(new ThrowStmt("", setPos(new CallExpr(typeTok.value, {msg}, modes), typeTok)), t);
			}
			Expr *err = parseExpr();
			return setPos(new ThrowStmt("", err), t);
		}
		Token firstTok = peek();
		Expr *e = parseExpr();
		if (match(TokenType::COMMA)) {
			Token t = tokens[pos - 1];
			checkAssignTarget(e, firstTok.line, firstTok.col);
			if (!dynamic_cast<VarExpr *>(e))
				throw SyntaxError("Multiple assignment only works with plain variable names", firstTok.line, firstTok.col);
			vector<Expr *> targets;
			targets.push_back(e);
			do {
				Token tt = peek();
				targets.push_back(parseExpr());
				if (!dynamic_cast<VarExpr *>(targets.back()))
					throw SyntaxError("Multiple assignment only works with plain variable names", tt.line, tt.col);
			} while (match(TokenType::COMMA));
			consume(TokenType::ASSIGN, "Expected '=' in multi-assignment");
			vector<Expr *> values;
			do {
				values.push_back(parseExpr());
			} while (match(TokenType::COMMA));
			bool unpackOne = targets.size() != values.size() && values.size() == 1;
			if (targets.size() != values.size() && !unpackOne)
				throw SyntaxError("Mismatch in number of targets and values",
					t.line, t.col);
			auto *ma = new MultiAssignStmt(targets, values);
			ma->unpack = unpackOne;
			return setPos(ma, t);
		}
		if (peek().type == TokenType::BITWISE_NOT_EQ)
			error("'!!=' is not an operator: write 'a = !!a' instead");
		if (match(TokenType::COLON_EQ) || match(TokenType::ASSIGN) || match(TokenType::PLUS_EQ) ||
			 match(TokenType::MINUS_EQ) || match(TokenType::STAR_EQ) ||
			 match(TokenType::DIV_EQ) || match(TokenType::MOD_EQ) ||
			 match(TokenType::FLOOR_DIV_EQ) || match(TokenType::POW_EQ) ||
			 match(TokenType::AND_EQ) || match(TokenType::OR_EQ) ||
			 match(TokenType::XOR_EQ) || match(TokenType::BITWISE_AND_EQ) ||
			 match(TokenType::BITWISE_OR_EQ) || match(TokenType::BITWISE_XOR_EQ) ||
			 match(TokenType::BITWISE_SHL_EQ) ||
			 match(TokenType::BITWISE_SHR_EQ)) {
			Token op = tokens[pos - 1];
			checkAssignTarget(e, firstTok.line, firstTok.col);
			Expr *rhs = parseExpr();
			bool lock = op.type == TokenType::COLON_EQ && dynamic_cast<GetExpr *>(e);
			if (op.type == TokenType::COLON_EQ)
				op.type = TokenType::ASSIGN;
			if (op.type == TokenType::ASSIGN)
				checkModuleAlias(rhs, false);
			auto *as = new AssignStmt(e, op.type, rhs);
			as->lockType = lock;
			return setPos(as, op);
		}
		if (match(TokenType::INCREMENT)) {
			Token op = tokens[pos - 1];
			if (!dynamic_cast<VarExpr *>(e) && !dynamic_cast<IndexExpr *>(e) &&
				 !dynamic_cast<GetExpr *>(e)) {
				throw SyntaxError("++ requires assignable expression", op.line,
					op.col);
			}
			return setPos(new AssignStmt(e, TokenType::PLUS_EQ,
								  setPos(new NumberExpr(1, false), op)),
				op);
		}
		if (match(TokenType::DECREMENT)) {
			Token op = tokens[pos - 1];
			if (!dynamic_cast<VarExpr *>(e) && !dynamic_cast<IndexExpr *>(e) &&
				 !dynamic_cast<GetExpr *>(e)) {
				throw SyntaxError("-- requires assignable expression", op.line,
					op.col);
			}
			return setPos(new AssignStmt(e, TokenType::MINUS_EQ,
								  setPos(new NumberExpr(1, false), op)),
				op);
		}
		Stmt *s = new ExprStmt(e);
		s->line = e->line;
		s->col = e->col;
		return s;
	}

const char *typeName(ValueType t) {
	switch (t) {
	case ValueType::INT: return "int";
	case ValueType::BIGINT: return "int";
	case ValueType::FLOAT: return "float";
	case ValueType::BOOL: return "bool";
	case ValueType::STRING: return "string";
	case ValueType::LIST: return "list";
	case ValueType::BYTES: return "bytes";
	case ValueType::DICT: return "dict";
	case ValueType::PAIRED: return "pair";
	case ValueType::SLICE: return "slice";
	case ValueType::SET: return "set";
	case ValueType::TUPLE: return "tuple";
	case ValueType::RANGE: return "range";
	case ValueType::VECTOR: return "vector";
	case ValueType::FUNCTION: return "function";
	case ValueType::NATIVE_FUNCTION: return "function";
	case ValueType::INSTANCE: return "object";
	case ValueType::CLASS: return "class";
	case ValueType::NONE: return "None";
	case ValueType::FILE: return "file";
	case ValueType::NOTYPE: return "NoType";
	case ValueType::FIXED: return "fixed-width number";
	case ValueType::REFERENCE: return "reference";
	default: return "value";
	}
}

bool TypeSpec::hasRef() const {
	if (isRef)
		return true;
	for (const auto &a : alts)
		if (a->isRef)
			return true;
	return false;
}

string TypeSpec::storeText() const {
	if (!isMatrix())
		return str();
	const auto &row = *args[0];
	return "stack_array[" + (row.isMatrix() ? row.storeText() : "stack_array[" + row.args[0]->str() + "]") + "]";
}

string TypeSpec::str() const {
	string out;
	if (isJson)
		return string(isConst ? "const " : "") + (isRef ? "@" : "") + "json";
	for (size_t i = 0; i < alts.size(); i++)
		out += (i ? "|" : "") + alts[i]->str();
	if (!alts.empty())
		return out;
	if (isConst)
		out += "const ";
	if (isRef)
		out += '@';
	if (base == ValueType::CLASS) // `class[Shape]` is written class()[Shape], so that the text parses back
		return out + "class()" + (className.empty() ? "" : "[" + className + "]");
	out += !className.empty() ? className : base == ValueType::FIXED ? fwName(fw) + string("()") : (base == ValueType::BIGINT ? "bigint" : typeName(base)) + string("()");
	if (!args.empty()) {
		out += '[';
		for (size_t i = 0; i < args.size(); i++)
			out += (i ? ", " : "") + args[i]->str();
		out += variadic ? ", ...]" : "]";
	}
	if (hasSig) {
		out += "[(";
		for (size_t i = 0; i < fnParams.size(); i++)
			out += (i ? ", " : "") + fnParams[i]->str();
		out += ") -> " + (fnRet ? fnRet->str() : string("NoType()")) + "]";
	}
	return out;
}

std::shared_ptr<TypeSpec> parseTypeSpecText(const string &text) {
	std::unordered_map<std::string, std::string> noMacros; // -D names do not apply inside f-strings or type text
	vector<Token> toks = tokenize(text, noMacros);
	Parser p(toks);
	p.anyClassType = true;
	return p.parseTypeSpec();
}
