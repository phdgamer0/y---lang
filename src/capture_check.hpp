// `<<@const a>>`: a closure may read the captured variable but never write it. The compiler, the strict checker and both native emitters
// share this walk. It finds the writes that are certain (an assignment, `++`, a known mutating method, `@a` passed on, ...);
// the unmutated-`@a` lint (src/linter.cpp) is the opposite question and is conservative the other way.
#ifndef YLANG_CAPTURE_CHECK_HPP
#define YLANG_CAPTURE_CHECK_HPP
#include "strict_walk.hpp"
#include <set>
#include <string>
namespace capchk {
struct Hit {
	int line = 0, col = 0;
	std::string what;
	bool found = false;
};
inline const std::set<std::string> &mutatingMethods() {
	static const std::set<std::string> s = {"append", "push", "pop", "insert", "remove", "clear", "sort", "reverse", "extend", "add", "discard", "update", "shuffle",
		"push_back", "push_front", "pop_back", "pop_front", "setdefault", "popitem", "fill", "swap", "resize", "truncate", "remove_at", "write", "seek", "close"};
	return s;
}
inline Expr *rootVar(Expr *e) {
	while (e && (e->type == ExprType::INDEX || e->type == ExprType::GET || e->type == ExprType::OWNERSHIP))
		e = e->type == ExprType::INDEX ? static_cast<IndexExpr *>(e)->base : e->type == ExprType::GET ? static_cast<GetExpr *>(e)->object : static_cast<OwnershipExpr *>(e)->expr;
	return e && e->type == ExprType::VAR ? e : nullptr;
}
inline bool isName(Expr *e, const std::string &n) {
	Expr *r = rootVar(e);
	return r && static_cast<VarExpr *>(r)->name == n;
}
// the first certain write to `name` in `body` (not looking into a closure's own body, except for its `@name` capture)
inline Hit firstWrite(const std::vector<Stmt *> &body, const std::string &name) {
	Hit h;
	auto set = [&](int line, int col, const std::string &what) {
		if (!h.found) h = Hit{line, col, what, true};
	};
	sw::visitStmts(body, [&](Stmt *s) {
		if (s->type == StmtType::ASSIGN && isName(static_cast<AssignStmt *>(s)->target, name)) set(s->line, s->col, "an assignment");
		else if (s->type == StmtType::MULTI_ASSIGN) { for (auto *t : static_cast<MultiAssignStmt *>(s)->targets) if (isName(t, name)) set(s->line, s->col, "an assignment"); }
		else if (s->type == StmtType::DELETE && isName(static_cast<DeleteStmt *>(s)->target, name)) set(s->line, s->col, "`delete`");
		else if (s->type == StmtType::FOR_EACH) {
			auto *f = static_cast<ForEachStmt *>(s);
			for (size_t k = 0; k < f->collections.size(); k++)
				if (isName(f->collections[k], name))
					for (size_t v = 0; v < f->loopVars.size(); v++)
						if (v < f->isRef.size() && f->isRef[v] && !(v < f->isConst.size() && f->isConst[v])) set(s->line, s->col, "a `for @` loop over it");
		}
	}, [&](Expr *x) {
		if (x->type == ExprType::INC_DEC && isName(static_cast<IncDecExpr *>(x)->expr, name)) set(x->line, x->col, "`++` / `--`");
		else if (x->type == ExprType::CALL) { // `f(@a)`: the parser keeps the `@` in the call's modes
			auto *c = static_cast<CallExpr *>(x);
			for (size_t i = 0; i < c->args.size() && i < c->modes.size(); i++)
				if (c->modes[i] == CopyMode::REF && isName(c->args[i], name)) set(x->line, x->col, "`@" + name + "` passed on as a reference");
		} else if (x->type == ExprType::METHOD_CALL) {
			auto *m = static_cast<MethodCallExpr *>(x);
			if (isName(m->object, name) && mutatingMethods().count(m->method)) set(x->line, x->col, "the method `" + m->method + "`");
		} else if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF && isName(static_cast<OwnershipExpr *>(x)->expr, name))
			set(x->line, x->col, "`@" + name + "` (a reference)");
		else if (x->type == ExprType::LAMBDA) {
			for (auto &c : static_cast<LambdaExpr *>(x)->captures)
				if (c.mode == CopyMode::REF && !c.isConst && (c.wildcard || c.name == name)) set(x->line, x->col, "a closure that captures it with `@`");
		}
	});
	return h;
}

// Strict files: `define function name<<caps>>(...) -> T: {...}` inside a function body means the same as `let const name = define lambda function<<caps>>(...) -> T: {...}`
// (a local closure value, called by name). Rewritten before the checker runs, so the checker and both backends only see the lambda form. A function that
// calls itself by name stays as it is (a lambda cannot see its own name).
inline void desugarNestedCaptures(std::vector<Stmt *> &body, bool top = false) {
	for (Stmt *&st : body) {
		if (!st) continue;
		switch (st->type) {
		case StmtType::FUNC: {
			auto *f = static_cast<FuncStmt *>(st);
			desugarNestedCaptures(f->body);
			if (top || !f->hasCaptures) break;
			bool self = false;
			sw::visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) {
				if ((x->type == ExprType::CALL && static_cast<CallExpr *>(x)->name == f->name) || (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == f->name)) self = true;
			});
			if (self) break;
			auto *lam = new LambdaExpr(f->params, f->returnType, f->defaultRetArgs, f->returnsConst, f->body, f->isCached, f->returnsRef);
			lam->captures = f->captures;
			lam->hasCaptures = true;
			lam->returnSpec = f->returnSpec;
			lam->retWritten = f->retWritten;
			lam->line = f->line;
			lam->col = f->col;
			auto *let = new LetStmt(f->name, lam, true, true, AccessLevel::PUBLIC);
			let->line = f->nameLine ? f->nameLine : f->line;
			let->col = f->nameCol ? f->nameCol : f->col;
			st = let;
			break;
		}
		case StmtType::IF: {
			auto *i = static_cast<IfStmt *>(st);
			desugarNestedCaptures(i->body);
			for (auto &el : i->elifs) desugarNestedCaptures(el.second);
			desugarNestedCaptures(i->elseBody);
			break;
		}
		case StmtType::WHILE: desugarNestedCaptures(static_cast<WhileStmt *>(st)->body); break;
		case StmtType::DO_WHILE: desugarNestedCaptures(static_cast<DoWhileStmt *>(st)->body); break;
		case StmtType::FOR: desugarNestedCaptures(static_cast<ForStmt *>(st)->body); break;
		case StmtType::FOR_EACH: desugarNestedCaptures(static_cast<ForEachStmt *>(st)->body); break;
		case StmtType::SWITCH: {
			auto *w = static_cast<SwitchStmt *>(st);
			for (auto &c : w->cases) desugarNestedCaptures(c.body);
			desugarNestedCaptures(w->defaultBody);
			break;
		}
		case StmtType::TRY: {
			auto *t = static_cast<TryStmt *>(st);
			desugarNestedCaptures(t->tryBlock);
			for (auto &c : t->catches) desugarNestedCaptures(c.body);
			desugarNestedCaptures(t->elseBlock);
			desugarNestedCaptures(t->finallyBlock);
			break;
		}
		case StmtType::CLASS: {
			auto *c = static_cast<ClassStmt *>(st);
			for (auto *b : {&c->publicBody, &c->privateBody, &c->protectedBody}) desugarNestedCaptures(*b, true);
			break;
		}
		default: break;
		}
	}
}
}
#endif
