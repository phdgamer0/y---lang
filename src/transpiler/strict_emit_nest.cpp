// Strict native backend, B8 for nests (reports D226, D235): bounds checks of list accesses in the inner loops of a loop nest, hoisted by versioning.
//
// A "region" is a loop (`for` over a range, `while`, or `for init if cond then step` with constant steps) whose whole body (nested loops included) can neither resize, replace nor free a list: only scalar
// `let`s, scalar, scalar-field and scalar-element stores, `if`, loops, `break` / `continue` and a few built-ins on scalars (`pureStmt` below). Nothing in it
// runs user code, so no alias, closure, method, destructor or other task can change a list while it runs.
// `Planner` walks the region once and gives every int expression it understands an interval that is worked out at run time in front of the region (`ys::Rg`,
// strict_rt.hpp): loop variables from their bounds, `while` counters from their start value and condition, `let`s from their value, `+ - * // %`, `min`,
// `max`, `abs`, elements of lists the region does not store into; an `if` narrows the variables it compares. `ys::rg_fit(list, intervals..)` then says once
// whether every index lies inside the list. Each innermost loop is written twice: `if (fits) { loop with ys::atu } else { the loop as written }`. The question
// only answers yes or no and raises nothing, so an error still comes from the original loop at the same iteration, after the same effects.
// The loop around the innermost ones (`mid`) is written twice as well when two or more of its own accesses gain by it (`v[off + k]` around a run of equal
// elements); inside its unchecked copy the innermost loops ask their own questions (`nestOwn`), its other copy is the plain text (`nestPlain`).
//
// Sound because an interval holds at least every value the expression takes: a name that is changed in a loop has no interval at the start of the loop's body
// (except a counter with one constant step), arithmetic that could leave 64 bits has none either, and an access whose index has none keeps its check.
#include "strict_emit_internal.hpp"
#include <bitset>

namespace ysemit {
namespace {
bool scalarT(const SType *t) { return t && (t->k == TK::Int || t->k == TK::Float || t->k == TK::Bool || t->k == TK::Fixed); }
bool intT(TypeP t) { return t && ((t->k == TK::Int && !bigT(t)) || (t->k == TK::Fixed && !fwIsFloat(fxK(t)) && fxK(t) != FW_U64)); } // its values are 64-bit ints
bool listT(const SType *t) { return t && t->k == TK::List && !isSpan(t); } // (a span is a view of a list that goes by another name)
bool bytesT(const SType *t) { return t && t->k == TK::Bytes; } // read only in a region: no statement of one stores into a bytes
bool rowT(const SType *t) { return listT(t) || bytesT(t); }

struct Pure {
	std::set<std::string> assigned; // names a `let`, an assignment, `++` or a loop header of the region binds
	std::set<std::string> lets, targets; // the `let`s of the region; the scalars it assigns or increments
	std::set<std::string> fields; // the scalar fields it assigns
	bool ok = true;
	bool hasLoop = false;
	bool ret = false; // a function body: `return x` is allowed, a store into a list is not
	const std::function<bool(CallExpr *)> *helper = nullptr; // a call of a small function that only computes (D236)
	const std::function<bool(GetExpr *)> *field = nullptr; // is this the plain member of an object (no hook, no effect)?
	std::set<std::string> grown; // the lists it appends to: named nowhere else in it (Planner::region)
	const std::function<bool(MethodCallExpr *)> *append = nullptr; // `xs.append(v)` of a number to a list that shares its storage with no other name
	const std::function<bool(AssignStmt *)> *text = nullptr; // `out += "x"` on a text that goes by no other name: no number and no list of the region changes
	const std::function<bool(Expr *)> *quiet = nullptr; // a call of a user's function or method that stores nothing outside its own variables: what it gives is not known
};

bool builtinFn(Expr *x) {
	if (!x || x->type != ExprType::CALL) return false;
	auto *c = static_cast<CallExpr *>(x);
	return !c->callee && x->res && x->res->kind == Resolved::Builtin && c->typeArgs.empty();
}

// a list place `x`, `x[i]`, ...: a name, then indexes
bool listPlace(Expr *e, Pure &p);
bool pureExpr(Expr *e, Pure &p);
bool numberCall(Expr *e, Pure &p);
bool listPlace(Expr *e, Pure &p) {
	if (!e || !rowT(e->sty)) return false;
	if (e->type == ExprType::VAR) return true;
	if (bytesT(e->sty)) return false; // (a field or an element that is a bytes)
	if (e->type == ExprType::GET) return p.field && (*p.field)(static_cast<GetExpr *>(e));
	if (e->type != ExprType::INDEX) return false;
	auto *ix = static_cast<IndexExpr *>(e);
	return pureExpr(ix->index, p) && ix->index->sty && ix->index->sty->k == TK::Int && listPlace(ix->base, p);
}
bool pureExpr(Expr *e, Pure &p) { // an expression of a scalar type that touches no list but to read an element
	if (!e || !scalarT(e->sty)) return false;
	switch (e->type) {
	case ExprType::BOOL: return true;
	case ExprType::NUMBER: return true;
	case ExprType::VAR: return !e->res;
	case ExprType::GET: return p.field && (*p.field)(static_cast<GetExpr *>(e));
	case ExprType::INDEX: { auto *ix = static_cast<IndexExpr *>(e); return pureExpr(ix->index, p) && ix->index->sty->k == TK::Int && listPlace(ix->base, p); }
	case ExprType::TERNARY: { auto *t = static_cast<TernaryExpr *>(e); return pureExpr(t->condition, p) && pureExpr(t->trueBranch, p) && pureExpr(t->falseBranch, p); }
	case ExprType::BINARY: {
		auto *b = static_cast<BinExpr *>(e);
		if (b->bar || b->res || b->argForm || b->rowRepeat || !b->right) return false;
		return (b->unary || (b->op == TokenType::NOT && !b->left) || pureExpr(b->left, p)) && pureExpr(b->right, p); // (`not x` has no left side)
	}
	case ExprType::METHOD_CALL:
		if (numberCall(e, p)) return true;
		if (!p.quiet || !(*p.quiet)(e)) return false;
		for (Expr *a : static_cast<MethodCallExpr *>(e)->args) if (rowT(a->sty) ? !listPlace(a, p) : !pureExpr(a, p)) return false;
		return true;
	case ExprType::CALL: {
		auto *c = static_cast<CallExpr *>(e);
		if (numberCall(e, p)) return true;
		if (p.helper && !builtinFn(e) && (*p.helper)(c)) {
			for (Expr *a : c->args) if (rowT(a->sty) ? a->type == ExprType::INDEX || !listPlace(a, p) : !pureExpr(a, p)) return false;
			return true;
		}
		if (p.quiet && !builtinFn(e) && (*p.quiet)(e)) {
			for (Expr *a : c->args) if (rowT(a->sty) ? !listPlace(a, p) : !pureExpr(a, p)) return false;
			return true;
		}
		if (!builtinFn(e)) return false;
		if ((c->name == "length" || c->name == "len") && c->args.size() == 1) return listPlace(c->args[0], p);
		if (c->name != "abs" && c->name != "min" && c->name != "max") return false;
		for (Expr *a : c->args) if (!pureExpr(a, p)) return false;
		return !c->args.empty();
	}
	default: return false;
	}
}
bool strPlace(Expr *e, Pure &p) { // a text variable or an element of a list of texts: no statement of a region changes one
	if (!e || !e->sty || e->sty->k != TK::Str) return false;
	if (e->type == ExprType::VAR) return !e->res;
	return e->type == ExprType::INDEX && pureExpr(static_cast<IndexExpr *>(e)->index, p) && static_cast<IndexExpr *>(e)->index->sty->k == TK::Int && listPlace(static_cast<IndexExpr *>(e)->base, p);
}
// calls that only compute a number from numbers (they may raise): `float(i)`, `int(x)`, `Math.Sqrt(x)`, `length(text)`
bool numberCall(Expr *e, Pure &p) {
	if (!p.append) return false; // (only for a region: `pureIndex` evaluates twice)
	const bool meth = e->type == ExprType::METHOD_CALL;
	const std::vector<Expr *> &as = meth ? static_cast<MethodCallExpr *>(e)->args : static_cast<CallExpr *>(e)->args;
	if (e->res && e->res->kind == Resolved::ModuleFunction ? e->res->owner != "Math" : meth || !builtinFn(e)) return false;
	if (!meth && builtinFn(e)) {
		const std::string &n = static_cast<CallExpr *>(e)->name;
		if (as.size() != 1) return false;
		if (n == "length" || n == "len") return strPlace(as[0], p);
		if (n != "float" && n != "int") return false;
	}
	for (Expr *a : as) if (!pureExpr(a, p)) return false;
	return !as.empty();
}
bool textExpr(Expr *e, Pure &p) { // what a region may append to a text: a literal, a text variable, `string(number)`, one of two of them
	if (!e || !e->sty || e->sty->k != TK::Str) return false;
	if (e->type == ExprType::STRING) return true;
	if (e->type == ExprType::VAR) return !e->res;
	if (e->type == ExprType::TERNARY) { auto *t = static_cast<TernaryExpr *>(e); return pureExpr(t->condition, p) && textExpr(t->trueBranch, p) && textExpr(t->falseBranch, p); }
	return builtinFn(e) && static_cast<CallExpr *>(e)->name == "string" && static_cast<CallExpr *>(e)->args.size() == 1 && pureExpr(static_cast<CallExpr *>(e)->args[0], p);
}
bool pureBlock(const std::vector<Stmt *> &b, Pure &p);
bool intLit(Expr *x, long long &v) {
	bool neg = false;
	if (x && x->type == ExprType::BINARY && static_cast<BinExpr *>(x)->unary && static_cast<BinExpr *>(x)->op == TokenType::MINUS) { neg = true; x = static_cast<BinExpr *>(x)->right; }
	auto *n = x && x->type == ExprType::NUMBER ? static_cast<NumberExpr *>(x) : nullptr;
	if (!n || n->isFloat || !(n->val >= 0 && n->val < 9007199254740992.0)) return false;
	v = neg ? -(long long)n->val : (long long)n->val;
	return true;
}
bool plainSteps(ForStmt *f) { // `i++`, `k += 2`: the planner reads the steps as the end of the body, but `continue` runs them too and a name the body declares is not theirs
	for (Stmt *s : f->steps) {
		long long v;
		Expr *t = nullptr;
		if (s->type == StmtType::ASSIGN) {
			auto *a = static_cast<AssignStmt *>(s);
			if ((a->op == TokenType::PLUS_EQ || a->op == TokenType::MINUS_EQ) && intLit(a->value, v)) t = a->target;
		} else if (s->type == StmtType::EXPR && static_cast<ExprStmt *>(s)->expr->type == ExprType::INC_DEC) t = static_cast<IncDecExpr *>(static_cast<ExprStmt *>(s)->expr)->expr;
		if (!t || t->type != ExprType::VAR) return false;
		for (Stmt *b : f->body) if (b->type == StmtType::LET && static_cast<LetStmt *>(b)->name == static_cast<VarExpr *>(t)->name) return false;
	}
	return true;
}
bool pureStmt(Stmt *s, Pure &p) {
	switch (s->type) {
	case StmtType::BREAK:
	case StmtType::CONTINUE: return true;
	case StmtType::RETURN: return p.ret && static_cast<ReturnStmt *>(s)->value && pureExpr(static_cast<ReturnStmt *>(s)->value, p);
	case StmtType::LET: {
		auto *l = static_cast<LetStmt *>(s);
		p.assigned.insert(l->name);
		p.lets.insert(l->name);
		return l->value && pureExpr(l->value, p);
	}
	case StmtType::ASSIGN: {
		auto *a = static_cast<AssignStmt *>(s);
		if (p.text && (*p.text)(a)) { p.assigned.insert(static_cast<VarExpr *>(a->target)->name); return textExpr(a->value, p); }
		if (!a->value || !pureExpr(a->value, p) || !scalarT(a->target->sty)) return false;
		if (a->target->type == ExprType::VAR) { p.assigned.insert(static_cast<VarExpr *>(a->target)->name); p.targets.insert(static_cast<VarExpr *>(a->target)->name); return !a->target->res; }
		if (a->target->type == ExprType::GET) { p.fields.insert(static_cast<GetExpr *>(a->target)->name); return p.field && (*p.field)(static_cast<GetExpr *>(a->target)); }
		if (a->target->type != ExprType::INDEX || p.ret) return false;
		auto *ix = static_cast<IndexExpr *>(a->target); // a store of a scalar into an element: no list changes its size or its cells
		return listT(ix->base->sty) && pureExpr(ix->index, p) && ix->index->sty->k == TK::Int && listPlace(ix->base, p);
	}
	case StmtType::EXPR: {
		Expr *x = static_cast<ExprStmt *>(s)->expr;
		if (x && x->type == ExprType::METHOD_CALL && p.append && (*p.append)(static_cast<MethodCallExpr *>(x))) {
			auto *m = static_cast<MethodCallExpr *>(x);
			p.grown.insert(static_cast<VarExpr *>(m->object)->name);
			return pureExpr(m->args[0], p);
		}
		if (!x || x->type != ExprType::INC_DEC) return false;
		Expr *t = static_cast<IncDecExpr *>(x)->expr;
		if (t->type != ExprType::VAR || t->sty == nullptr || t->sty->k != TK::Int) return false;
		p.assigned.insert(static_cast<VarExpr *>(t)->name);
		p.targets.insert(static_cast<VarExpr *>(t)->name);
		return true;
	}
	case StmtType::IF: {
		auto *i = static_cast<IfStmt *>(s);
		if (!pureExpr(i->condition, p) || !pureBlock(i->body, p) || !pureBlock(i->elseBody, p)) return false;
		for (auto &e : i->elifs) if (!pureExpr(e.first, p) || !pureBlock(e.second, p)) return false;
		return true;
	}
	case StmtType::WHILE: {
		auto *w = static_cast<WhileStmt *>(s);
		p.hasLoop = true;
		return pureExpr(w->condition, p) && pureBlock(w->body, p);
	}
	case StmtType::FOR: {
		auto *f = static_cast<ForStmt *>(s);
		p.hasLoop = true;
		return f->condition && plainSteps(f) && pureBlock(f->inits, p) && pureExpr(f->condition, p) && pureBlock(f->body, p) && pureBlock(f->steps, p);
	}
	case StmtType::FOR_EACH: {
		auto *f = static_cast<ForEachStmt *>(s);
		if (f->collections.size() != 1 || f->loopVars.size() != 1 || f->isRef.size() > 1 || (!f->isRef.empty() && f->isRef[0]) || f->varStys.empty() || !f->varStys[0] || f->varStys[0]->k != TK::Int) return false;
		Expr *c = f->collections[0];
		if (c->type == ExprType::RANGE) {
			auto *r = static_cast<RangeExpr *>(c);
			if (!r->startInclusive || (r->start && !pureExpr(r->start, p)) || !r->end || !pureExpr(r->end, p) || (r->step && !pureExpr(r->step, p))) return false;
		} else if (builtinFn(c) && static_cast<CallExpr *>(c)->name == "range" && !static_cast<CallExpr *>(c)->args.empty() && static_cast<CallExpr *>(c)->args.size() <= 3) {
			for (Expr *a : static_cast<CallExpr *>(c)->args) if (!pureExpr(a, p)) return false;
		} else return false;
		p.assigned.insert(f->loopVars[0]);
		p.hasLoop = true;
		return pureBlock(f->body, p);
	}
	default: return false;
	}
}
bool pureBlock(const std::vector<Stmt *> &b, Pure &p) {
	for (Stmt *s : b) if (!s || !pureStmt(s, p)) return false;
	return true;
}

} // namespace
bool pureIndex(Expr *e) { Pure p; return pureExpr(e, p); } // D226: a scalar index with no effect but a read of an element; evaluating it twice is not observable

namespace {
struct RgV { // the interval of an int expression: C++ text of type ys::Rg ("" : nothing known) and what the unchecked copy may assume when it holds
	std::string t;
	std::vector<const void *> safe, div; // `+ - *` that stay in 64 bits, `% //` by a positive divisor
	std::vector<std::string> flags;		 // further questions it depends on (lists that must not share storage)
	unsigned mask = 0;					 // the loops of the region whose variables it ranges over
	bool ok() const { return !t.empty(); }
	void take(const RgV &o) {
		safe.insert(safe.end(), o.safe.begin(), o.safe.end());
		div.insert(div.end(), o.div.begin(), o.div.end());
		flags.insert(flags.end(), o.flags.begin(), o.flags.end());
		mask |= o.mask;
	}
};

struct Planner {
	Emitter &e;
	Pure p;
	std::function<bool(GetExpr *)> field;
	std::function<bool(CallExpr *)> helper;
	std::function<bool(Expr *)> quiet;
	std::function<bool(MethodCallExpr *)> append;
	std::function<bool(AssignStmt *)> text;
	bool deepFields = false; // `self.opt.w` counts as a field too (a region reads it once, in front of its loops: hoistFields)
	// the body of a helper, walked at each call with the caller's intervals (frame > 0): its names are its own, `bind`: its list parameters -> the caller's lists
	int frame = 0, frames = 0;
	std::map<std::string, Expr *> bind;
	Stmt *owner = nullptr; // the loop of the call
	std::set<int> badFrames; // something in the body is not known: the call stays as it is
	std::map<CallExpr *, RgV> results; // what a call returns
	RgV *ret = nullptr;
	struct Ent { std::string name; RgV v; std::set<std::string> deps; bool pool = false; }; // a name, or `l - r` of two compared expressions (then deps: the names in it)
	struct Loop { Stmt *s; bool inner; std::string turns; bool counted, mid; }; // turns: the interval of its variable; counted: the loop makes at most as many turns as that interval has values; mid: it holds innermost loops only, and its own accesses are looked at too
	std::set<Stmt *> mids;
	struct Acc { Stmt *loop; std::vector<IndexExpr *> chain; std::vector<RgV> idx; Expr *root; std::string list; size_t depth; bool intElem; std::string work; };
	std::vector<Ent> scope;
	std::vector<Loop> loops;
	std::vector<Acc> accs;
	std::map<Stmt *, std::vector<std::pair<const void *, RgV>>> steps; // `while` counters: the increment and the interval behind it
	std::vector<std::string> defs;	 // text of the placeholder \x02<n>\x03
	// The int storage the region writes ("pools": a scalar by its name, all lists it stores into as one). The values a pool holds during the region lie in
	//     what it holds in front of the region, and what is stored that does not depend on it   +   turns x step   for every store of `itself + step`
	// Pools that feed each other are one class; a class may read the classes before it as plain intervals.
	struct Grow { std::string step; std::vector<std::string> turns, hits; }; // hits: how often the loops store into one element (`c[i][j] += x`: once in all turns of j)
	struct Class { size_t def; std::string base; std::vector<Grow> grow; bool moves = false; size_t members = 0; size_t level = 99; bool ok = true; std::vector<std::string> flags; }; // grow: a step and the loops around it; level: every variable of the class is declared inside that many loops, so it starts anew in each of their turns; moves: a value goes from one variable or element to another
	struct Calc { Stmt *loop; const void *node; std::string q; bool div; std::vector<std::string> flags; int frame; }; // an int operation of an innermost loop: it needs no check when q holds
	std::map<std::string, int> classOf; // pool -> class = its placeholder
	std::vector<Class> classes;
	std::vector<Calc> calcs;
	bool deep = false; // rg() also answers for pools and for the elements of lists that stay as they are
	bool plainTargets = true, elemStores = false;
	std::vector<Expr *> stores; // the roots (a variable or a field) of the lists the region stores into
	explicit Planner(Emitter &em) : e(em) {
		field = [this](GetExpr *g) { return plainField(g); };
		p.field = &field;
		helper = [this](CallExpr *c) { return isHelper(c); };
		p.helper = &helper;
		quiet = [this](Expr *x) { return isQuiet(x); };
		p.quiet = &quiet;
	}
	void asRegion() {
		append = [this](MethodCallExpr *m) {
			if (m->method != "append" || m->args.size() != 1 || !m->res || m->res->kind != Resolved::BuiltinMethod || m->object->type != ExprType::VAR || !m->object->sty) return false;
			const K k = kindOf(m->object->sty);
			return (k == K::LI || k == K::LF || k == K::LB) && !isStackArray(m->object->sty) && listVar(static_cast<VarExpr *>(m->object)->name) && own(m->object);
		};
		p.append = &append;
		text = [this](AssignStmt *a) { return a->op == TokenType::PLUS_EQ && a->value && a->target->type == ExprType::VAR && !a->target->res && a->target->sty && a->target->sty->k == TK::Str && own(a->target); };
		p.text = &text;
		deepFields = true;
	}
	bool region(Stmt *root) { // fills p; is it one?
		if (!pureStmt(root, p) || !p.hasLoop) return false;
		if (p.grown.empty()) return true;
		size_t named = 0, grows = 0;
		Emitter::visitStmts({root}, [](Stmt *) {}, [&](Expr *x) {
			if (x->type == ExprType::VAR && p.grown.count(static_cast<VarExpr *>(x)->name)) named++;
			if (x->type == ExprType::METHOD_CALL && static_cast<MethodCallExpr *>(x)->object->type == ExprType::VAR && p.grown.count(static_cast<VarExpr *>(static_cast<MethodCallExpr *>(x)->object)->name)) grows++;
		});
		for (const std::string &n : p.grown) if (p.assigned.count(n)) return false;
		return named == grows;
	}
	bool plainNames() { // every outer name the region assigns is a variable of its own: no store of a scalar reaches a field or an element
		for (const std::string &n : p.targets) {
			if (p.lets.count(n)) continue;
			VarInfo *v = e.find(n);
			if (!v || v->boxed || v->global || v->viaRef || v->isAlias || v->capBoxed || v->borrowed || v->refElem || v->eref || v->vref || !v->alive.empty() || e.refNames.count(n)) return false;
		}
		return true;
	}
	bool isQuiet(Expr *x) {
		if (!x->res || !x->res->decl || bigT(x->sty)) return false;
		const FuncStmt *d = x->res->decl;
		auto plain = [](const std::vector<Expr *> &args) {
			for (Expr *a : args) if (!a->sty || a->type == ExprType::SPREAD || (a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON)) return false;
			return true;
		};
		if (x->type == ExprType::CALL) {
			auto *c = static_cast<CallExpr *>(x);
			for (CopyMode m : c->modes) if (m != CopyMode::SHALLOW) return false;
			return !c->callee && c->res->kind == Resolved::UserFunction && plain(c->args) && e.fns.count(d) && e.writesNothing(d);
		}
		auto *m = static_cast<MethodCallExpr *>(x);
		if (m->res->kind != Resolved::Method || !plain(m->args) || m->object->type != ExprType::VAR || !m->object->sty || m->object->sty->k != TK::Class) return false;
		return (static_cast<VarExpr *>(m->object)->name == "self" ? e.cur && e.cur->cls : objVar(static_cast<VarExpr *>(m->object)->name)) && e.storesNothing(d);
	}
	bool isHelper(CallExpr *c) {
		if (c->callee || !c->res || c->res->kind != Resolved::UserFunction || !c->res->decl || !c->typeArgs.empty() || !scalarT(c->sty) || c->sty->k == TK::Fixed || bigT(c->sty)) return false;
		auto it = e.fns.find(c->res->decl);
		if (it == e.fns.end() || !it->second.f || it->second.cls || c->args.size() != it->second.f->params.size() || e.nameErrCalls.count(c) || e.rebound.count(c->res->decl->name)) return false;
		for (CopyMode m : c->modes) if (m != CopyMode::SHALLOW) return false;
		for (size_t i = 0; i < c->args.size(); i++) {
			Expr *a = c->args[i];
			if (!a->sty || a->type == ExprType::SPREAD || (a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON) || a->sty->str() != it->second.f->params[i].sty->str()) return false;
		}
		return e.helperFn(it->second);
	}
	Expr *in(Expr *x) { // a place of the helper being walked as the caller has it (null: none)
		if (!frame || !x) return x;
		if (x->type != ExprType::VAR) return nullptr;
		auto it = bind.find(static_cast<VarExpr *>(x)->name);
		return it == bind.end() ? nullptr : it->second;
	}
	std::string own(const std::string &n) { return frame ? std::to_string(frame) + ":" + n : n; } // the name of a scalar's pool

	// ---- names, places
	bool plainField(GetExpr *g) {
		if (deepFields && g->object && g->object->type == ExprType::GET && scalarT(g->sty) && !bigT(g->sty)) return deepField(g);
		if (!g->sty || !g->object || g->object->type != ExprType::VAR || !g->object->sty || g->object->sty->k != TK::Class || !classOfType(g->object->sty)) return false;
		const std::string &on = static_cast<VarExpr *>(g->object)->name;
		if (on == "self" ? !(e.cur && e.cur->cls) : !objVar(on)) return false;
		if (g->res || !e.classes.count(classOfType(g->object->sty)->name) || e.mayBeNull(g->object) || e.trackedF(g->object->sty, g->name)) return false;
		if (!(scalarT(g->sty) || listT(g->sty)) || bigT(g->sty)) return false;
		for (CInfo *x : e.classes[classOfType(g->object->sty)->name].mro) // a declared field, not a property, class variable or reflection name
			for (LetStmt *l : e.allFields(*x)) if (l->name == "self." + g->name) return true;
		return false;
	}
	bool declared(const SType *cls, const std::string &name) {
		for (CInfo *x : e.classes[cls->name].mro) for (LetStmt *l : e.allFields(*x)) if (l->name == "self." + name) return true;
		return false;
	}
	bool deepField(GetExpr *g) { // `self.opt.w`: a scalar field of an object that a field holds. A region stores no object, so `self.opt` stays the same one
		auto *o = static_cast<GetExpr *>(g->object);
		if (g->res || o->res || !o->object || o->object->type != ExprType::VAR || !o->sty || o->sty->k != TK::Class || !classOfType(o->sty) || !o->object->sty || o->object->sty->k != TK::Class || !classOfType(o->object->sty)) return false;
		const std::string &on = static_cast<VarExpr *>(o->object)->name;
		if (on == "self" ? !(e.cur && e.cur->cls) : !objVar(on) || p.assigned.count(on)) return false;
		const SType *oc = classOfType(o->object->sty), *gc = classOfType(o->sty);
		if (!e.classes.count(oc->name) || !e.classes.count(gc->name) || e.mayBeNull(o->object) || kindOf(o->sty) != K::O) return false;
		if (e.trackedF(o->object->sty, o->name) || e.trackedF(o->sty, g->name) || e.weakF(o->object->sty, o->name)) return false;
		return declared(oc, o->name) && declared(gc, g->name);
	}
	bool objVar(const std::string &n) {
		VarInfo *v = e.find(n);
		return v && v->k == K::O && !v->eref && !v->vref && !v->cpp.empty();
	}
	VarInfo *intVar(const std::string &n) { // an int variable whose value the region cannot change, or changes only under this name
		VarInfo *v = e.find(n);
		if (!v || (v->k != K::I && !(v->k == K::FX && intT(v->ty))) || v->dyn || v->typedBig || v->eref || v->vref || bigT(v->ty) || v->cpp.empty()) return nullptr;
		const bool shared = v->boxed || v->global || v->viaRef || v->isAlias || v->capBoxed || v->borrowed || v->refElem || !v->alive.empty() || e.refNames.count(n);
		if (shared && !plainTargets) return nullptr; // a store through a reference could reach it
		if ((v->viaRef || v->isAlias || v->borrowed || v->refElem || v->boxed || v->capBoxed) && (elemStores || !p.fields.empty())) return nullptr; // it can be the name of an element or a field
		return v;
	}
	bool listVar(const std::string &n) {
		VarInfo *v = e.find(n);
		return v && !p.assigned.count(n) && !v->dyn && !v->eref && !v->vref && v->tlSyncs.empty() && !v->cpp.empty() && (v->k == K::G || v->k == K::LX || isList(v->k) || (v->k == K::RG && bytesT(v->ty))) && !(v->ty && (isStackArray(v->ty) || isBitset(v->ty)));
	}
	bool rootPlace(Expr *x) { return x && rowT(x->sty) && (x->type == ExprType::VAR ? listVar(static_cast<VarExpr *>(x)->name) : x->type == ExprType::GET && plainField(static_cast<GetExpr *>(x)) && !isStackArray(x->sty)); }
	std::string placeKey(Expr *x) { return x->type == ExprType::VAR ? static_cast<VarExpr *>(x)->name : static_cast<VarExpr *>(static_cast<GetExpr *>(x)->object)->name + "." + static_cast<GetExpr *>(x)->name; }
	bool own(Expr *x) { // a list held under its own name: a local or a by-value parameter shares its storage with no other name (D227)
		if (x->type != ExprType::VAR) return false;
		VarInfo *v = e.find(static_cast<VarExpr *>(x)->name);
		return v && !v->boxed && !v->global && !v->dyn && !v->viaRef && !v->refElem && !v->borrowed && !v->eref && !v->isAlias && !v->capBoxed;
	}
	static int levels(const SType *t) { int n = 0; while (listT(t) && t->args.size() == 1) { t = t->args[0]; n++; } return n; }
	static const SType *leaf(const SType *t) { while (listT(t) && t->args.size() == 1) t = t->args[0]; return t; }
	// no store of the region changes an element of x; `flags` gets what has to be asked at run time
	bool stable(Expr *x, std::vector<std::string> &flags) {
		if (bytesT(x->sty)) return true;
		if (!plainTargets && leaf(x->sty)->k != TK::Float && !own(x)) return false; // (a store through a reference could be one of its elements)
		for (Expr *t : stores) {
			if (t->type == x->type && placeKey(t) == placeKey(x)) return false;
			if (leaf(t->sty)->k != leaf(x->sty)->k) continue;
			const int lt = levels(t->sty), lx = levels(x->sty);
			if (own(t) && own(x) && !(lt > 1 && lx > 1)) continue; // (lists of rows can share the rows)
			if (lt > 2 || lx > 2) return false;
			flags.push_back("ys::ix_apart(" + e.ex(t).c + ", " + e.ex(x).c + ")");
		}
		return true;
	}

	// ---- intervals
	std::string work() {
		std::string r;
		for (const Loop &l : loops) r += (r.empty() ? "" : ", ") + (l.turns.empty() ? "ys::rg_bad" : l.turns);
		return def("ys::rg_work(" + r + ")", true);
	}
	std::set<size_t> works; // the placeholders that are numbers of turns, not intervals
	std::string def(const std::string &t, bool isWork = false) {
		if (t.empty() || (t[0] == '\x02' && t.find('\x03') == t.size() - 1)) return t;
		for (size_t i = 0; i < defs.size(); i++) if (defs[i] == t) return "\x02" + std::to_string(i) + "\x03";
		defs.push_back(t);
		if (isWork) works.insert(defs.size() - 1);
		return "\x02" + std::to_string(defs.size() - 1) + "\x03";
	}
	static RgV of(const std::string &t) { RgV r; r.t = t; return r; }
	RgV two(const char *fn, const RgV &a, const RgV &b, const char *tail = "") {
		RgV r;
		if (!a.ok() || !b.ok()) return r;
		r.t = std::string("ys::") + fn + "(" + a.t + ", " + b.t + tail + ")";
		if (r.t.size() > 400) r.t = def(r.t);
		r.take(a);
		r.take(b);
		return r;
	}
	// the text of an index expression that reads only names, literals and fields: equal texts have equal values at one place ("" : anything else)
	static std::string canon(Expr *x) {
		long long v;
		if (intLit(x, v)) return std::to_string(v);
		switch (x->type) {
		case ExprType::VAR: return static_cast<VarExpr *>(x)->name;
		case ExprType::GET: { std::string o = canon(static_cast<GetExpr *>(x)->object); return o.empty() ? "" : o + "." + static_cast<GetExpr *>(x)->name; }
		case ExprType::INDEX: { std::string a = canon(static_cast<IndexExpr *>(x)->base), b = canon(static_cast<IndexExpr *>(x)->index); return a.empty() || b.empty() ? "" : a + "[" + b + "]"; }
		case ExprType::BINARY: {
			auto *b = static_cast<BinExpr *>(x);
			if (b->unary || !b->left || !b->right) return "";
			std::string l = canon(b->left), r = canon(b->right);
			return l.empty() || r.empty() ? "" : "(" + l + " " + std::to_string((int)b->op) + " " + r + ")";
		}
		default: return "";
		}
	}
	Ent *entry(const std::string &n) { for (size_t i = scope.size(); i-- > 0;) if (scope[i].name == n) return &scope[i]; return nullptr; }
	RgV var(const std::string &n) {
		if (Ent *en = entry(n)) return !en->v.ok() && deep && en->pool ? pool(own(n)) : en->v;
		if (frame || p.assigned.count(n)) return {};
		VarInfo *v = intVar(n);
		return v ? of("ys::rg_at(" + e.ex(varNode(n)).c + ")") : RgV{};
	}
	RgV pool(const std::string &key) {
		auto it = classOf.find(key);
		return it == classOf.end() ? RgV{} : of("\x02" + std::to_string(classes[(size_t)it->second].def) + "\x03");
	}
	size_t ahead = 0; // 1: the condition of a `while` is looked at before its loop is entered
	std::map<std::string, Expr *> nodes; // a VarExpr of each name met (for its type)
	Expr *varNode(const std::string &n) { return nodes[n]; }
	RgV rg(Expr *x) {
		if (!intE(x)) return {};
		long long lv;
		if (intLit(x, lv)) return of("ys::rg_at(" + std::to_string(lv) + ")");
		switch (x->type) {
		case ExprType::VAR: { auto &n = static_cast<VarExpr *>(x)->name; nodes[n] = x; return x->res ? RgV{} : var(n); }
		case ExprType::GET: {
			auto *g = static_cast<GetExpr *>(x);
			if (!plainField(g) || p.fields.count(g->name) || !plainTargets) return {}; // (a store through a reference could be this field)
			if (g->object->type == ExprType::GET && !e.rawEm.count(g)) return {}; // (not read in front of the region)
			Em v = e.ex(g);
			return v.k == K::I && !v.big ? of("ys::rg_at(" + v.c + ")") : RgV{};
		}
		case ExprType::TERNARY: { auto *t = static_cast<TernaryExpr *>(x); return two("rg_or", rg(t->trueBranch), rg(t->falseBranch)); }
		case ExprType::BINARY: {
			auto *b = static_cast<BinExpr *>(x);
			if (b->unary || b->bar || b->res || !b->left || !b->right) return {};
			const char *fn = b->op == TokenType::PLUS ? "rg_add" : b->op == TokenType::MINUS ? "rg_sub" : b->op == TokenType::STAR ? "rg_mul" : b->op == TokenType::MOD ? "rg_mod" : b->op == TokenType::FLOOR_DIV ? "rg_div" : nullptr;
			if (!fn) return {};
			RgV r = two(fn, rg(b->left), rg(b->right));
			if (r.ok() && b->op == TokenType::MINUS) if (Ent *en = entry(diffKey(b->left, b->right))) if (en->v.ok()) { // `if w[i] <= j: dp[j - w[i]]`
				r.t = "ys::rg_max(" + r.t + ", " + en->v.t + ")";
				r.flags.insert(r.flags.end(), en->v.flags.begin(), en->v.flags.end());
			}
			if (r.ok()) (b->op == TokenType::MOD || b->op == TokenType::FLOOR_DIV ? r.div : r.safe).push_back(b);
			return r;
		}
		case ExprType::CALL: {
			auto *c = static_cast<CallExpr *>(x);
			if (auto it = results.find(c); it != results.end()) return deep || !pools(it->second.t) ? it->second : RgV{};
			if (!builtinFn(x) || c->args.empty()) return {};
			if (c->name == "length" || c->name == "len") {
				Expr *a = c->args[0];
				if (rootPlace(in(a))) return of("ys::rg_at((int64_t)" + e.ex(in(a)).c + ".size())");
				if (listT(a->sty) && a->type == ExprType::INDEX && rootPlace(in(static_cast<IndexExpr *>(a)->base))) { // `length(a[i])`
					RgV i = rg(static_cast<IndexExpr *>(a)->index), r;
					if (!i.ok()) return {};
					r.t = def("ys::rg_len(" + work() + ", " + e.ex(in(static_cast<IndexExpr *>(a)->base)).c + ", " + i.t + ")");
					r.take(i);
					return r;
				}
				return {};
			}
			if (c->name == "abs") { RgV a = rg(c->args[0]); return two("rg_max", a, two("rg_sub", of("ys::rg_at(0)"), a)); }
			if (c->name == "int" && c->args.size() == 1) return rg(c->args[0]); // (of an int or a fixed-width number: the same value)
			RgV r = rg(c->args[0]);
			for (size_t i = 1; i < c->args.size(); i++) r = two(c->name == "min" ? "rg_min" : "rg_max", r, rg(c->args[i]));
			return c->args.size() > 1 ? r : RgV{};
		}
		case ExprType::INDEX: { // an element of a flat int list the region does not store into: read once, when that is less work than the loops
			auto *ix = static_cast<IndexExpr *>(x);
			if (bytesT(ix->base->sty)) return of("ys::Rg{0, 255, 0}");
			if (deep) return element(ix);
			Expr *lb = in(ix->base);
			if (!rootPlace(lb) || kindOf(lb->sty) != K::LI) return {};
			RgV i = rg(ix->index), r;
			if (!i.ok() || std::bitset<32>(i.mask).count() >= loops.size() + ahead) return {};
			if (!stable(lb, r.flags)) return {};
			r.take(i);
			r.t = def("ys::rg_el(" + work() + ", " + e.ex(lb).c + ", " + i.t + ")");
			return r;
		}
		default: return {};
		}
	}

	// ---- the values of an element, the pools (D236)
	Expr *rootOf(IndexExpr *ix) { Expr *r = ix; while (r->type == ExprType::INDEX) r = static_cast<IndexExpr *>(r)->base; return in(r); }
	bool pools(const std::string &t) { // is a pool in it?
		for (size_t i = 0; (i = t.find('\x02', i)) != std::string::npos; i++) {
			const size_t n = std::stoul(t.substr(i + 1));
			for (const Class &c : classes) if (c.def == n) return true;
			if (pools(defs[n])) return true;
		}
		return false;
	}
	bool pooled(Expr *root) { std::vector<std::string> f; return !stable(root, f); } // a store of the region can reach its elements
	RgV element(IndexExpr *ix) {
		Expr *root = rootOf(ix);
		if (!rootPlace(root) || !listK(root->sty)) return {};
		if (pooled(root)) return pool("[]");
		RgV r;
		std::string q;
		size_t dims = 0;
		for (Expr *x = ix; x->type == ExprType::INDEX; x = static_cast<IndexExpr *>(x)->base) {
			RgV i = rg(static_cast<IndexExpr *>(x)->index);
			if (!i.ok()) return {};
			r.take(i);
			q = ", " + i.t + q;
			dims++;
		}
		if (dims >= loops.size() + ahead && std::bitset<32>(r.mask).count() >= loops.size() + ahead) return {}; // looking at them would take as long as the loops
		stable(root, r.flags);
		r.safe.clear(); r.div.clear();
		r.t = def("ys::rg_els(" + work() + ", " + e.ex(root).c + q + ")");
		return r;
	}
	bool listK(const SType *t) { return intT(leaf(t)); }
	struct AV { bool ok = false; std::string grow, base; }; // a value of { itself + grow } or { base }, itself: a value of the class being stored into
	std::string span(Expr *x, std::vector<std::string> &flags) { // the interval of x with every pool as an interval ("": not known)
		deep = true;
		RgV r = rg(x);
		deep = false;
		flags.insert(flags.end(), r.flags.begin(), r.flags.end());
		return r.t;
	}
	std::string keyOf(Expr *x) { // the pool an expression names ("": none)
		if (!intE(x)) return "";
		if (x->type == ExprType::VAR) { Ent *en = entry(static_cast<VarExpr *>(x)->name); return !x->res && en && en->pool && !en->v.ok() ? own(static_cast<VarExpr *>(x)->name) : ""; }
		if (x->type == ExprType::INDEX) { Expr *r = rootOf(static_cast<IndexExpr *>(x)); return rootPlace(r) && listK(r->sty) && pooled(r) ? "[]" : ""; }
		return "";
	}
	bool reads(Expr *x, int cls) {
		bool r = false;
		Emitter::visit(x, [&](Expr *y) { const std::string k = listT(y->sty) && rootPlace(in(y)) && listK(y->sty) && pooled(in(y)) ? "[]" : keyOf(y); if (!k.empty() && classOf.count(k) && classOf[k] == cls) r = true; });
		return r;
	}
	static std::string call2(const char *fn, const std::string &a, const std::string &b) { return a.empty() || b.empty() ? "" : std::string("ys::") + fn + "(" + a + ", " + b + ")"; }
	static std::string either(const std::string &a, const std::string &b) { return a.empty() ? b : b.empty() || a == b ? a : call2("rg_or", a, b); }
	AV value(Expr *x, int cls, std::vector<std::string> &flags) {
		AV r;
		if (!intE(x)) return r;
		if (!reads(x, cls)) { r.base = span(x, flags); r.ok = !r.base.empty(); return r; }
		if (!keyOf(x).empty() && classOf[keyOf(x)] == cls) { r.grow = "ys::rg_at(0)"; r.ok = true; return r; } // (an index only says which element)
		auto join = [&](const AV &a, const AV &b) { AV j; j.ok = a.ok && b.ok; j.grow = either(a.grow, b.grow); j.base = either(a.base, b.base); return j; };
		if (x->type == ExprType::TERNARY) { auto *t = static_cast<TernaryExpr *>(x); return join(value(t->trueBranch, cls, flags), value(t->falseBranch, cls, flags)); }
		if (x->type == ExprType::CALL && (static_cast<CallExpr *>(x)->name == "min" || static_cast<CallExpr *>(x)->name == "max") && builtinFn(x)) {
			auto *c = static_cast<CallExpr *>(x);
			r = value(c->args[0], cls, flags);
			for (size_t i = 1; i < c->args.size(); i++) r = join(r, value(c->args[i], cls, flags));
			return r;
		}
		if (x->type != ExprType::BINARY) return r;
		auto *b = static_cast<BinExpr *>(x);
		if (b->unary || b->bar || b->res || !b->left || !b->right) return r;
		return arith(b->op, value(b->left, cls, flags), value(b->right, cls, flags), b->op == TokenType::MOD ? span(b->right, flags) : "");
	}
	AV arith(TokenType op, const AV &a, const AV &b, const std::string &divisor) {
		AV r;
		if (op == TokenType::MOD) { r.base = divisor.empty() ? "" : "ys::rg_modb(" + divisor + ")"; r.ok = !divisor.empty(); return r; }
		if (!a.ok || !b.ok || (op != TokenType::PLUS && op != TokenType::MINUS)) return r;
		if (!b.grow.empty() && (op == TokenType::MINUS || !a.grow.empty())) return r; // two values of the class: no bound by turns
		const char *fn = op == TokenType::PLUS ? "rg_add" : "rg_sub";
		if (!b.grow.empty()) { r.grow = call2("rg_add", b.grow, a.base); r.base = call2(fn, a.base, b.base); }
		else { r.grow = a.grow.empty() ? "" : call2(fn, a.grow, b.base); r.base = call2(fn, a.base, b.base); }
		r.ok = true;
		return r;
	}
	void stored(const std::string &key, const AV &v, const std::vector<std::string> &flags, bool fresh = false, Expr *self = nullptr) {
		auto it = classOf.find(key);
		if (it == classOf.end()) return;
		Class &c = classes[(size_t)it->second];
		if (fresh) c.level = std::min(c.level, loops.size());
		c.flags.insert(c.flags.end(), flags.begin(), flags.end());
		if (!v.ok) { c.ok = false; return; }
		c.base = either(c.base, v.base);
		if (!v.grow.empty() && !self) c.moves = true;
		if (v.grow.empty() || v.grow == "ys::rg_at(0)") return;
		std::vector<std::string> n;
		n.reserve(loops.size());
		for (const Loop &l : loops) n.push_back(l.counted ? l.turns : "");
		c.grow.push_back({v.grow, n, self && self->type == ExprType::INDEX ? hits(static_cast<IndexExpr *>(self)->index, n) : n});
	}
	// `target op= value`, or `target = value`
	void store(const std::string &key, Expr *target, TokenType op, Expr *val, const void *node) {
		std::vector<std::string> flags;
		const TokenType o = op == TokenType::PLUS_EQ ? TokenType::PLUS : op == TokenType::MINUS_EQ ? TokenType::MINUS : op == TokenType::STAR_EQ ? TokenType::STAR : op == TokenType::MOD_EQ ? TokenType::MOD : op == TokenType::FLOOR_DIV_EQ ? TokenType::FLOOR_DIV : op;
		if (o != op && target && intE(target)) calc(node, o, target, val, target->sty);
		if (key.empty() || !classOf.count(key)) return;
		const int cls = classOf[key];
		AV v = value(val, cls, flags);
		if (op != TokenType::ASSIGN) v = o == op ? AV{} : arith(o, value(target, cls, flags), v, o == TokenType::MOD ? span(val, flags) : "");
		stored(key, v, flags, !target, o != op ? target : nullptr);
	}
	// the turns of the loops around `x[.. , ix] += v` that can meet one element: a loop whose variable alone decides which element it is meets it once
	std::vector<std::string> hits(Expr *ix, std::vector<std::string> n) {
		auto loopOf = [&](Expr *x) -> size_t { // the loop x is the variable of
			if (x->type != ExprType::VAR || x->res) return 99;
			const std::string &v = static_cast<VarExpr *>(x)->name;
			if (p.lets.count(v) || p.targets.count(v)) return 99;
			for (size_t i = loops.size(); i-- > 0;) if (loops[i].s->type == StmtType::FOR_EACH && static_cast<ForEachStmt *>(loops[i].s)->loopVars[0] == v) return i;
			return 99;
		};
		if (frame) return n;
		const size_t l = loopOf(ix);
		if (l != 99) { n[l] = "ys::rg_at(0)"; return n; }
		if (ix->type != ExprType::BINARY || static_cast<BinExpr *>(ix)->unary || (static_cast<BinExpr *>(ix)->op != TokenType::PLUS && static_cast<BinExpr *>(ix)->op != TokenType::MINUS)) return n;
		auto *b = static_cast<BinExpr *>(ix);
		for (int side = 0; side < 2; side++) {
			Expr *v = side ? b->right : b->left, *o = side ? b->left : b->right;
			const size_t k = loopOf(v);
			if (k == 99 || n[k].empty()) continue;
			std::vector<std::string> none;
			if (o->type == ExprType::BINARY && static_cast<BinExpr *>(o)->op == TokenType::STAR && b->op == TokenType::PLUS) { // u * N + v, v in 0 .. N - 1
				auto *m = static_cast<BinExpr *>(o);
				for (int q = 0; q < 2; q++) {
					const size_t u = loopOf(q ? m->right : m->left);
					const std::string w = span(q ? m->left : m->right, none), sv = span(v, none);
					if (u == 99 || u == k || n[u].empty() || w.empty() || sv.empty() || !none.empty()) continue;
					n[u] = "ys::rg_once(" + sv + ", " + w + ", " + n[u] + ")";
					n[k] = "ys::rg_once(" + sv + ", " + w + ", " + n[k] + ")";
					return n;
				}
			}
			const std::string c = span(o, none); // v + c, c the same all the time
			if (!c.empty() && none.empty()) { n[k] = "ys::rg_once(" + c + ", " + n[k] + ")"; return n; }
		}
		return n;
	}
	void calc(const void *node, TokenType op, Expr *l, Expr *r, TypeP ty) { // an int operation: noted with the question that makes its check needless
		if ((!frame && (loops.empty() || !loops.back().inner)) || !intE(l) || !intE(r)) return;
		const char *fn = op == TokenType::PLUS ? "rg_add" : op == TokenType::MINUS ? "rg_sub" : op == TokenType::STAR ? "rg_mul" : op == TokenType::MOD || op == TokenType::FLOOR_DIV ? "" : nullptr;
		if (!fn) return;
		Calc c{frame ? owner : loops.back().s, node, "", !*fn, {}, frame};
		const std::string a = span(l, c.flags), b = span(r, c.flags);
		if (a.empty() || b.empty()) { badFrames.insert(frame); return; }
		c.q = c.div ? "ys::rg_pos(" + a + ", " + b + ")" : (ty && ty->k == TK::Fixed ? "ys::rg_ty<" + cppT(ty) + ">(" : "ys::rg_ok(") + call2(fn, a, b) + ")";
		if (c.q.size() < 3000) calcs.push_back(c); else badFrames.insert(frame);
	}
	// the pools of the region and which of them feed each other
	void findPools(const std::vector<Stmt *> &region) {
		std::map<std::string, std::set<std::string>> dep;
		auto key = [&](Expr *x) -> std::string {
			if (listT(x->sty) && x->type != ExprType::INDEX) return rootPlace(in(x)) && listK(x->sty) && pooled(in(x)) ? "[]" : ""; // (an argument)
			if (!intE(x)) return "";
			if (x->type == ExprType::VAR) { auto &n = static_cast<VarExpr *>(x)->name; return p.lets.count(n) || p.targets.count(n) ? own(n) : ""; }
			if (x->type == ExprType::CALL) return "";
			if (x->type == ExprType::INDEX) { Expr *r = rootOf(static_cast<IndexExpr *>(x)); return rootPlace(r) && listK(r->sty) && pooled(r) ? "[]" : ""; }
			return "";
		};
		auto feed = [&](const std::string &to, Expr *v) { if (to.empty()) return; dep[to]; if (v) Emitter::visit(v, [&](Expr *x) { const std::string k = key(x); if (!k.empty()) { dep[to].insert(k); dep[k]; } }); };
		if (frame) for (const std::string &n : p.targets) feed(own(n), nullptr);
		Emitter::visitStmts(region, [&](Stmt *s) {
			if (s->type == StmtType::LET) { auto *l = static_cast<LetStmt *>(s); if (intE(l->value) && (!l->sty || intT(l->sty))) feed(own(l->name), l->value); }
			else if (s->type == StmtType::ASSIGN) feed(key(static_cast<AssignStmt *>(s)->target), static_cast<AssignStmt *>(s)->value);
		}, [&](Expr *x) { if (x->type == ExprType::INC_DEC) feed(key(static_cast<IncDecExpr *>(x)->expr), nullptr); });
		std::map<std::string, std::set<std::string>> reach;
		for (auto &kv : dep) {
			std::vector<std::string> todo{kv.first};
			while (!todo.empty()) { const std::string n = todo.back(); todo.pop_back(); for (const std::string &m : dep[n]) if (reach[kv.first].insert(m).second) todo.push_back(m); }
		}
		for (auto &kv : dep) {
			if (classOf.count(kv.first)) continue;
			const int c = (int)classes.size();
			classes.emplace_back();
			classes.back().def = defs.size();
			defs.push_back(""); // its interval: known after the walk
			classOf[kv.first] = c;
			for (const std::string &o : reach[kv.first]) if (reach[o].count(kv.first)) classOf[o] = c;
			for (auto &m : classOf) if (m.second == c) classes[(size_t)c].members++;
		}
	}
	void solvePools() {
		std::map<size_t, Class *> at;
		for (Class &k : classes) {
			at[k.def] = &k;
			std::string t = k.base;
			for (auto &g : k.grow) {
				std::string n;
				const std::vector<std::string> &tn = k.moves || k.members > 1 ? g.turns : g.hits;
				for (size_t i = std::min(k.level, tn.size()); i < tn.size(); i++) { if (tn[i].empty()) k.ok = false; n += ", " + tn[i]; }
				t = call2("rg_add", t, "ys::rg_steps(" + g.step + n + ")");
			}
			defs[k.def] = k.ok && !t.empty() ? t : "ys::rg_bad";
		}
		// what a class needs, everything that names it needs
		std::function<void(const std::string &, std::vector<std::string> &, std::set<size_t> &)> need = [&](const std::string &t, std::vector<std::string> &f, std::set<size_t> &seen) {
			for (size_t i = 0; (i = t.find('\x02', i)) != std::string::npos; i++) {
				const size_t n = std::stoul(t.substr(i + 1));
				if (!seen.insert(n).second) continue;
				if (at.count(n)) f.insert(f.end(), at[n]->flags.begin(), at[n]->flags.end());
				need(defs[n], f, seen);
			}
		};
		std::function<bool(const std::string &, std::set<size_t> &)> known = [&](const std::string &t, std::set<size_t> &seen) { // no class without a bound in it
			for (size_t i = 0; (i = t.find('\x02', i)) != std::string::npos; i++) {
				const size_t n = std::stoul(t.substr(i + 1));
				if (!seen.insert(n).second) continue;
				if (defs[n] == "ys::rg_bad" || !known(defs[n], seen)) return false;
			}
			return true;
		};
		std::vector<Calc> keep;
		for (Calc &c : calcs) { std::set<size_t> a; if (c.frame && !known(c.q, a)) badFrames.insert(c.frame); }
		for (Calc &c : calcs) {
			std::set<size_t> a, b;
			if ((c.frame && badFrames.count(c.frame)) || !known(c.q, a)) continue;
			need(c.q, c.flags, b);
			keep.push_back(c);
		}
		calcs = std::move(keep);
	}

	// ---- conditions
	static std::string diffKey(Expr *l, Expr *r) {
		const std::string a = canon(l), b = canon(r);
		return a.empty() || b.empty() ? "?" : a + " - " + b;
	}
	// l >= r (k 0) or l > r (k 1) holds from here on: so does l - r >= k, until a name in it changes. Elements in it must not change either
	void differ(Expr *l, Expr *r, int k) {
		long long v;
		if (intLit(l, v) || intLit(r, v)) return;
		Ent en{diffKey(l, r), of("ys::rg_at(" + std::to_string(k) + ")"), {}};
		bool ok = en.name != "?";
		for (Expr *q : {l, r}) Emitter::visit(q, [&](Expr *x) {
			if (x->type == ExprType::VAR) en.deps.insert(static_cast<VarExpr *>(x)->name);
			else if (x->type == ExprType::GET) { if (!plainField(static_cast<GetExpr *>(x)) || p.fields.count(static_cast<GetExpr *>(x)->name) || !plainTargets) ok = false; }
			else if (x->type == ExprType::INDEX) {
				Expr *b = x;
				while (b->type == ExprType::INDEX) b = static_cast<IndexExpr *>(b)->base;
				if (!rootPlace(b) || !stable(b, en.v.flags)) ok = false;
			}
		});
		for (const std::string &n : en.deps) if (!entry(n) && p.assigned.count(n)) ok = false;
		if (ok) scope.push_back(en);
	}
	void touch(const std::string &n) { for (Ent &en : scope) if (en.deps.count(n)) en.v = RgV{}; } // n gets another value (or another variable gets the name)
	static bool intE(Expr *x) { return x && intT(x->sty); }
	void refine(Expr *c, bool yes) { // pushes narrower entries for the variables `c` (or its negation) compares
		if (!c || c->type != ExprType::BINARY) return;
		auto *b = static_cast<BinExpr *>(c);
		if (b->res || b->bar || b->unary || !b->left || !b->right) return;
		if (b->op == TokenType::AND ? yes : b->op == TokenType::OR && !yes) {
			refine(b->left, yes);
			refine(b->right, yes);
			std::vector<Expr *> parts;
			split(c, yes, parts);
			between(parts, yes);
			return;
		}
		if (!intE(b->left) || !intE(b->right)) return;
		int op = b->op == TokenType::LT ? 0 : b->op == TokenType::LTE ? 1 : b->op == TokenType::GT ? 2 : b->op == TokenType::GTE ? 3 : b->op == TokenType::STRICT_EQ ? 4 : b->op == TokenType::STRICT_NEQ ? 5 : -1;
		if (op < 0) return;
		if (!yes) op = op == 0 ? 3 : op == 1 ? 2 : op == 2 ? 1 : op == 3 ? 0 : op == 4 ? 5 : 4;
		if (op == 5) return;
		if (op != 4) { if (op >= 2) differ(b->left, b->right, op == 2); else differ(b->right, b->left, op == 0); }
		const RgV l = rg(b->left), r = rg(b->right);
		auto one = [&](Expr *x, const RgV &a, const RgV &o, int k) {
			if (x->type != ExprType::VAR || x->res || !a.ok() || !o.ok()) return;
			const char *fn = k < 2 ? "rg_lt" : k < 4 ? "rg_gt" : "rg_eq";
			Ent en{static_cast<VarExpr *>(x)->name, two(fn, a, o, k == 4 ? "" : k & 1 ? ", true" : ", false"), {}};
			// `if i < m * k` narrows i by nothing when `m * k` leaves 64 bits (rg_lt gives i back): what holds for i says nothing about the operations of the other side
			en.v.safe = a.safe;
			en.v.div = a.div;
			en.v.mask = a.mask;
			scope.push_back(en);
		};
		one(b->left, l, r, op);
		one(b->right, r, l, op == 4 ? 4 : (op + 2) % 4);
	}

	static void split(Expr *x, bool yes, std::vector<Expr *> &to) { // the parts of `a and b` (of `a or b`, which does not hold)
		auto *b = x->type == ExprType::BINARY ? static_cast<BinExpr *>(x) : nullptr;
		if (b && b->op == (yes ? TokenType::AND : TokenType::OR) && !b->res && !b->bar && !b->unary) { split(b->left, yes, to); split(b->right, yes, to); }
		else to.push_back(x);
	}
	// `while cand >= 0 and cand < i`: what nothing is known of (`cand = prev[cand]`) lies between the two bounds, here until it is set again. yes: the parts hold, else none of them does
	void between(const std::vector<Expr *> &conj, bool yes) {
		struct Two { RgV lo, hi; };
		std::map<std::string, Two> bounds;
		for (Expr *c : conj) {
			if (!c || c->type != ExprType::BINARY) continue;
			auto *b = static_cast<BinExpr *>(c);
			if (b->res || b->bar || b->unary || !intE(b->left) || !intE(b->right)) continue;
			int op = b->op == TokenType::LT ? 0 : b->op == TokenType::LTE ? 1 : b->op == TokenType::GT ? 2 : b->op == TokenType::GTE ? 3 : -1;
			if (op < 0) continue;
			if (!yes) op = 3 - op;
			for (int side = 0; side < 2; side++) {
				Expr *v = side ? b->right : b->left;
				if (v->type != ExprType::VAR || v->res || rg(v).ok()) continue;
				RgV o = rg(side ? b->left : b->right);
				if (!o.ok()) continue;
				const int k = side ? (op + 2) % 4 : op;
				if (!(k & 1)) o = two(k ? "rg_add" : "rg_sub", o, of("ys::rg_at(1)"));
				RgV &to = k < 2 ? bounds[static_cast<VarExpr *>(v)->name].hi : bounds[static_cast<VarExpr *>(v)->name].lo;
				if (!to.ok()) to = o;
			}
		}
		for (auto &kv : bounds) {
			if (!kv.second.lo.ok() || !kv.second.hi.ok()) continue;
			RgV r = two("rg_up", kv.second.lo, kv.second.hi, ", true");
			r.t = def(r.t);
			r.safe.clear(); r.div.clear(); // (the bounds are computed as written)
			r.mask = (1u << loops.size()) - 1;
			scope.push_back({kv.first, r, {}});
		}
	}

	// ---- the walk
	static void assignedIn(const std::vector<Stmt *> &b, std::set<std::string> &out) {
		Emitter::visitStmts(b, [&](Stmt *s) {
			if (s->type == StmtType::LET) out.insert(static_cast<LetStmt *>(s)->name);
			else if (s->type == StmtType::ASSIGN && static_cast<AssignStmt *>(s)->target->type == ExprType::VAR) out.insert(static_cast<VarExpr *>(static_cast<AssignStmt *>(s)->target)->name);
			else if (s->type == StmtType::FOR_EACH) out.insert(static_cast<ForEachStmt *>(s)->loopVars[0]);
		}, [&](Expr *x) { if (x->type == ExprType::INC_DEC && static_cast<IncDecExpr *>(x)->expr->type == ExprType::VAR) out.insert(static_cast<VarExpr *>(static_cast<IncDecExpr *>(x)->expr)->name); });
	}
	static size_t size(const std::vector<Stmt *> &b) { size_t n = 0; Emitter::visitStmts(b, [&](Stmt *) { n++; }, [&](Expr *) { n++; }); return n; }
	static bool exactCopy(Stmt *l) { return size(l->type == StmtType::FOR_EACH ? static_cast<ForEachStmt *>(l)->body : static_cast<WhileStmt *>(l)->body) <= 400; } // (the loop is written once more)
	static bool isLoop(Stmt *s) { return s->type == StmtType::FOR_EACH || s->type == StmtType::WHILE || s->type == StmtType::FOR; }
	static const std::vector<Stmt *> &bodyOf(Stmt *l) { return l->type == StmtType::FOR_EACH ? static_cast<ForEachStmt *>(l)->body : l->type == StmtType::FOR ? static_cast<ForStmt *>(l)->body : static_cast<WhileStmt *>(l)->body; }
	static bool midLoop(const std::vector<Stmt *> &b) { // the loops in b hold no loop (b is written twice)
		bool any = false, ok = true;
		Emitter::visitStmts(b, [&](Stmt *s) { if (isLoop(s)) { any = true; if (hasLoop(bodyOf(s))) ok = false; } }, [](Expr *) {});
		return any && ok && size(b) <= 400;
	}
	static bool hasLoop(const std::vector<Stmt *> &b) {
		bool r = false;
		Emitter::visitStmts(b, [&](Stmt *s) { if (isLoop(s)) r = true; }, [](Expr *) {});
		return r;
	}
	void expr(Expr *x) { // the list accesses of an expression, in the order and under the conditions they are evaluated
		if (!x) return;
		if (x->type == ExprType::BINARY && !static_cast<BinExpr *>(x)->unary && (static_cast<BinExpr *>(x)->op == TokenType::AND || static_cast<BinExpr *>(x)->op == TokenType::OR)) {
			auto *b = static_cast<BinExpr *>(x);
			expr(b->left);
			const size_t n = scope.size();
			refine(b->left, b->op == TokenType::AND);
			expr(b->right);
			scope.resize(n);
			return;
		}
		if (x->type == ExprType::TERNARY) {
			auto *t = static_cast<TernaryExpr *>(x);
			expr(t->condition);
			const size_t n = scope.size();
			refine(t->condition, true); expr(t->trueBranch); scope.resize(n);
			refine(t->condition, false); expr(t->falseBranch); scope.resize(n);
			return;
		}
		if (x->type == ExprType::INDEX) { access(static_cast<IndexExpr *>(x)); return; }
		Emitter::kids(x, [&](Expr *k) { expr(k); });
		if (x->type == ExprType::CALL && !frame && isHelper(static_cast<CallExpr *>(x))) enterHelper(static_cast<CallExpr *>(x));
		if (x->type == ExprType::BINARY && intE(x)) { auto *b = static_cast<BinExpr *>(x); if (!b->unary && !b->bar && !b->res && b->left && b->right) calc(b, b->op, b->left, b->right, b->sty); }
	}
	// a call of a helper: its body with the intervals of the arguments. When all of it is known, the exact copy of the loop calls the exact copy of the helper
	void enterHelper(CallExpr *c) {
		if (loops.empty() || !loops.back().inner) return;
		FuncStmt *f = e.fns.find(c->res->decl)->second.f;
		std::vector<Ent> ents;
		std::map<std::string, Expr *> lists;
		std::vector<std::pair<std::string, RgV>> ints;
		for (size_t i = 0; i < c->args.size(); i++) {
			const std::string &n = f->params[i].name;
			if (rowT(c->args[i]->sty)) { if (!rootPlace(c->args[i])) return; lists[n] = c->args[i]; continue; }
			if (!intE(c->args[i])) continue;
			deep = true;
			RgV v = rg(c->args[i]);
			deep = false;
			if (v.ok()) v.t = def(v.t);
			v.safe.clear(); v.div.clear();
			ents.push_back({n, v, {}, true});
			ints.push_back({n, v});
		}
		Pure q;
		q.ret = true;
		pureBlock(f->body, q);
		std::swap(p, q);
		std::swap(scope, ents);
		std::swap(bind, lists);
		RgV got, *const outer = ret;
		bool first = true;
		ret = &got;
		retFirst = &first;
		frame = ++frames;
		owner = loops.back().s;
		findPools(f->body);
		for (auto &a : ints) if (classOf.count(own(a.first))) { AV v; v.ok = a.second.ok(); v.base = a.second.t; stored(own(a.first), v, a.second.flags, true); }
		calcs.push_back({owner, c, "ys::leaf_ok()", false, {}, frame});
		block(f->body);
		frame = 0;
		ret = outer;
		std::swap(p, q);
		std::swap(scope, ents);
		std::swap(bind, lists);
		got.mask &= (1u << loops.size()) - 1;
		got.safe.clear(); got.div.clear();
		if (got.ok()) { got.t = def(got.t); results[c] = got; }
	}
	bool *retFirst = nullptr;
	void access(IndexExpr *ix) {
		std::vector<IndexExpr *> chain;
		Expr *r = ix;
		while (r->type == ExprType::INDEX) { chain.insert(chain.begin(), static_cast<IndexExpr *>(r)); r = static_cast<IndexExpr *>(r)->base; }
		for (IndexExpr *c : chain) expr(c->index);
		r = in(r);
		if (frame) {
			Calc c{owner, nullptr, "", false, {}, frame};
			bool ok = rootPlace(r);
			for (IndexExpr *i : chain) {
				long long lv;
				if (!ok || (intLit(i->index, lv) && lv < 0)) { ok = false; break; }
				const std::string t = span(i->index, c.flags);
				if (t.empty()) ok = false;
				c.q += ", " + t;
			}
			if (!ok) { badFrames.insert(frame); return; }
			c.q = "ys::rg_fit(" + work() + ", " + e.ex(r).c + c.q + ")";
			calcs.push_back(c);
			return;
		}
		if (loops.empty() || !(loops.back().inner || loops.back().mid) || !rootPlace(r)) return;
		if (loops.back().mid) mids.insert(loops.back().s);
		Acc a;
		a.loop = loops.back().s; a.root = r; a.depth = loops.size();
		for (IndexExpr *c : chain) {
			long long lv;
			if (intLit(c->index, lv) && lv < 0) break; // counts from the end
			RgV v = rg(c->index);
			if (!v.ok()) break;
			a.idx.push_back(v);
			a.chain.push_back(c);
		}
		if (a.chain.empty()) return;
		a.list = e.ex(r).c;
		a.work = work();
		a.intElem = a.chain.size() == chain.size() && ix->sty && ix->sty->k == TK::Int && !bigT(ix->sty);
		accs.push_back(a);
	}
	void block(const std::vector<Stmt *> &b) {
		const size_t n = scope.size();
		for (Stmt *s : b) stmt(s);
		// what the block declared goes; an outer name it assigned was updated in place, the caller forgets it
		while (scope.size() > n) scope.pop_back();
	}
	void set(const std::string &n, const RgV &v) { touch(n); if (Ent *en = entry(n)) { en->v = v; if (en->v.ok()) en->v.t = def(en->v.t); } }
	void stmt(Stmt *s) {
		switch (s->type) {
		case StmtType::LET: {
			auto *l = static_cast<LetStmt *>(s);
			expr(l->value);
			RgV v = rg(l->value);
			if (l->sty && !intT(l->sty)) v = RgV{};
			if (v.ok()) v.t = def(v.t);
			store(own(l->name), nullptr, TokenType::ASSIGN, l->value, l);
			touch(l->name);
			scope.push_back({l->name, v, {}, intE(l->value) && (!l->sty || intT(l->sty))});
			return;
		}
		case StmtType::ASSIGN: {
			auto *a = static_cast<AssignStmt *>(s);
			if (a->op != TokenType::ASSIGN || a->target->type != ExprType::VAR) expr(a->target);
			expr(a->value);
			if (intE(a->target)) {
				if (a->target->type == ExprType::VAR) store(own(static_cast<VarExpr *>(a->target)->name), a->target, a->op, a->value, a);
				else store(a->target->type == ExprType::INDEX ? "[]" : "", a->target, a->op, a->value, a);
			}
			if (a->target->type != ExprType::VAR) return;
			const std::string &n = static_cast<VarExpr *>(a->target)->name;
			nodes[n] = a->target;
			RgV v;
			if (a->op == TokenType::ASSIGN) v = rg(a->value);
			else if (a->op == TokenType::PLUS_EQ || a->op == TokenType::MINUS_EQ) v = two(a->op == TokenType::PLUS_EQ ? "rg_add" : "rg_sub", var(n), rg(a->value));
			set(n, v);
			return;
		}
		case StmtType::EXPR: { // `k++`, `xs.append(v)`
			if (static_cast<ExprStmt *>(s)->expr->type == ExprType::METHOD_CALL) { expr(static_cast<MethodCallExpr *>(static_cast<ExprStmt *>(s)->expr)->args[0]); return; }
			auto *i = static_cast<IncDecExpr *>(static_cast<ExprStmt *>(s)->expr);
			const std::string &n = static_cast<VarExpr *>(i->expr)->name;
			nodes[n] = i->expr;
			store(own(n), i->expr, i->isIncrement ? TokenType::PLUS_EQ : TokenType::MINUS_EQ, one(), i);
			set(n, two(i->isIncrement ? "rg_add" : "rg_sub", var(n), of("ys::rg_at(1)")));
			return;
		}
		case StmtType::IF: {
			auto *i = static_cast<IfStmt *>(s);
			const size_t n = scope.size();
			std::set<std::string> ch;
			auto branch = [&](const std::vector<Stmt *> &b) { const std::vector<Ent> keep = scope; block(b); scope = keep; assignedIn(b, ch); };
			expr(i->condition);
			{ const size_t m = scope.size(); refine(i->condition, true); branch(i->body); scope.resize(m); }
			refine(i->condition, false);
			for (auto &el : i->elifs) {
				expr(el.first);
				const size_t m = scope.size();
				refine(el.first, true); branch(el.second); scope.resize(m);
				refine(el.first, false);
			}
			branch(i->elseBody);
			scope.resize(n);
			forgetKnown(ch);
			if (i->elifs.empty() && i->elseBody.empty() && leaves(i->body)) refine(i->condition, false); // `if r < 0 or r >= n: { return 0 }`: what follows has r inside
			return;
		}
		case StmtType::RETURN: {
			Expr *v = static_cast<ReturnStmt *>(s)->value;
			expr(v);
			if (!intE(v) || !ret) return;
			deep = true;
			RgV r = rg(v);
			deep = false;
			if (*retFirst) *ret = std::move(r); else *ret = two("rg_or", *ret, r);
			*retFirst = false;
			return;
		}
		case StmtType::FOR_EACH: forLoop(static_cast<ForEachStmt *>(s)); return;
		case StmtType::WHILE: whileLoop(static_cast<WhileStmt *>(s)); return;
		case StmtType::FOR: {
			const size_t n = scope.size();
			for (Stmt *i : static_cast<ForStmt *>(s)->inits) stmt(i);
			whileLoop(e.forAsWhile(static_cast<ForStmt *>(s)));
			while (scope.size() > n) scope.pop_back();
			return;
		}
		default: return;
		}
	}
	Expr *one() {
		static NumberExpr *n = nullptr;
		if (!n) { n = new NumberExpr(1, false, "1"); }
		n->sty = nodes.empty() ? nullptr : intTy;
		return n;
	}
	TypeP intTy = nullptr;
	std::pair<size_t, std::string> deepest{0, ""}; // the deepest nest of the region: its loops, their turns
	size_t depth = 0;
	static bool leaves(const std::vector<Stmt *> &b) { return !b.empty() && (b.back()->type == StmtType::RETURN || b.back()->type == StmtType::BREAK || b.back()->type == StmtType::CONTINUE); }
	void forgetKnown(const std::set<std::string> &names) {
		for (Ent &en : scope) if (names.count(en.name)) en.v = RgV{};
		for (const std::string &n : names) touch(n);
	}
	static bool skips(const std::vector<Stmt *> &b) { // a `continue` of this loop
		for (Stmt *s : b) {
			if (s->type == StmtType::CONTINUE) return true;
			if (s->type != StmtType::IF) continue;
			auto *i = static_cast<IfStmt *>(s);
			if (skips(i->body) || skips(i->elseBody)) return true;
			for (auto &el : i->elifs) if (skips(el.second)) return true;
		}
		return false;
	}
	void body(Stmt *s, const std::vector<Stmt *> &b, const std::string &turns, const std::function<void()> &enter) {
		std::set<std::string> ch;
		assignedIn(b, ch);
		const std::vector<Ent> keep = scope;
		loops.push_back({s, !hasLoop(b), turns, s->type == StmtType::FOR_EACH || !skips(b), midLoop(b)}); // (a `while` whose `continue` jumps over the step can run on)
		if (loops.size() > deepest.first) {
			deepest = {loops.size(), ""};
			for (const Loop &l : loops) deepest.second += (deepest.second.empty() ? "" : ", ") + (l.turns.empty() ? "ys::rg_bad" : l.turns);
		}
		enter(); // the entries of the loop's own variables
		block(b);
		loops.pop_back();
		scope = keep;
		forgetKnown(ch);
	}
	void forLoop(ForEachStmt *f) {
		Expr *a = nullptr, *b = nullptr, *st = nullptr;
		bool incl = false;
		Expr *c = f->collections[0];
		if (c->type == ExprType::RANGE) { auto *r = static_cast<RangeExpr *>(c); a = r->start; b = r->end; st = r->step; incl = r->endInclusive; }
		else {
			auto *cl = static_cast<CallExpr *>(c);
			if (cl->args.size() == 1) b = cl->args[0];
			else { a = cl->args[0]; b = cl->args[1]; if (cl->args.size() == 3) st = cl->args[2]; }
		}
		for (Expr *x : {a, b, st}) expr(x); // (`for j in starts[i]..starts[i + 1]`: accesses of the loop around this one)
		RgV lo = a ? rg(a) : of("ys::rg_at(0)"), hi = rg(b), v;
		long long sv = 1;
		if (!st || (intLit(st, sv) && sv != 0)) v = two(sv > 0 ? "rg_up" : "rg_down", lo, hi, incl ? ", true" : ", false");
		if (v.ok()) { v.t = def(v.t); v.safe.clear(); v.div.clear(); v.mask = 0; } // (the bounds are computed as written)
		std::set<std::string> ch;
		assignedIn(f->body, ch);
		body(f, f->body, v.t, [&] {
			forgetKnown(ch);
			v.mask = 1u << (loops.size() - 1);
			touch(f->loopVars[0]);
			scope.push_back({f->loopVars[0], v, {}});
		});
	}
	// `while k < n { ...; k += 1 }`: k is a counter when the body changes it in exactly one statement of its own, by a literal, and a part of the condition bounds it
	void whileLoop(WhileStmt *w) {
		std::vector<Expr *> conj;
		split(w->condition, true, conj);
		std::set<std::string> ch;
		assignedIn(w->body, ch);
		std::map<std::string, RgV> init;
		for (const std::string &n : ch) if (Ent *en = entry(n)) init[n] = en->v;
		const std::vector<Ent> keep = scope;
		forgetKnown(ch); // the bounds may not change in the loop
		struct Cnt { std::string name; size_t at; RgV r; const void *node; long long c; };
		std::vector<Cnt> cs;
		ahead = 1;
		for (size_t q = 0; q < conj.size(); q++) {
			if (conj[q]->type != ExprType::BINARY) continue;
			auto *b = static_cast<BinExpr *>(conj[q]);
			if (b->res || b->unary || !intE(b->left) || !intE(b->right)) continue;
			int op = b->op == TokenType::LT ? 0 : b->op == TokenType::LTE ? 1 : b->op == TokenType::GT ? 2 : b->op == TokenType::GTE ? 3 : -1;
			if (op < 0) continue;
			for (int side = 0; side < 2; side++) {
				Expr *v = side ? b->right : b->left, *o = side ? b->left : b->right;
				if (v->type != ExprType::VAR || v->res) continue;
				const std::string &n = static_cast<VarExpr *>(v)->name;
				const int k = side ? (op + 2) % 4 : op;
				auto in = init.find(n);
				long long c;
				const void *node = nullptr;
				if (in == init.end() || !in->second.ok() || !counter(w->body, n, k < 2, c, node)) continue;
				bool dup = false;
				for (Cnt &x : cs) if (x.name == n) dup = true;
				if (dup) continue;
				RgV r = two(k < 2 ? "rg_up" : "rg_down", in->second, rg(o), k & 1 ? ", true" : ", false");
				if (!r.ok()) continue;
				r.t = def(r.t);
				r.safe.clear(); r.div.clear();
				cs.push_back({n, q, r, node, c});
			}
		}
		ahead = 0;
		scope = keep;
		body(w, w->body, cs.empty() ? "" : cs[0].r.t, [&] {
			forgetKnown(ch);
			for (Cnt &c : cs) {
				c.r.mask = 1u << (loops.size() - 1);
				RgV past = two(c.c > 0 ? "rg_add" : "rg_sub", c.r, of("ys::rg_at(" + std::to_string(std::llabs(c.c)) + ")"));
				past.t = def(past.t);
				if (loops.back().inner) steps[w].push_back({c.node, past});
			}
			for (size_t q = 0; q < conj.size(); q++) { // a part of the condition in front of the bound sees the counter one step further
				expr(conj[q]);
				for (Cnt &c : cs) if (c.at == q) scope.push_back({c.name, c.r, {}});
				refine(conj[q], true);
			}
			between(conj, true);
		});
	}
	static bool counter(const std::vector<Stmt *> &b, const std::string &n, bool up, long long &c, const void *&node) {
		int all = 0, top = 0;
		auto step = [&](Stmt *s) -> bool { // a change of n; true when it is `n += literal` in the right direction
			if (s->type == StmtType::ASSIGN) {
				auto *a = static_cast<AssignStmt *>(s);
				if (a->target->type != ExprType::VAR || static_cast<VarExpr *>(a->target)->name != n) return false;
				all++;
				long long v;
				if ((a->op != TokenType::PLUS_EQ && a->op != TokenType::MINUS_EQ) || !intLit(a->value, v) || v <= 0 || v > 1000000) return false;
				if ((a->op == TokenType::PLUS_EQ) != up) return false;
				c = up ? v : -v;
				node = a;
				return true;
			}
			if (s->type == StmtType::EXPR && static_cast<ExprStmt *>(s)->expr && static_cast<ExprStmt *>(s)->expr->type == ExprType::INC_DEC) {
				auto *i = static_cast<IncDecExpr *>(static_cast<ExprStmt *>(s)->expr);
				if (i->expr->type != ExprType::VAR || static_cast<VarExpr *>(i->expr)->name != n) return false;
				all++;
				if (i->isIncrement != up) return false;
				c = up ? 1 : -1;
				node = i;
				return true;
			}
			if (s->type == StmtType::LET && static_cast<LetStmt *>(s)->name == n) all += 2;
			if (s->type == StmtType::FOR_EACH && static_cast<ForEachStmt *>(s)->loopVars[0] == n) all += 2;
			return false;
		};
		for (Stmt *s : b) if (step(s)) top++;
		all = 0;
		Emitter::visitStmts(b, [&](Stmt *s) { long long c0 = c; const void *n0 = node; step(s); c = c0; node = n0; }, [](Expr *) {});
		return top == 1 && all == 1;
	}
	static bool literalSteps(Stmt *root, const std::string &n) { // every change of n in the region is `n += literal`, `n -= literal`, `n++` or `n--`
		bool ok = true;
		long long v;
		Emitter::visitStmts({root}, [&](Stmt *s) {
			if (s->type == StmtType::ASSIGN && static_cast<AssignStmt *>(s)->target->type == ExprType::VAR && static_cast<VarExpr *>(static_cast<AssignStmt *>(s)->target)->name == n) {
				auto *a = static_cast<AssignStmt *>(s);
				if ((a->op != TokenType::PLUS_EQ && a->op != TokenType::MINUS_EQ) || !intLit(a->value, v)) ok = false;
			} else if (s->type == StmtType::FOR_EACH && static_cast<ForEachStmt *>(s)->loopVars[0] == n) ok = false;
		}, [](Expr *) {});
		return ok;
	}
	// the turns of a loop nest with literal bounds, 0 when they are not known: for 3 x 3 neighbours the questions cost more than the checks
	static long long literalTurns(Stmt *s) {
		if (s->type == StmtType::FOR) { // `for let i = 0 if i < 3 then i++`, without a loop in it
			auto *f = static_cast<ForStmt *>(s);
			auto *c = f->condition && f->condition->type == ExprType::BINARY ? static_cast<BinExpr *>(f->condition) : nullptr;
			long long from, to, by = 1;
			if (!c || c->unary || c->left->type != ExprType::VAR || !intLit(c->right, to) || f->inits.size() != 1 || f->inits[0]->type != StmtType::LET || !intLit(static_cast<LetStmt *>(f->inits[0])->value, from) || f->steps.size() != 1 || hasLoop(f->body)) return 0;
			if (f->steps[0]->type == StmtType::ASSIGN && (!intLit(static_cast<AssignStmt *>(f->steps[0])->value, by) || !by)) return 0;
			return std::llabs(to - from) / std::llabs(by) + 1;
		}
		if (s->type != StmtType::FOR_EACH) return 0;
		auto *f = static_cast<ForEachStmt *>(s);
		if (f->collections[0]->type != ExprType::RANGE) return 0;
		auto *r = static_cast<RangeExpr *>(f->collections[0]);
		auto lit = [](Expr *x, long long &v) { // a literal, or a sum or difference of two (`(0 - 1)..2`)
			if (!x) { v = 0; return true; }
			if (intLit(x, v)) return true;
			if (x->type != ExprType::BINARY || static_cast<BinExpr *>(x)->unary) return false;
			auto *b = static_cast<BinExpr *>(x);
			long long l, q;
			if (!intLit(b->left, l) || !intLit(b->right, q) || (b->op != TokenType::PLUS && b->op != TokenType::MINUS)) return false;
			v = b->op == TokenType::PLUS ? l + q : l - q;
			return true;
		};
		long long a, b, in = 1;
		if (!lit(r->start, a) || !lit(r->end, b) || r->step) return 0;
		bool known = true;
		Emitter::visitStmts(f->body, [&](Stmt *q) {
			if (!isLoop(q)) return;
			const long long t = literalTurns(q);
			if (!t) known = false; else in = std::max(in, t);
		}, [](Expr *) {});
		return known ? std::max(b - a + 1, 1LL) * in : 0;
	}
	bool run(Stmt *root) {
		asRegion();
		if (!region(root)) return false;
		Emitter::visitStmts({root}, [](Stmt *) {}, [&](Expr *x) { if (!intTy && intE(x) && x->sty->k == TK::Int) intTy = x->sty; });
		if (const long long t = literalTurns(root)) { // few turns: only worth it when each of them reads several elements
			long long reads = 0;
			Emitter::visitStmts({root}, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::INDEX && !listT(x->sty)) reads++; });
			if (t * std::max(1LL, reads) <= 40) return false;
		}
		Emitter::visitStmts({root}, [&](Stmt *s) {
			if (s->type != StmtType::ASSIGN || static_cast<AssignStmt *>(s)->target->type != ExprType::INDEX) return;
			Expr *t = static_cast<AssignStmt *>(s)->target;
			while (t->type == ExprType::INDEX) t = static_cast<IndexExpr *>(t)->base;
			stores.push_back(t);
			elemStores = true;
		}, [](Expr *) {});
		plainTargets = plainNames();
		for (Expr *t : stores) if (!rootPlace(t)) return false; // (a store the walk does not understand: `stable` could not judge it)
		Emitter::visitStmts({root}, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::VAR) nodes.emplace(static_cast<VarExpr *>(x)->name, x); });
		findPools({root});
		for (const std::string &n : p.targets) { // the value an outer variable has in front of the region
			if (p.lets.count(n) || !nodes.count(n)) continue;
			VarInfo *v = intVar(n);
			const RgV at = v ? of(def("ys::rg_at(" + e.ex(nodes[n]).c + ")")) : RgV{};
			scope.push_back({n, at, {}, true});
			if (classOf.count(n)) { AV av; av.ok = at.ok(); av.base = at.t; stored(n, av, at.flags, true); }
		}
		if (classOf.count("[]")) { // what the lists hold in front of the region
			std::set<std::string> seen;
			std::vector<Expr *> roots;
			Emitter::visitStmts({root}, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::INDEX && intE(x)) roots.push_back(rootOf(static_cast<IndexExpr *>(x))); });
			for (Expr *t : stores) roots.push_back(t);
			for (Expr *r : roots) if (rootPlace(r) && listK(r->sty) && pooled(r) && seen.insert(placeKey(r)).second) { AV av; av.ok = true; av.base = def("ys::rg_all(" + std::string("\x05") + ", " + e.ex(r).c + ")"); stored("[]", av, {}, true); depth = std::max(depth, (size_t)levels(r->sty)); }
		}
		stmt(root);
		// a scan of the lists in front of the nest pays when the nest is deeper than the lists; it may look at as many elements as the nest makes turns
		if (classOf.count("[]")) {
			Class &c = classes[(size_t)classOf["[]"]];
			if (depth >= deepest.first) c.ok = false;
			const std::string w = def("ys::rg_work(" + deepest.second + ")", true);
			for (std::string &t : defs) for (size_t i = 0; (i = t.find('\x05', i)) != std::string::npos;) t.replace(i, 1, w);
		}
		solvePools();
		return !accs.empty() || !calcs.empty();
	}
};

} // namespace

// pureIndex, and also the declared fields of an object variable or of self
bool Emitter::quiet(Expr *e) { Planner pn(*this); pn.p.helper = nullptr; pn.p.quiet = nullptr; return pureExpr(e, pn.p); }
// the same for a list: `x`, `obj.f`, `x[i]`, `obj.f[i][j]` with quiet indexes
bool Emitter::quietRow(Expr *e) {
	Planner pn(*this);
	pn.p.helper = nullptr;
	pn.p.quiet = nullptr;
	for (; e->type == ExprType::INDEX; e = static_cast<IndexExpr *>(e)->base) if (!pureExpr(static_cast<IndexExpr *>(e)->index, pn.p)) return false;
	return e->type == ExprType::VAR || (e->type == ExprType::GET && pn.plainField(static_cast<GetExpr *>(e)));
}

// a small function that only computes: scalars and lists by value in, one scalar out, no name from outside, no store into a list
bool Emitter::helperFn(FnInfo &fi) {
	auto it = helperFns.find(fi.f);
	if (it != helperFns.end()) return it->second;
	FuncStmt *f = fi.f;
	bool ok = fi.leaf && !f->isCached && f->ffiKey.empty() && !fi.wide && !fi.retRef && fi.retElem < 0 && !fi.cellTwin && !fi.refTwin && !fi.retGlob && (fi.ret == K::I || fi.ret == K::F || fi.ret == K::B) && !bigT(fi.retTy) && Planner::size(f->body) <= 200;
	std::set<std::string> names;
	for (const ParamSpec &p : f->params) {
		if (p.mode != CopyMode::SHALLOW || p.isVariadic || p.isKwargs || !p.sty || bigT(p.sty) || !(scalarT(p.sty) || rowT(p.sty)) || isStackArray(p.sty)) ok = false;
		names.insert(p.name);
	}
	Pure q;
	q.ret = true;
	ok = ok && pureBlock(f->body, q);
	if (ok) visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::VAR && !names.count(static_cast<VarExpr *>(x)->name) && !q.assigned.count(static_cast<VarExpr *>(x)->name)) ok = false;
		if (x->type == ExprType::CALL && static_cast<CallExpr *>(x)->name == "abs") ok = false;
		if (x->type != ExprType::BINARY) return;
		// only operations that raise nothing once the indexes and the int results are known
		auto *b = static_cast<BinExpr *>(x);
		const TokenType op = b->op;
		const bool plus = op == TokenType::PLUS || op == TokenType::MINUS || op == TokenType::STAR, div = op == TokenType::MOD || op == TokenType::FLOOR_DIV;
		const bool cmp = op == TokenType::LT || op == TokenType::LTE || op == TokenType::GT || op == TokenType::GTE || op == TokenType::STRICT_EQ || op == TokenType::STRICT_NEQ || op == TokenType::AND || op == TokenType::OR || op == TokenType::NOT;
		auto is = [](Expr *y, TK k) { return y && y->sty && y->sty->k == k && !bigT(y->sty); };
		long long by;
		if (!b->unary && is(b->left, TK::Int) && is(b->right, TK::Int) && (op == TokenType::BITWISE_AND || op == TokenType::BITWISE_OR || op == TokenType::BITWISE_XOR || (op == TokenType::BITWISE_SHR && intLit(b->right, by) && by >= 0))) return;
		if (!(cmp || ((plus || div) && !b->unary && is(b->left, TK::Int) && is(b->right, TK::Int)) || (plus && (b->unary || is(b->left, TK::Float)) && is(b->right, TK::Float)))) ok = false;
	});
	if (ok) visitStmts(f->body, [&](Stmt *s) { // a compound store of another kind of number
		if (s->type != StmtType::ASSIGN || static_cast<AssignStmt *>(s)->op == TokenType::ASSIGN) return;
		auto *a = static_cast<AssignStmt *>(s);
		const bool plus = a->op == TokenType::PLUS_EQ || a->op == TokenType::MINUS_EQ || a->op == TokenType::STAR_EQ, div = a->op == TokenType::MOD_EQ || a->op == TokenType::FLOOR_DIV_EQ;
		const TK t = a->target->sty->k, v = a->value->sty->k;
		if (!((plus || div) && t == TK::Int && v == TK::Int) && !(plus && t == TK::Float && v == TK::Float)) ok = false;
	}, [](Expr *) {});
	return helperFns[f] = ok;
}
// its second copy, for loops that have proved every index and int operation of it
void Emitter::emitExact(FuncStmt *f) {
	exactMode = true;
	visitStmts(f->body, [&](Stmt *s) { if (s->type == StmtType::ASSIGN) verCalc.insert(s); }, [&](Expr *x) { if (x->type == ExprType::INDEX) verFast.insert(x); else if (x->type == ExprType::BINARY || x->type == ExprType::INC_DEC) verCalc.insert(x); });
	emitFunc0(fns[f]);
	verFast.clear();
	verCalc.clear();
	exactMode = false;
}

struct NestGuard { // the state of one region, set back also when emission throws (a region can lie in the copy of a loop around it)
	Emitter *e;
	decltype(Emitter::nestInner) inner;
	std::set<const void *> fast, safe, div, calc;
	decltype(Emitter::verRow) rows;
	bool in, own, plain;
	explicit NestGuard(Emitter *em) : e(em), inner(std::move(em->nestInner)), fast(em->verFast), safe(em->verSafe), div(em->verDiv), calc(em->verCalc), rows(em->verRow), in(em->inNest), own(em->nestOwn), plain(em->nestPlain) { e->nestInner.clear(); e->inNest = e->nestOwn = false; }
	~NestGuard() { e->nestInner = std::move(inner); e->verFast = std::move(fast); e->verSafe = std::move(safe); e->verDiv = std::move(div); e->verCalc = std::move(calc); e->verRow = std::move(rows); e->inNest = in; e->nestOwn = own; e->nestPlain = plain; }
};

void Emitter::forEach(ForEachStmt *f, std::string &out, int d) {
	if (f->collections.size() == 1 && f->collections[0]->type == ExprType::METHOD_CALL) { // `for x in xs.sort()`: the loop runs over xs itself, a change of xs in the body shows
		Expr *in = f->collections[0];
		MethodCallExpr reads(in, "", {});
		if (Expr *root = chainRoot(&reads)) {
			struct Back { Expr *&at, *was; ~Back() { at = was; } } back{f->collections[0], in};
			auto *first = new ExprStmt(in);
			first->line = f->line;
			first->col = f->col;
			stmt(first, out, d);
			f->collections[0] = root;
			forEach(f, out, d);
			return;
		}
	}
	const LoopBox lb(*this, f);
	std::string pre;
	const std::vector<std::string> views = setViews(f, pre);
	struct Drop { Emitter *e; const std::vector<std::string> &v; ~Drop() { for (auto &p : v) e->lookupViews.erase(p); } } drop{this, views};
	if (views.empty()) { versioned(f, out, d, [&](std::string &o, int dd) { forEachBody(f, o, dd); }); return; }
	out += ind(d) + "{\n" + pre;
	versioned(f, out, d + 1, [&](std::string &o, int dd) { forEachBody(f, o, dd); });
	out += ind(d) + "}\n";
}

WhileStmt *Emitter::forAsWhile(ForStmt *f) {
	WhileStmt *&w = forWhile[f];
	if (!w) {
		std::vector<Stmt *> b = f->body;
		b.insert(b.end(), f->steps.begin(), f->steps.end());
		w = new WhileStmt(f->condition, b);
		w->line = f->line; w->col = f->col;
	}
	return w;
}

// a loop: the plan of its region in front of it when it is the outermost loop of one, then the loop (an innermost one twice: the unchecked copy behind the flags, and as written)
void Emitter::versioned(Stmt *f, std::string &out, int d, const std::function<void(std::string &, int)> &emit) {
	if (!proofsOn || gSpawnTicks || exactMode || nestPlain) { emit(out, d); return; }
	if (f->type == StmtType::FOR) {
		if (const long long t = Planner::literalTurns(f); (t && t <= 10) || !plainSteps(static_cast<ForStmt *>(f))) { emit(out, d); return; } // (the questions cost more than the checks)
		f = forAsWhile(static_cast<ForStmt *>(f));
	}
	if (inNest) { // an innermost loop the questions in front of the nest say nothing about can have its own, unless it is likely to end after a few turns (`while i < n and a[i] === b[i]`)
		bool own = nestOwn && !nestInner.count(f) && !Planner::hasLoop(Planner::bodyOf(f));
		const auto reads = [&](Expr *c) { visit(c, [&](Expr *x) { if (x->type == ExprType::INDEX) own = false; }); };
		if (own && f->type == StmtType::WHILE) reads(static_cast<WhileStmt *>(f)->condition);
		if (const auto &b = Planner::bodyOf(f); own && !b.empty() && b[0]->type == StmtType::IF) // the same written with `if a[i] !== b[i]: { break }` in front
			if (auto *i = static_cast<IfStmt *>(b[0]); !i->body.empty() && i->body.back()->type == StmtType::BREAK) reads(i->condition);
		if (!own) { versionedInner(f, out, d, emit); return; }
	}
	NestGuard g(this);
	std::string pre;
	struct Reads { Emitter *e; std::vector<Expr *> v; ~Reads() { for (Expr *x : v) e->rawEm.erase(x); } } reads{this, hoistFields(f, pre, d)};
	nestPlan(f, pre, d);
	if (pre.empty()) { versionedInner(f, out, d, emit); return; }
	out += ind(d) + "{\n" + pre;
	versionedInner(f, out, d + 1, emit);
	out += ind(d) + "}\n";
}

void Emitter::versionedInner(Stmt *f, std::string &out, int d, const std::function<void(std::string &, int)> &emit) {
	auto it = nestInner.find(f);
	if (it == nestInner.end()) { emit(out, d); return; }
	NestInner pl = std::move(it->second);
	nestInner.erase(it);
	const std::string I = ind(d);
	const auto fast = [&](const std::string &guard, bool calc) { // the unchecked copy; calc: its int operations run unchecked too
		out += I + (calc || pl.calc.empty() ? "if (" : "} else if (") + guard + ") {\n";
		for (const void *n : pl.nodes) verFast.insert(n);
		for (const void *n : pl.safe) verSafe.insert(n);
		for (const void *n : pl.div) verDiv.insert(n);
		auto rows = verRow;
		auto calcs = verCalc;
		if (calc) verCalc.insert(pl.calc.begin(), pl.calc.end());
		std::map<std::string, std::string> ptr; // the rows that stay the same through the loop, fetched once: place -> pointer (null: no such row, then no access names it)
		for (auto &r : pl.rows) {
			auto have = ptr.find(r.key);
			if (have == ptr.end()) {
				Em idx = ex(r.node->index);
				if (idx.k != K::I || idx.big) continue;
				auto b = verRow.find(r.node->base);
				const std::string name = tmp("row"), base = b != verRow.end() ? b->second.substr(2, b->second.size() - 3) : ex(r.node->base).c;
				out += I + "    auto *const " + name + " = ys::rowq(" + base + ", " + idx.c + ");\n";
				have = ptr.emplace(r.key, name).first;
			}
			for (const void *n : r.nodes) verRow[n] = "(*" + have->second + ")";
		}
		const bool val = verVal;
		verVal = pl.valued && !calc;
		emit(out, d + 1);
		verVal = val;
		verRow = std::move(rows);
		for (const void *n : pl.nodes) verFast.erase(n);
		for (const void *n : pl.safe) verSafe.erase(n);
		for (const void *n : pl.div) verDiv.erase(n);
		verCalc = std::move(calcs);
	};
	if (!pl.calc.empty()) fast(pl.guard.empty() ? pl.calcGuard : pl.guard + " && " + pl.calcGuard, true);
	if (!pl.guard.empty() && (pl.gain || pl.calc.empty())) fast(pl.guard, false);
	out += I + "} else {\n";
	const bool plain = nestPlain;
	nestPlain = plain || pl.mid;
	emit(out, d + 1);
	nestPlain = plain;
	out += I + "}\n";
}

// The scalar fields a region reads and stores nowhere: read once in front of it. For C++ a store into a list of numbers could be such a field, so it would read them again in every turn;
// `self.opt.w` also gets an interval this way. The object of such a chain is looked at first: a loop without a turn must not trip over a field that is not set yet
std::vector<Expr *> Emitter::hoistFields(Stmt *f, std::string &out, int d) {
	std::vector<Expr *> got;
	if (f->type == StmtType::FOR_EACH && compBodies.count(static_cast<ForEachStmt *>(f))) return got;
	Planner pn(*this);
	pn.asRegion();
	if (!pn.region(f) || !pn.plainNames()) return got;
	bool stores = !pn.p.grown.empty() || !pn.p.fields.empty();
	visitStmts({f}, [&](Stmt *s) { if (s->type == StmtType::ASSIGN && static_cast<AssignStmt *>(s)->target->type == ExprType::INDEX) stores = true; }, [](Expr *) {});
	std::map<std::string, std::string> names;
	std::map<Expr *, Em> reads; // (handed over at the end: `ex` can give up)
	visitStmts({f}, [](Stmt *) {}, [&](Expr *x) {
		if (x->type != ExprType::GET || !scalarT(x->sty) || rawEm.count(x)) return;
		auto *g = static_cast<GetExpr *>(x);
		const bool two = g->object->type == ExprType::GET;
		if (!pn.plainField(g) || pn.p.fields.count(g->name) || (!two && !stores)) return;
		if (g->object->type == ExprType::VAR && pn.p.assigned.count(static_cast<VarExpr *>(g->object)->name)) return;
		Em v = ex(g);
		if (v.big || v.c.empty() || v.c[0] == '\001') return;
		auto &n = names[v.c];
		if (n.empty()) {
			n = tmp(g->name.c_str());
			const std::string t = cppT(g->sty);
			out += ind(d + 1) + "const " + t + " " + n + " = " + (two ? ex(g->object).c + " ? " + v.c + " : " + t + "()" : v.c) + ";\n";
		}
		v.c = n;
		v.ft = nullptr;
		v.ftc.clear();
		reads[x] = v;
	});
	for (auto &r : reads) { rawEm[r.first] = r.second; got.push_back(r.first); }
	return got;
}

// plans the region that starts at `f` (if it is one) and writes the questions in front of it
void Emitter::nestPlan(Stmt *f, std::string &out, int d) {
	if (f->type == StmtType::FOR_EACH && compBodies.count(static_cast<ForEachStmt *>(f))) return;
	Planner pn(*this);
	if (!pn.run(f)) return;
	std::map<std::string, std::string> flagOf; // the question as text -> its flag
	std::vector<std::pair<std::string, std::string>> order;
	auto flag = [&](const std::string &q, const char *name) {
		auto it = flagOf.find(q);
		if (it != flagOf.end()) return it->second;
		const std::string fl = tmp(name);
		flagOf[q] = fl;
		order.push_back({fl, q});
		return fl;
	};
	std::map<Stmt *, std::vector<std::string>> need;
	std::map<Stmt *, NestInner> plans;
	std::map<Stmt *, bool> gain;
	std::map<Stmt *, int> open; // the accesses nothing is known about yet
	std::map<Stmt *, std::set<std::string>> changes;
	auto want = [&](Stmt *l, const std::string &fl) { auto &v = need[l]; if (std::find(v.begin(), v.end(), fl) == v.end()) v.push_back(fl); };
	for (auto &a : pn.accs) {
		NestInner &pl = plans[a.loop];
		std::string q = "ys::rg_fit(" + a.work + ", " + a.list;
		bool proven = true;
		for (size_t i = 0; i < a.chain.size(); i++) {
			q += ", " + a.idx[i].t;
			pl.nodes.push_back(a.chain[i]);
			proven = proven && rf.inb.count(a.chain[i]);
			for (const void *n : a.idx[i].safe) { pl.safe.push_back(n); if (!rf.safe.count(n)) gain[a.loop] = true; }
			for (const void *n : a.idx[i].div) { pl.div.push_back(n); if (!rf.nonneg.count(n)) gain[a.loop] = true; }
			for (const std::string &fl : a.idx[i].flags) want(a.loop, flag(fl, "apart"));
		}
		if (!proven && ++open[a.loop] && !pn.mids.count(a.loop)) gain[a.loop] = true;
		want(a.loop, flag(q + ")", "fits"));
		// `x[i][k]` with i the same in every turn of this loop: the row is fetched once in front of the unchecked copy
		if (!changes.count(a.loop)) {
			std::set<std::string> &ch = changes[a.loop];
			Planner::assignedIn({a.loop}, ch);
		}
		std::string key = Planner::canon(a.root);
		for (size_t i = 0; i < a.chain.size() && listT(a.chain[i]->sty); i++) {
			const std::string ci = Planner::canon(a.chain[i]->index);
			bool fixed = !ci.empty();
			visit(a.chain[i]->index, [&](Expr *x) {
				if (x->type == ExprType::INDEX || (x->type == ExprType::VAR && changes[a.loop].count(static_cast<VarExpr *>(x)->name)) || (x->type == ExprType::GET && pn.p.fields.count(static_cast<GetExpr *>(x)->name))) fixed = false;
			});
			if (!fixed) break;
			key += "[" + ci + "]";
			auto it = std::find_if(pl.rows.begin(), pl.rows.end(), [&](const NestRow &r) { return r.key == key; });
			if (it == pl.rows.end()) { pl.rows.push_back({a.chain[i], key, {}}); it = pl.rows.end() - 1; }
			it->nodes.push_back(a.chain[i]);
			gain[a.loop] = true;
		}
	}
	for (auto &kv : pn.steps) {
		if (!plans.count(kv.first)) continue;
		for (auto &st : kv.second) {
			if (rf.safe.count(st.first)) continue;
			want(kv.first, flag("ys::rg_ok(" + st.second.t + ")", "steps"));
			plans[kv.first].safe.push_back(st.first);
		}
	}
	// Element values (D226 (d)): a loop three deep whose access leaves one loop out (`a[i][k] * b[k][j]` in i, j, k) reads each element many times. The elements the
	// copy reads are scanned once (O(rows x columns), against O(n**3) turns); when all lie in [0, 2**31 - 1] the copy is analysed again with that as the value of
	// those reads, so a product of two cannot overflow and a `%` has a non-negative operand. Sound only if (1) every scalar the region assigns is declared inside it or is a counter with literal steps
	// (what the assumption gives a variable cannot flow into a copy that was not taken), (2) no store of the region can reach a scanned list (Planner::stable).
	std::set<Stmt *> exact; // (the loops whose int operations the questions of D236 cover)
	for (auto &c : pn.calcs) if (Planner::exactCopy(c.loop) && (c.frame || !(c.div ? rf.nonneg.count(c.node) : rf.safe.count(c.node)))) exact.insert(c.loop);
	if (cur && cur->f) {
		bool ok = pn.p.fields.empty(), inFn = false;
		for (const std::string &t : pn.p.targets) // (an outer `while` counter only ever takes literal steps: nothing flows into it)
			if (!pn.p.lets.count(t) && !Planner::literalSteps(f, t)) ok = false;
		visitStmts(cur->f->body, [&](Stmt *st) { if (st == f) inFn = true; }, [](Expr *) {});
		std::set<const void *> assume;
		std::map<Stmt *, std::vector<std::string>> more;
		if (ok && inFn) for (auto &a : pn.accs) {
			unsigned mask = 0;
			for (auto &v : a.idx) mask |= v.mask;
			if (exact.count(a.loop) || pn.mids.count(a.loop) || !a.intElem || a.depth < 3 || a.chain.size() > 2 || std::bitset<32>(mask).count() >= a.depth) continue;
			std::vector<std::string> aps;
			if (!pn.stable(a.root, aps)) continue;
			std::string q = "ys::ix_vals(0, 2147483647, " + a.work + ", " + a.list;
			for (auto &v : a.idx) q += ", " + v.t;
			for (auto &x : aps) more[a.loop].push_back(flag(x, "apart"));
			more[a.loop].push_back(flag(q + ")", "vals"));
			assume.insert(a.chain.back());
		}
		if (!assume.empty()) {
			rng::Facts got;
			computeFacts(cur->f, &assume, &got);
			if (std::getenv("YS_DEBUG_PROOFS")) fprintf(stderr, "nest %s: assumed %zu nodes, %zu safe %zu nonneg\n", cur->f->name.c_str(), assume.size(), got.safe.size(), got.nonneg.size());
			for (auto *q : got.safe) rfv.safe.insert(q);
			for (auto *q : got.nonneg) rfv.nonneg.insert(q);
			// the facts come from one analysis that assumes all of them: a value read in one loop flows into another, so every such copy asks every question
			for (auto &kv : more) { for (auto &o : more) for (auto &fl : o.second) want(kv.first, fl); plans[kv.first].valued = true; gain[kv.first] = true; }
		}
	}
	// The int operations (D236): when every question about a loop's operations is answered yes, a copy of the loop runs them all as plain C++
	std::map<Stmt *, std::vector<std::string>> needCalc;
	for (auto &c : pn.calcs) {
		NestInner &pl = plans[c.loop];
		if (!c.frame && (c.div ? rf.nonneg.count(c.node) : rf.safe.count(c.node))) continue; // proven already
		if (!exact.count(c.loop)) continue;
		auto ask = [&](const std::string &fl) { auto &v = needCalc[c.loop]; if (std::find(v.begin(), v.end(), fl) == v.end()) v.push_back(fl); };
		ask(flag(c.q, "exact"));
		for (const std::string &fl : c.flags) ask(flag(fl, "apart"));
		if (c.node && !c.frame) pl.calc.push_back(c.node);
		if (c.node && c.q == "ys::leaf_ok()") pl.calc.push_back(c.node);
	}
	std::set<std::string> used;
	bool inner = false;
	for (auto &kv : plans) {
		kv.second.mid = pn.mids.count(kv.first);
		if (kv.second.mid) gain[kv.first] = open[kv.first] >= 2;
		else if (gain[kv.first] || !kv.second.calc.empty()) inner = true;
	}
	if (!inner && !pn.mids.count(f)) return; // a loop inside this one is its own region, with the questions in front of it
	for (auto it = plans.begin(); it != plans.end();) {
		NestInner &pl = it->second;
		pl.gain = gain[it->first];
		if (!pl.gain && pl.calc.empty()) { it = plans.erase(it); continue; }
		for (auto &fl : need[it->first]) { pl.guard += (pl.guard.empty() ? "" : " && ") + fl; used.insert(fl); }
		for (auto &fl : needCalc[it->first]) { pl.calcGuard += (pl.calcGuard.empty() ? "" : " && ") + fl; used.insert(fl); }
		++it;
	}
	if (plans.empty()) return;
	// the intervals the questions name, then the questions
	std::set<size_t> seen;
	std::vector<size_t> live; // each after those it names
	std::function<void(const std::string &)> mark = [&](const std::string &t) {
		for (size_t i = 0; (i = t.find('\x02', i)) != std::string::npos; i++) { const size_t n = std::stoul(t.substr(i + 1)); if (seen.insert(n).second) { mark(pn.defs[n]); live.push_back(n); } }
	};
	for (auto &o : order) if (used.count(o.first)) mark(o.second);
	std::map<size_t, std::string> nm;
	for (size_t n : live) nm[n] = tmp(pn.works.count(n) ? "turns" : "span");
	auto fill = [&](const std::string &t) {
		std::string r;
		for (size_t i = 0; i < t.size(); i++) {
			if (t[i] != '\x02') { r += t[i]; continue; }
			const size_t e = t.find('\x03', i);
			r += nm[std::stoul(t.substr(i + 1, e - i - 1))];
			i = e;
		}
		return r;
	};
	for (size_t n : live) out += ind(d + 1) + (pn.works.count(n) ? "const int64_t " : "const ys::Rg ") + nm[n] + " = " + fill(pn.defs[n]) + ";\n";
	for (auto &o : order) if (used.count(o.first)) out += ind(d + 1) + "const bool " + o.first + " = " + fill(o.second) + ";\n";
	inNest = true;
	nestOwn = !inner;
	for (auto &kv : plans) nestInner[kv.first] = std::move(kv.second);
}
} // namespace ysemit
