// A generic walk over statements and expressions (the checker and the linter use it; the native emitter has its own copy).
#ifndef YLANG_STRICT_WALK_HPP
#define YLANG_STRICT_WALK_HPP
#include "ylang/ast.hpp"
#include <functional>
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
}
#endif
