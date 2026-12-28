// Strict native backend, speed/objects step 2: an object parameter that the callee never rebinds is taken as `const ys::op<T> &`.
// The caller's handle then outlives the call and no reference count changes at the call. The call sites (bindCall) already know the rule for
// list and string parameters (fi.bref / fi.cref: bind a local variable as it is, copy when the callee can write the place); this file only says
// which object parameters take part. A parameter that is rebound (`p = ...`, `@p`, a closure that writes it) keeps the by-value handle.
#include "strict_emit_internal.hpp"

namespace ysemit {

// the handle `n` is replaced somewhere in the body (the object it points to may still change: that is not a rebinding)
bool Emitter::handleRebound(const std::vector<Stmt *> &body, const std::string &n) {
	bool bad = false;
	for (auto &w : capWritten(body)) if (w == n) bad = true;
	auto isN = [&](Expr *e) { return e && e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == n; };
	visitStmts(body, [&](Stmt *s) {
		switch (s->type) {
		case StmtType::ASSIGN: if (isN(static_cast<AssignStmt *>(s)->target)) bad = true; break;
		case StmtType::MULTI_ASSIGN: for (auto *t : static_cast<MultiAssignStmt *>(s)->targets) if (isN(t)) bad = true; break;
		case StmtType::DELETE: if (isN(static_cast<DeleteStmt *>(s)->target)) bad = true; break;
		case StmtType::FOR_EACH: { auto *f = static_cast<ForEachStmt *>(s); for (auto &v : f->loopVars) if (v == n) bad = true; break; }
		case StmtType::FUNC: bad = true; break; // a nested function sees the name in its own way
		default: break;
		}
	}, [&](Expr *x) {
		if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF && isN(static_cast<OwnershipExpr *>(x)->expr)) bad = true;
		else if (x->type == ExprType::INC_DEC && isN(static_cast<IncDecExpr *>(x)->expr)) bad = true;
		else if (x->type == ExprType::LAMBDA) bad = true; // its body is not looked at here
	});
	return bad;
}

// parameter i of f is an object handle the function only reads, whatever happens to the object
bool Emitter::objParamOwn(const FuncStmt *f, size_t i) {
	if (i >= f->params.size()) return false;
	const ParamSpec &p = f->params[i];
	if (p.mode != CopyMode::SHALLOW || p.isVariadic || p.isKwargs || !p.sty || bigT(p.sty) || kindOf(p.sty) != K::O) return false;
	if (f->hasCaptures || !f->captures.empty() || f->isCached) return false;
	return !handleRebound(f->body, p.name);
}

// the C++ parameter is `const ys::op<T> &`: for a method every function of that name in every class has to agree (the overrides share one signature)
bool Emitter::objParamBorrowed(const FuncStmt *f, const FnInfo &fi, size_t i) {
	if (getenv("YS_NO_BORROW")) return false;
	if (!objParamOwn(f, i)) return false;
	if (capBoxParam(f->params[i])) return false;
	if (fi.cls && !fi.isCtor && f->name != "__construct__") {
		for (CInfo *c : classOrder)
			for (FuncStmt *g : c->methods)
				if (g != f && g->name == f->name && !objParamOwn(g, i)) return false;
	}
	return true;
}

} // namespace ysemit
