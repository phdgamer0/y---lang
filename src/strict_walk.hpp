// A generic walk over statements and expressions (the checker and the linter use it; the native emitter has its own copy).
#ifndef YLANG_STRICT_WALK_HPP
#define YLANG_STRICT_WALK_HPP
#include "ylang/ast.hpp"
#include <algorithm>
#include <functional>
#include <set>
#include <string>
#include <vector>
namespace sw {
inline void visitStmts(const std::vector<Stmt *> &ss, const std::function<void(Stmt *)> &sf, const std::function<void(Expr *)> &ef);
inline void visitStmt(Stmt *s, const std::function<void(Stmt *)> &sf, const std::function<void(Expr *)> &ef);
inline void visit(Expr *e, const std::function<void(Expr *)> &f);
inline bool plainSkip(Stmt *s) { // `skip` without a count (the parser writes 1) ends the turn like `continue`
	Expr *n = static_cast<SkipStmt *>(s)->count;
	return n && n->type == ExprType::NUMBER && !static_cast<NumberExpr *>(n)->isFloat && static_cast<NumberExpr *>(n)->val == 1;
}
inline void kids(Expr *e, const std::function<void(Expr *)> &f) {
		if (!e) return;
		switch (e->type) {
		case ExprType::BINARY: { auto *b = static_cast<BinExpr *>(e); f(b->left); f(b->right); break; }
		case ExprType::CALL: { auto *c = static_cast<CallExpr *>(e); if (c->callee) f(c->callee); for (auto *a : c->args) f(a); break; }
		case ExprType::METHOD_CALL: { auto *m = static_cast<MethodCallExpr *>(e); f(m->object); for (auto *a : m->args) f(a); break; }
		case ExprType::INDEX: { auto *i = static_cast<IndexExpr *>(e); f(i->base); f(i->index); break; }
		case ExprType::TERNARY: { auto *t = static_cast<TernaryExpr *>(e); f(t->condition); f(t->trueBranch); f(t->falseBranch); break; }
		case ExprType::FSTRING: for (auto *p : static_cast<FStringExpr *>(e)->parts) f(p); break;
		case ExprType::LIST: for (auto *p : static_cast<ListExpr *>(e)->elements) f(p); break;
		case ExprType::SET: for (auto *p : static_cast<SetExpr *>(e)->elements) f(p); break;
		case ExprType::TUPLE: for (auto *p : static_cast<TupleExpr *>(e)->elements) f(p); break;
		case ExprType::VECTOR: for (auto *p : static_cast<VectorExpr *>(e)->elements) f(p); break;
		case ExprType::DICT: for (auto &kv : static_cast<DictExpr *>(e)->items) { f(kv.first); f(kv.second); } break;
		case ExprType::OWNERSHIP: f(static_cast<OwnershipExpr *>(e)->expr); break;
		case ExprType::SPREAD: f(static_cast<SpreadExpr *>(e)->expr); break;
		case ExprType::COMPREHENSION: {
			auto *c = static_cast<CompExpr *>(e);
			f(c->expression); f(c->valueExpr); f(c->iterable); f(c->filter);
			for (auto &cl : c->rest) { f(cl.iterable); f(cl.cond); }
			break;
		}
		case ExprType::GET: f(static_cast<GetExpr *>(e)->object); break;
		case ExprType::INC_DEC: f(static_cast<IncDecExpr *>(e)->expr); break;
		case ExprType::RANGE: { auto *r = static_cast<RangeExpr *>(e); f(r->start); f(r->end); f(r->step); break; }
		case ExprType::SLICE: { auto *r = static_cast<SliceExpr *>(e); f(r->start); f(r->end); f(r->step); break; }
		default: break;
		}
	}
inline void visit(Expr *e, const std::function<void(Expr *)> &f) {
		if (!e) return;
		f(e);
		kids(e, [&](Expr *k) { visit(k, f); });
	}
inline void visitStmts(const std::vector<Stmt *> &ss, const std::function<void(Stmt *)> &sf, const std::function<void(Expr *)> &ef) {
		for (Stmt *s : ss) visitStmt(s, sf, ef);
	}
inline void visitStmt(Stmt *s, const std::function<void(Stmt *)> &sf, const std::function<void(Expr *)> &ef) {
		if (!s) return;
		sf(s);
		auto E = [&](Expr *e) { visit(e, ef); };
		auto B = [&](const std::vector<Stmt *> &b) { visitStmts(b, sf, ef); };
		switch (s->type) {
		case StmtType::LET: E(static_cast<LetStmt *>(s)->value); break;
		case StmtType::MULTI_LET: for (auto *v : static_cast<MultiLetStmt *>(s)->values) E(v); break;
		case StmtType::ASSIGN: E(static_cast<AssignStmt *>(s)->target); E(static_cast<AssignStmt *>(s)->value); break;
		case StmtType::MULTI_ASSIGN:
			for (auto *v : static_cast<MultiAssignStmt *>(s)->targets) E(v);
			for (auto *v : static_cast<MultiAssignStmt *>(s)->values) E(v);
			break;
		case StmtType::RETURN: E(static_cast<ReturnStmt *>(s)->value); break;
		case StmtType::EXPR: E(static_cast<ExprStmt *>(s)->expr); break;
		case StmtType::ASSERT: E(static_cast<AssertStmt *>(s)->condition); E(static_cast<AssertStmt *>(s)->message); break;
		case StmtType::THROW: E(static_cast<ThrowStmt *>(s)->message); break;
		case StmtType::DELETE: E(static_cast<DeleteStmt *>(s)->target); break;
		case StmtType::SKIP: E(static_cast<SkipStmt *>(s)->count); break;
		case StmtType::IF: {
			auto *i = static_cast<IfStmt *>(s);
			E(i->condition);
			B(i->body);
			for (auto &el : i->elifs) { E(el.first); B(el.second); }
			B(i->elseBody);
			break;
		}
		case StmtType::WHILE: E(static_cast<WhileStmt *>(s)->condition); B(static_cast<WhileStmt *>(s)->body); break;
		case StmtType::SWITCH: {
			auto *w = static_cast<SwitchStmt *>(s);
			E(w->target);
			for (auto &c : w->cases) { E(c.value); B(c.body); }
			B(w->defaultBody);
			break;
		}
		case StmtType::DO_WHILE: E(static_cast<DoWhileStmt *>(s)->condition); B(static_cast<DoWhileStmt *>(s)->body); break;
		case StmtType::FOR: {
			auto *f = static_cast<ForStmt *>(s);
			B(f->inits); E(f->condition); B(f->steps); B(f->body);
			break;
		}
		case StmtType::FOR_EACH: {
			auto *f = static_cast<ForEachStmt *>(s);
			for (auto *c : f->collections) E(c);
			B(f->body);
			break;
		}
		case StmtType::TRY: {
			auto *t = static_cast<TryStmt *>(s);
			B(t->tryBlock);
			for (auto &c : t->catches) B(c.body);
			B(t->elseBlock); B(t->finallyBlock);
			break;
		}
		default: break;
		}
	}
// the functions and methods (by name) that may hand back a text with a const mark: a const name, something reached through one, the result of another such function (the caller may not
// change it in place: ConstError). With `constOnly` false also those that hand back an element or a name behind `@`: the caller changes the very text. With `constSelf` those too that
// hand back a part of self: what a method called on a const object gives is const.
inline std::set<std::string> heldTextFns(const std::vector<Stmt *> &program, bool constOnly, bool constSelf = false) {
	std::vector<const FuncStmt *> all;
	std::set<std::string> globals, out;
	for (Stmt *s : program) {
		if (!s) continue;
		if (s->type == StmtType::FUNC) all.push_back(static_cast<FuncStmt *>(s));
		else if (s->type == StmtType::LET && static_cast<LetStmt *>(s)->isConst) globals.insert(static_cast<LetStmt *>(s)->name);
		else if (s->type == StmtType::CLASS)
			for (auto *body : {&static_cast<ClassStmt *>(s)->publicBody, &static_cast<ClassStmt *>(s)->protectedBody, &static_cast<ClassStmt *>(s)->privateBody})
				for (Stmt *m : *body)
					if (m && m->type == StmtType::FUNC) all.push_back(static_cast<FuncStmt *>(m));
	}
	for (size_t i = 0; i < all.size(); i++) // nested functions
		visitStmts(all[i]->body, [&](Stmt *st) { if (st->type == StmtType::FUNC && std::find(all.begin(), all.end(), st) == all.end()) all.push_back(static_cast<FuncStmt *>(st)); }, [](Expr *) {});
	auto takes = [&](bool isConst, bool isRef) { return isConst || (isRef && !constOnly); };
	for (bool changed = true; changed;) {
		changed = false;
		for (const FuncStmt *f : all) {
			if (out.count(f->name)) continue;
			std::set<std::string> held = globals;
			for (auto &p : f->params) if (takes(p.isConst, p.mode == CopyMode::REF)) held.insert(p.name);
			if (constSelf) held.insert("self");
			std::vector<Expr *> results;
			visitStmts(f->body, [&](Stmt *st) {
				if (st->type == StmtType::LET) {
					auto *l = static_cast<LetStmt *>(st);
					if (l->isConst || (constSelf && l->value && l->value->type == ExprType::VAR && static_cast<VarExpr *>(l->value)->name == "self")) held.insert(l->name); // `let me := self`
				} else if (st->type == StmtType::FOR_EACH) {
					auto *fe = static_cast<ForEachStmt *>(st);
					for (size_t i = 0; i < fe->loopVars.size(); i++) if (takes(i < fe->isConst.size() && fe->isConst[i], i < fe->isRef.size() && fe->isRef[i])) held.insert(fe->loopVars[i]);
				} else if (st->type == StmtType::RETURN && static_cast<ReturnStmt *>(st)->value) results.push_back(static_cast<ReturnStmt *>(st)->value);
			}, [](Expr *) {});
			bool found = f->returnsConst;
			for (size_t i = 0; i < results.size() && !found; i++) {
				Expr *e = results[i];
				if (e->type == ExprType::TERNARY) {
					results.push_back(static_cast<TernaryExpr *>(e)->trueBranch);
					results.push_back(static_cast<TernaryExpr *>(e)->falseBranch);
					continue;
				}
				found = !constOnly && e->type == ExprType::INDEX;
				while (e->type == ExprType::INDEX || e->type == ExprType::GET) e = e->type == ExprType::INDEX ? static_cast<IndexExpr *>(e)->base : static_cast<GetExpr *>(e)->object; // `return c.name` of a const object is const too
				found = found || (e->type == ExprType::VAR && held.count(static_cast<VarExpr *>(e)->name)) || (e->type == ExprType::CALL && out.count(static_cast<CallExpr *>(e)->name)) ||
						  (e->type == ExprType::METHOD_CALL && out.count(static_cast<MethodCallExpr *>(e)->method));
			}
			if (found) out.insert(f->name), changed = true;
		}
	}
	return out;
}
}
#endif
