// D159: a typed flat collection parameter (`xs: list[int]`) the body provably only reads. The VM then skips the per-call shallow copy.
// The proof is deliberately small: every use of the name must be one of the listed read-only forms, and the body may call nothing
// except a few built-ins (so nothing can change the caller's list while the function runs). Anything else keeps the copy.
// An operator method or __str__ runs without a call in the text: the VM ignores the mark once a class has such a method (g_userHooks).
#ifndef YLANG_READONLY_PARAM_HPP
#define YLANG_READONLY_PARAM_HPP
#include "strict_walk.hpp"
#include <set>
#include <string>
#include <vector>
namespace rop {
inline bool flatScalar(const TypeSpec &a) {
	return a.alts.empty() && a.args.empty() && !a.isRef && !a.isConst && a.className.empty() &&
			 (a.base == ValueType::INT || a.base == ValueType::STRING || a.base == ValueType::BOOL);
}
inline bool flatCollectionSpec(const TypeSpec &s) {
	if (!s.alts.empty() || s.isRef || s.isConst || !s.className.empty() || s.args.empty())
		return false;
	if (s.base != ValueType::LIST && s.base != ValueType::SET && s.base != ValueType::DICT)
		return false;
	if (s.args.size() != (s.base == ValueType::DICT ? 2u : 1u))
		return false;
	for (const auto &a : s.args)
		if (!flatScalar(*a))
			return false;
	return true;
}
inline bool isVar(Expr *e, const std::string &n) { return e && e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == n; }
// true when the body only reads parameter `name` (and calls nothing but the listed built-ins)
inline bool onlyReads(const std::vector<Stmt *> &body, const std::string &name, const std::set<std::string> &paramNames) {
	static const std::set<std::string> builtins = {"length", "print", "println", "eprint", "eprintln", "sum", "min", "max", "str"};
	bool ok = true;
	std::set<Expr *> safe, unsafe; // VarExpr nodes of the parameter in a read-only form / index nodes that are write targets
	std::set<std::string> own; // plain `let`s of the body's top level seen so far: a store into one of them cannot reach the caller's list
	// a store into an element of anything else (a global, a field, an `@` parameter, a row) may be a store into the very list the parameter would share
	auto markTarget = [&](Expr *t) {
		sw::visit(t, [&](Expr *x) { if (x->type == ExprType::INDEX) unsafe.insert(x); });
		if (t && t->type == ExprType::INDEX) {
			Expr *b = static_cast<IndexExpr *>(t)->base;
			if (b->type != ExprType::VAR || !own.count(static_cast<VarExpr *>(b)->name)) ok = false;
		}
	};
	for (Stmt *top : body) {
	sw::visitStmt(top, [&](Stmt *s) {
		switch (s->type) {
		case StmtType::FUNC: case StmtType::CLASS: case StmtType::IMPORT: ok = false; break;
		case StmtType::ASSIGN: markTarget(static_cast<AssignStmt *>(s)->target); break;
		case StmtType::MULTI_ASSIGN: for (auto *t : static_cast<MultiAssignStmt *>(s)->targets) markTarget(t); break;
		case StmtType::DELETE: markTarget(static_cast<DeleteStmt *>(s)->target); break;
		case StmtType::FOR_EACH: {
			auto *f = static_cast<ForEachStmt *>(s);
			bool byRef = false;
			for (size_t v = 0; v < f->isRef.size(); v++)
				byRef = byRef || f->isRef[v];
			if (byRef) ok = false; // `for @x in g`: an assignment to x writes an element of g
			for (auto *c : f->collections)
				if (!byRef && isVar(c, name)) safe.insert(c);
			break;
		}
		default: break;
		}
	}, [&](Expr *x) {
		switch (x->type) {
		case ExprType::LAMBDA: case ExprType::SPREAD: ok = false; break;
		case ExprType::OWNERSHIP: if (static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF) ok = false; break; // `@xs[0]` hands out a reference into the caller's list
		case ExprType::INC_DEC: markTarget(static_cast<IncDecExpr *>(x)->expr); break;
		case ExprType::INDEX: {
			auto *i = static_cast<IndexExpr *>(x);
			if (!unsafe.count(x) && isVar(i->base, name)) safe.insert(i->base);
			break;
		}
		case ExprType::COMPREHENSION: {
			auto *c = static_cast<CompExpr *>(x);
			if (isVar(c->iterable, name)) safe.insert(c->iterable);
			for (auto &cl : c->rest)
				if (isVar(cl.iterable, name)) safe.insert(cl.iterable);
			break;
		}
		case ExprType::BINARY: {
			auto *b = static_cast<BinExpr *>(x);
			if (b->op != TokenType::IS && b->op != TokenType::IS_NOT) { // identity must see the caller's object
				if (isVar(b->left, name)) safe.insert(b->left);
				if (isVar(b->right, name)) safe.insert(b->right);
			}
			break;
		}
		case ExprType::CALL: {
			auto *c = static_cast<CallExpr *>(x);
			if (c->callee || !builtins.count(c->name) || paramNames.count(c->name)) { ok = false; break; } // anything else could change the caller's list
			for (size_t i = 0; i < c->args.size(); i++)
				if (isVar(c->args[i], name) && (i >= c->modes.size() || c->modes[i] == CopyMode::SHALLOW)) safe.insert(c->args[i]);
			break;
		}
		case ExprType::METHOD_CALL: ok = false; break;
		default: break;
		}
	});
	if (top && top->type == StmtType::LET) own.insert(static_cast<LetStmt *>(top)->name);
	}
	if (!ok) return false;
	bool all = true;
	sw::visitStmts(body, [&](Stmt *) {}, [&](Expr *x) { if (isVar(x, name) && !safe.count(x)) all = false; });
	return all;
}
inline void markReadOnlyParams(std::vector<ParamSpec> &params, const std::vector<Stmt *> &body) {
	std::set<std::string> names;
	for (const auto &p : params) names.insert(p.name);
	for (auto &p : params)
		if (p.spec && p.mode == CopyMode::SHALLOW && !p.isVariadic && !p.isKwargs && flatCollectionSpec(*p.spec) && onlyReads(body, p.name, names))
			p.readOnly = true;
}
}
#endif
