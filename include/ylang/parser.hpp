#pragma once
#ifndef YLANG_PARSER_HPP
#define YLANG_PARSER_HPP
#include "ast.hpp"
#include <map>
#include <memory>
#include <set>
bool blockLeaves(const vector<Stmt *> &body); // control never runs off the end of this block (return, throw, exit, an endless loop, every branch of an if / try / switch)
class Parser {
	std::set<string> modNames; // names bound by `import "f.ymm"`: a module is aliased only as `let const d = @mod`
	void checkModuleAlias(Expr *val, bool constAlias);
	vector<Token> &tokens;
	size_t pos = 0;
	bool allowGT = true; // false directly inside a vector literal `<a, b>`: its `>` closes the literal
	int classDepth = 0;
	int scopeDepth = 0;
	int nestDepth = 0; // parseExpr/parseBlock nesting, capped so deep source gives a SyntaxError instead of a stack overflow
	std::set<string> classNames; // `define class X` seen anywhere in the tokens: X is usable as a type
	std::set<string> genericNames; // `define class X[T]` / `define function f[T]` seen anywhere: `X[int]` in an expression names type arguments
	std::map<string, std::shared_ptr<TypeSpec>> tbounds; // constraints of those type parameters (`[T: int | float]`)
	std::map<string, std::shared_ptr<TypeSpec>> constraintDefs; // generics 5: `#constraint Num = has __plus__, __minus__` (found before parsing, so a use may come first)
	std::shared_ptr<TypeSpec> parseConstraintBody();
	void parseHasItem(TypeSpec &s);
	std::set<string> seenConstraints;
	// generics 7: `define type Name[P] = <type or constraint>`: a type is its tokens (parsed again at each use), a constraint is in constraintDefs
	std::map<string, AliasDef> aliasDefs; // "Name", and "m.Name" for `import "m.ymm"`
	std::set<string> constraintOnly;		  // names of `define type` lines whose right side is a constraint (`has`, `not`, `and`): only `[T: Name]`
	std::vector<string> aliasStack;			  // the names being expanded (a cycle is an error)
	std::map<string, std::shared_ptr<TypeSpec>> asubst; // expanding an alias: its parameters
	std::shared_ptr<TypeSpec> expandAlias(const string &key, const Token &at);
	void collectAliases(const vector<Token> &toks, const string &module, const std::set<string> *wanted, bool all, const string &prefix);
	bool isAliasLine(size_t i) const;
public:
	struct OldConstraint { int line, col; string name; vector<std::pair<int, int>> commas; }; // a `#constraint` line: `ymm fix` rewrites it to `define type`
	vector<OldConstraint> oldConstraints;
private:
	std::map<string, string> privateAliases; // imported `#private:` type names -> module
	bool aliasOnlyImport = false;				 // the import statement just parsed named only type names: it is no statement
	std::shared_ptr<TypeSpec> parseAliasBody(const AliasDef &d, const string &key, const std::map<string, std::shared_ptr<TypeSpec>> &args, bool asBound);
	void checkAliasName(const Token &name);
	void parseConstraintLine(); // `#constraint Name = ...` at the top level
	std::set<string> tvars;		  // the type parameters of the generic declaration being parsed
	std::map<string, std::shared_ptr<TypeSpec>> tsubst; // making an instance: type parameter -> the type it is bound to
	string instName;				  // making an instance: the name of the declaration
	std::vector<std::shared_ptr<TypeSpec>> parseTypeArgs(); // after `[`: `int, str]`
	std::shared_ptr<GenericSrc> captureGeneric(size_t from);
	std::map<string, string> ffiKeys; // function name -> FFI declaration key, for the functions an `extern` block was rewritten into (src/parser_extern.cpp)
	std::map<string, string> ffiStructs; // class name -> extern struct key
	bool atExtern();
	void expandExtern();
	void expandExternStruct(size_t start, const Token &ext);

 public:
	bool keepUnionSrc = false; // the native pass over union parameters: top-level functions with one keep their tokens (src/strict_union_copies.cpp)
	bool anyClassType = false; // loading saved type text: any unknown name is a class

 private:

 public:
	bool isReplMode = false;
	vector<LangError> errors; // syntax errors recovered from, in source order
	int droppedErrors = 0;	 // errors past the cap of 100, not recorded
	void synchronize(bool inBlock = false, size_t stmtStart = SIZE_MAX);
	Stmt *parseStmtRecovering(bool inBlock = false);

 private:
	[[noreturn]] void error(const string &message);
	Token consume(TokenType type, const string &message);
	template <typename T>
	T *setPos(T *node, const Token &t) {
		node->line = t.line;
		node->col = t.col;
		return node;
	}

 public:
	Parser(vector<Token> &t);
	bool checkFallOff = true; // a declared result type needs a return on every path (a #mode=strict file gets the strict checker's own message instead)
	bool moduleFile = true; // the file has `#module`: top-level `#public:` / `#private:` sections are allowed (callers that know the pragma set it)
	std::set<string> privateNames; // top-level names declared under `#private:` (a module hides them from its importers)
	bool topPrivate = false;		  // the current top-level section is `#private:`
	bool strictFile = false; // the file is #mode=strict: an extern block declares its C varargs with a typed *args
	bool isAtEnd();
	int parseSpawnPriority();
	Token &peek();
	Token &advance();
	bool match(TokenType t);
	Expr *parseExpr(bool inVector = false);
	Expr *parsePercentArg(); // `%name = value` in a call: the named argument (BinExpr COLON, argForm '%')
	Expr *parseTernary();
	Expr *parseRange();
	vector<Stmt *> parseBlock();
	Stmt *parseAsBinding(Expr *cond); // `if v is int as n:`: the binding `let n = v`, or nullptr when no `as` follows
	Expr *parseOr();
	Expr *parseXor();
	Expr *parseAnd();
	Expr *parseBitwiseOr();
	Expr *parseBitwiseXor();
	Expr *parseBitwiseAnd();
	Expr *parseCompare();
	Expr *parseShift();
	Expr *parseAdd();
	Expr *parseMul();
	Expr *parsePower();
	Expr *parseUnary();
	static bool hasFwSuffix(const string &v);
	Expr *fixedLiteral(const string &text, const Token &tok);
	Expr *parseFString();
	Expr *parsePrimary();
	bool parseCaptureList(vector<CaptureSpec> &out); // `<<@a, $b, c, *>>` after `function` / the function name; false when there is none
	void parseCompClauses(string &varName, Expr *&iterable, Expr *&filter, vector<CompClause> &rest);
	Stmt *parseForStep();
	bool singleAlt = false; // the next parseTypeSpec reads one alternative only (`x is list[int] or y`: the `or` is not a union)
	std::shared_ptr<TypeSpec> parseTypeSpec(bool topLevel = true, bool elemConst = false);
	std::shared_ptr<TypeSpec> parseTypeBound(); // generics 4: `T: int | float`, `T: Shape`, `T: has __plus__ and __less__`
	ValueType typeNameToValueType(const string &t, const Token &at);
	Stmt *parseStmt();
	Stmt *parseSelect(); // `select: { when ch.recv() as x: {...} when ch.send(v): {...} after 2.5: {...} else: {...} }` (concurrency)
	int selectCounter = 0;
	// a generic declaration parsed again with its type parameters bound (tsubst) and renamed to `name`: an ordinary declaration
	static Stmt *instantiate(const GenericSrc &src, const std::map<string, std::shared_ptr<TypeSpec>> &bound, const string &name);
};
// -------------------- RUNTIME -------------------

#endif // YLANG_PARSER_HPP
