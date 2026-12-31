#pragma once
// Internal header of the C++ transpiler (src/transpiler/*.cpp): what the files share. Not part of the public interface
// (include/ylang/transpiler.hpp holds CppTranspiler itself).
#include <climits>
#include <set>
#include <map>
#include "ylang/transpiler.hpp"
#include "lexer.hpp"
#include "ylang/compiler.hpp"
#include <functional>
#include <iostream>
#include "if_chain.hpp"

using namespace std;

// file-level state shared by the files (defined where it is used most)
extern std::set<std::string> g_globalNames;
extern bool g_constToRef;
extern std::set<std::string> g_fnNames;
extern std::string g_curFuncName;
extern std::vector<std::pair<int, bool>> g_openSwitches;
extern int g_switchCounter;
extern std::unordered_map<Stmt *, std::string> g_funcKey;
extern std::string g_ckName;
extern bool g_usesPos;
extern NumberExpr g_loopInit;

// helpers
std::string cppStr(const std::string &s);
std::string serializeValue(const Value &val);
std::string cppParam(const ParamSpec &p);
std::string letValue(Expr *value, const std::string &code);
bool lenBuiltin(CppTranspiler *t, const CallExpr *c);
std::string specRef(const std::string &text);
bool hasCall(Expr *e);
bool hasIncDec(Expr *e);
extern CppTranspiler *g_curTranspiler;
bool tempObject(Expr *e);
bool genericUserCall(CppTranspiler *t, const CallExpr *call);
bool bodyNeedsScope(CppTranspiler *t, const std::vector<Stmt *> &body, const std::vector<std::string> &loopVars = {});
bool compTakesRef(CppTranspiler *t, const CompExpr *c); // is `@` taken of the variable of a comprehension with one variable?
bool isNativeType(const std::string &t);
std::string baseCppType(std::string t);
std::string joinType(const std::string &a, const std::string &b);
TokenType compoundOp(TokenType op);
std::string compoundCall(TokenType op, const std::string &cur, const std::string &val);
bool intLiteral(NumberExpr *n);
bool constFits(const std::shared_ptr<TypeSpec> &spec, Expr *v);
bool simpleCompExpr(Expr *e);
std::string funcKeyOf(FuncStmt *f);
void inheritRefSpec(CppTranspiler *t, LetStmt *let);
bool mayHaveEffects(Expr *e);
std::string asDouble(const std::string &code, const std::string &type);
std::string ckCall(const char *op, const std::string &L, const std::string &R);
bool rangeLoopShape(const ForEachStmt *f);
bool containsReturn(const std::vector<Stmt *> &stmts);
bool hasPlainThrow(const std::vector<Stmt *> &stmts);
bool containsDelete(const std::vector<Stmt *> &stmts);
void collectBoundNames(const std::vector<Stmt *> &stmts, std::set<std::string> &out);
bool wantsPosExpr(Expr *e);
std::string barOpCode(bool isOr, const std::string &left, const std::string &right); // `a | b` / `a & b` (and `|=` / `&=`): union / intersection of two sets, else `or` / `and`
std::string importModuleName(const std::string &path);

template <class P>
inline std::string dfltEnv(const std::vector<P> &ps, size_t i, const char *base, int prefix) {
	std::string names = prefix ? "\"self\", \"obj\"" : "";
	for (size_t k = 0; k < i; k++) names += (names.empty() ? "" : ", ") + std::string("\"") + ps[k].name + "\"";
	return std::string("__y_dflt_env(") + base + ", {" + names + "}, _pa)";
}
