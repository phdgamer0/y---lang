// Strict native backend, B8 for nests (reports D226, D235): bounds checks of list accesses in the innermost loops of a loop nest, hoisted by versioning.
//
// A "region" is a loop (`for` over a range, or `while`) whose whole body (nested loops included) can neither resize, replace nor free a list: only scalar
// `let`s, scalar, scalar-field and scalar-element stores, `if`, loops, `break` / `continue` and a few built-ins on scalars (`pureStmt` below). Nothing in it
// runs user code, so no alias, closure, method, destructor or other task can change a list while it runs.
// `Planner` walks the region once and gives every int expression it understands an interval that is worked out at run time in front of the region (`ys::Rg`,
// strict_rt.hpp): loop variables from their bounds, `while` counters from their start value and condition, `let`s from their value, `+ - * // %`, `min`,
// `max`, `abs`, elements of lists the region does not store into; an `if` narrows the variables it compares. `ys::rg_fit(list, intervals..)` then says once
// whether every index lies inside the list. Each innermost loop is written twice: `if (fits) { loop with ys::atu } else { the loop as written }`. The question
// only answers yes or no and raises nothing, so an error still comes from the original loop at the same iteration, after the same effects.
//
// Sound because an interval holds at least every value the expression takes: a name that is changed in a loop has no interval at the start of the loop's body
// (except a counter with one constant step), arithmetic that could leave 64 bits has none either, and an access whose index has none keeps its check.
#include "strict_emit_internal.hpp"
#include <bitset>

namespace ysemit {
namespace {
bool scalarT(const SType *t) { return t && (t->k == TK::Int || t->k == TK::Float || t->k == TK::Bool); }
bool listT(const SType *t) { return t && t->k == TK::List; }

struct Pure {
	std::set<std::string> assigned; // names a `let`, an assignment, `++` or a loop header of the region binds
	std::set<std::string> lets, targets; // the `let`s of the region; the scalars it assigns or increments
	std::set<std::string> fields; // the scalar fields it assigns
	bool ok = true;
	bool hasLoop = false;
	const std::function<bool(GetExpr *)> *field = nullptr; // is this the plain member of an object (no hook, no effect)?
};

bool builtinFn(Expr *x) {
	if (!x || x->type != ExprType::CALL) return false;
	auto *c = static_cast<CallExpr *>(x);
	return !c->callee && x->res && x->res->kind == Resolved::Builtin && c->typeArgs.empty();
}

// a list place `x`, `x[i]`, ...: a name, then indexes
bool listPlace(Expr *e, Pure &p);
bool pureExpr(Expr *e, Pure &p);
bool listPlace(Expr *e, Pure &p) {
	if (!e || !listT(e->sty)) return false;
	if (e->type == ExprType::VAR) return true;
	if (e->type == ExprType::GET) return p.field && (*p.field)(static_cast<GetExpr *>(e));
	if (e->type != ExprType::INDEX) return false;
	auto *ix = static_cast<IndexExpr *>(e);
	return pureExpr(ix->index, p) && ix->index->sty && ix->index->sty->k == TK::Int && listPlace(ix->base, p);
}
bool pureExpr(Expr *e, Pure &p) { // an expression of a scalar type that touches no list but to read an element
	if (!e || !scalarT(e->sty)) return false;
	switch (e->type) {
	case ExprType::BOOL: return true;
	case ExprType::NUMBER: return !static_cast<NumberExpr *>(e)->fw;
	case ExprType::VAR: return !e->res;
	case ExprType::GET: return p.field && (*p.field)(static_cast<GetExpr *>(e));
	case ExprType::INDEX: { auto *ix = static_cast<IndexExpr *>(e); return pureExpr(ix->index, p) && ix->index->sty->k == TK::Int && listPlace(ix->base, p); }
	case ExprType::TERNARY: { auto *t = static_cast<TernaryExpr *>(e); return pureExpr(t->condition, p) && pureExpr(t->trueBranch, p) && pureExpr(t->falseBranch, p); }
	case ExprType::BINARY: {
		auto *b = static_cast<BinExpr *>(e);
		if (b->bar || b->res || b->argForm || b->rowRepeat || !b->right) return false;
		return (b->unary || pureExpr(b->left, p)) && pureExpr(b->right, p);
	}
	case ExprType::CALL: {
		auto *c = static_cast<CallExpr *>(e);
		if (!builtinFn(e)) return false;
		if ((c->name == "length" || c->name == "len") && c->args.size() == 1) return listPlace(c->args[0], p);
		if (c->name != "abs" && c->name != "min" && c->name != "max") return false;
		for (Expr *a : c->args) if (!pureExpr(a, p)) return false;
		return !c->args.empty();
	}
	default: return false;
	}
}
bool pureBlock(const std::vector<Stmt *> &b, Pure &p);
bool pureStmt(Stmt *s, Pure &p) {
	switch (s->type) {
	case StmtType::BREAK:
	case StmtType::CONTINUE: return true;
	case StmtType::LET: {
		auto *l = static_cast<LetStmt *>(s);
		p.assigned.insert(l->name);
		p.lets.insert(l->name);
		return l->value && pureExpr(l->value, p);
	}
	case StmtType::ASSIGN: {
		auto *a = static_cast<AssignStmt *>(s);
		if (!a->value || !pureExpr(a->value, p) || !scalarT(a->target->sty)) return false;
		if (a->target->type == ExprType::VAR) { p.assigned.insert(static_cast<VarExpr *>(a->target)->name); p.targets.insert(static_cast<VarExpr *>(a->target)->name); return !a->target->res; }
		if (a->target->type == ExprType::GET) { p.fields.insert(static_cast<GetExpr *>(a->target)->name); return p.field && (*p.field)(static_cast<GetExpr *>(a->target)); }
		if (a->target->type != ExprType::INDEX) return false;
		auto *ix = static_cast<IndexExpr *>(a->target); // a store of a scalar into an element: no list changes its size or its cells
		return pureExpr(ix->index, p) && ix->index->sty->k == TK::Int && listPlace(ix->base, p);
	}
	case StmtType::EXPR: {
		Expr *x = static_cast<ExprStmt *>(s)->expr;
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
	case StmtType::FOR_EACH: {
		auto *f = static_cast<ForEachStmt *>(s);
		if (f->collections.size() != 1 || f->loopVars.size() != 1 || f->isRef.size() > 1 || (!f->isRef.empty() && f->isRef[0]) || f->varStys.empty() || !f->varStys[0] || f->varStys[0]->k != TK::Int) return false;
		Expr *c = f->collections[0];
		if (c->type == ExprType::RANGE) {
			auto *r = static_cast<RangeExpr *>(c);
			if (!r->startInclusive || (r->start && !pureExpr(r->start, p)) || !r->end || !pureExpr(r->end, p) || (r->step && !pureExpr(r->step, p))) return false;
		} else if (builtinFn(c) && static_cast<CallExpr *>(c)->name == "range" && static_cast<CallExpr *>(c)->args.size() >= 1 && static_cast<CallExpr *>(c)->args.size() <= 3) {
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
	struct Ent { std::string name; RgV v; std::set<std::string> deps; }; // a name, or `l - r` of two compared expressions (then deps: the names in it)
	struct Loop { Stmt *s; bool inner; std::string turns; }; // turns: the interval of its variable
	struct Acc { Stmt *loop; std::vector<IndexExpr *> chain; std::vector<RgV> idx; Expr *root; std::string list; size_t depth; bool intElem; std::string work; };
	std::vector<Ent> scope;
	std::vector<Loop> loops;
	std::vector<Acc> accs;
	std::map<Stmt *, std::vector<std::pair<const void *, RgV>>> steps; // `while` counters: the increment and the interval behind it
	std::vector<std::string> defs;	 // text of the placeholder \x02<n>\x03
	bool plainTargets = true, elemStores = false;
	std::vector<Expr *> stores; // the roots (a variable or a field) of the lists the region stores into
	explicit Planner(Emitter &em) : e(em) {
		field = [this](GetExpr *g) { return plainField(g); };
		p.field = &field;
	}

	// ---- names, places
	bool plainField(GetExpr *g) {
		if (!g->sty || !g->object || g->object->type != ExprType::VAR || !g->object->sty || g->object->sty->k != TK::Class || !classOfType(g->object->sty)) return false;
		const std::string &on = static_cast<VarExpr *>(g->object)->name;
		if (on == "self" ? !(e.cur && e.cur->cls) : !objVar(on)) return false;
		if (g->res || !e.classes.count(classOfType(g->object->sty)->name) || e.mayBeNull(g->object) || e.trackedF(g->object->sty, g->name)) return false;
		if (!(scalarT(g->sty) || listT(g->sty)) || bigT(g->sty)) return false;
		for (CInfo *x : e.classes[classOfType(g->object->sty)->name].mro) // a declared field, not a property, class variable or reflection name
			for (LetStmt *l : e.allFields(*x)) if (l->name == "self." + g->name) return true;
		return false;
	}
	bool objVar(const std::string &n) {
		VarInfo *v = e.find(n);
		return v && v->k == K::O && !v->eref && !v->vref && !v->cpp.empty();
	}
	VarInfo *intVar(const std::string &n) { // an int variable whose value the region cannot change, or changes only under this name
		VarInfo *v = e.find(n);
		if (!v || v->k != K::I || v->dyn || v->typedBig || v->eref || v->vref || bigT(v->ty) || v->cpp.empty()) return nullptr;
		const bool shared = v->boxed || v->global || v->viaRef || v->isAlias || v->capBoxed || v->borrowed || v->refElem || !v->alive.empty() || e.refNames.count(n);
		if (shared && !plainTargets) return nullptr; // a store through a reference could reach it
		if ((v->viaRef || v->isAlias || v->borrowed || v->refElem || v->boxed || v->capBoxed) && (elemStores || !p.fields.empty())) return nullptr; // it can be the name of an element or a field
		return v;
	}
	bool listVar(const std::string &n) {
		VarInfo *v = e.find(n);
		return v && !p.assigned.count(n) && !v->dyn && !v->eref && !v->vref && v->tlSyncs.empty() && !v->cpp.empty() && (v->k == K::G || v->k == K::LX || isList(v->k)) && !(v->ty && (isStackArray(v->ty) || isBitset(v->ty)));
	}
	bool rootPlace(Expr *x) { return listT(x->sty) && (x->type == ExprType::VAR ? listVar(static_cast<VarExpr *>(x)->name) : x->type == ExprType::GET && plainField(static_cast<GetExpr *>(x)) && !isStackArray(x->sty)); }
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
	static bool intLit(Expr *x, long long &v) {
		bool neg = false;
		if (x && x->type == ExprType::BINARY && static_cast<BinExpr *>(x)->unary && static_cast<BinExpr *>(x)->op == TokenType::MINUS) { neg = true; x = static_cast<BinExpr *>(x)->right; }
		auto *n = x && x->type == ExprType::NUMBER ? static_cast<NumberExpr *>(x) : nullptr;
		if (!n || n->isFloat || n->fw || !(n->val >= 0 && n->val < 9007199254740992.0)) return false;
		v = neg ? -(long long)n->val : (long long)n->val;
		return true;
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
		if (Ent *en = entry(n)) return en->v;
		if (p.assigned.count(n)) return {};
		VarInfo *v = intVar(n);
		return v ? of("ys::rg_at(" + e.ex(varNode(n)).c + ")") : RgV{};
	}
	size_t ahead = 0; // 1: the condition of a `while` is looked at before its loop is entered
	std::map<std::string, Expr *> nodes; // a VarExpr of each name met (for its type)
	Expr *varNode(const std::string &n) { return nodes[n]; }
	RgV rg(Expr *x) {
		if (!x || !x->sty || x->sty->k != TK::Int || bigT(x->sty)) return {};
		long long lv;
		if (intLit(x, lv)) return of("ys::rg_at(" + std::to_string(lv) + ")");
		switch (x->type) {
		case ExprType::VAR: { auto &n = static_cast<VarExpr *>(x)->name; nodes[n] = x; return x->res ? RgV{} : var(n); }
		case ExprType::GET: {
			auto *g = static_cast<GetExpr *>(x);
			if (!plainField(g) || p.fields.count(g->name) || !plainTargets) return {}; // (a store through a reference could be this field)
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
			if (!builtinFn(x) || c->args.empty()) return {};
			if (c->name == "length" || c->name == "len") {
				Expr *a = c->args[0];
				if (rootPlace(a)) return of("ys::rg_at((int64_t)" + e.ex(a).c + ".size())");
				if (a->type == ExprType::INDEX && rootPlace(static_cast<IndexExpr *>(a)->base)) { // `length(a[i])`
					RgV i = rg(static_cast<IndexExpr *>(a)->index), r;
					if (!i.ok()) return {};
					r.t = def("ys::rg_len(" + work() + ", " + e.ex(static_cast<IndexExpr *>(a)->base).c + ", " + i.t + ")");
					r.take(i);
					return r;
				}
				return {};
			}
			if (c->name == "abs") { RgV a = rg(c->args[0]); return two("rg_max", a, two("rg_sub", of("ys::rg_at(0)"), a)); }
			RgV r = rg(c->args[0]);
			for (size_t i = 1; i < c->args.size(); i++) r = two(c->name == "min" ? "rg_min" : "rg_max", r, rg(c->args[i]));
			return c->args.size() > 1 ? r : RgV{};
		}
		case ExprType::INDEX: { // an element of a flat int list the region does not store into: read once, when that is less work than the loops
			auto *ix = static_cast<IndexExpr *>(x);
			if (!rootPlace(ix->base) || kindOf(ix->base->sty) != K::LI) return {};
			RgV i = rg(ix->index), r;
			if (!i.ok() || std::bitset<32>(i.mask).count() >= loops.size() + ahead) return {};
			if (!stable(ix->base, r.flags)) return {};
			r.take(i);
			r.t = def("ys::rg_el(" + work() + ", " + e.ex(ix->base).c + ", " + i.t + ")");
			return r;
		}
		default: return {};
		}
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
	static bool intE(Expr *x) { return x && x->sty && x->sty->k == TK::Int && !bigT(x->sty); }
	void refine(Expr *c, bool yes) { // pushes narrower entries for the variables `c` (or its negation) compares
		if (!c || c->type != ExprType::BINARY) return;
		auto *b = static_cast<BinExpr *>(c);
		if (b->res || b->bar || b->unary || !b->left || !b->right) return;
		if (b->op == TokenType::AND ? yes : b->op == TokenType::OR && !yes) { refine(b->left, yes); refine(b->right, yes); return; }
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

	// ---- the walk
	static void assignedIn(const std::vector<Stmt *> &b, std::set<std::string> &out) {
		Emitter::visitStmts(b, [&](Stmt *s) {
			if (s->type == StmtType::LET) out.insert(static_cast<LetStmt *>(s)->name);
			else if (s->type == StmtType::ASSIGN && static_cast<AssignStmt *>(s)->target->type == ExprType::VAR) out.insert(static_cast<VarExpr *>(static_cast<AssignStmt *>(s)->target)->name);
			else if (s->type == StmtType::FOR_EACH) out.insert(static_cast<ForEachStmt *>(s)->loopVars[0]);
		}, [&](Expr *x) { if (x->type == ExprType::INC_DEC && static_cast<IncDecExpr *>(x)->expr->type == ExprType::VAR) out.insert(static_cast<VarExpr *>(static_cast<IncDecExpr *>(x)->expr)->name); });
	}
	static bool hasLoop(const std::vector<Stmt *> &b) {
		bool r = false;
		Emitter::visitStmts(b, [&](Stmt *s) { if (s->type == StmtType::FOR_EACH || s->type == StmtType::WHILE) r = true; }, [](Expr *) {});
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
	}
	void access(IndexExpr *ix) {
		std::vector<IndexExpr *> chain;
		Expr *r = ix;
		while (r->type == ExprType::INDEX) { chain.insert(chain.begin(), static_cast<IndexExpr *>(r)); r = static_cast<IndexExpr *>(r)->base; }
		for (IndexExpr *c : chain) expr(c->index);
		if (loops.empty() || !loops.back().inner || !rootPlace(r)) return;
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
			if (l->sty && (l->sty->k != TK::Int || bigT(l->sty))) v = RgV{};
			if (v.ok()) v.t = def(v.t);
			touch(l->name);
			scope.push_back({l->name, v, {}});
			return;
		}
		case StmtType::ASSIGN: {
			auto *a = static_cast<AssignStmt *>(s);
			if (a->op != TokenType::ASSIGN || a->target->type != ExprType::VAR) expr(a->target);
			expr(a->value);
			if (a->target->type != ExprType::VAR) return;
			const std::string &n = static_cast<VarExpr *>(a->target)->name;
			nodes[n] = a->target;
			RgV v;
			if (a->op == TokenType::ASSIGN) v = rg(a->value);
			else if (a->op == TokenType::PLUS_EQ || a->op == TokenType::MINUS_EQ) v = two(a->op == TokenType::PLUS_EQ ? "rg_add" : "rg_sub", var(n), rg(a->value));
			set(n, v);
			return;
		}
		case StmtType::EXPR: { // `k++`
			auto *i = static_cast<IncDecExpr *>(static_cast<ExprStmt *>(s)->expr);
			const std::string &n = static_cast<VarExpr *>(i->expr)->name;
			nodes[n] = i->expr;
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
			return;
		}
		case StmtType::FOR_EACH: forLoop(static_cast<ForEachStmt *>(s)); return;
		case StmtType::WHILE: whileLoop(static_cast<WhileStmt *>(s)); return;
		default: return;
		}
	}
	void forgetKnown(const std::set<std::string> &names) {
		for (Ent &en : scope) if (names.count(en.name)) en.v = RgV{};
		for (const std::string &n : names) touch(n);
	}
	void body(Stmt *s, const std::vector<Stmt *> &b, const std::string &turns, const std::function<void()> &enter) {
		std::set<std::string> ch;
		assignedIn(b, ch);
		const std::vector<Ent> keep = scope;
		loops.push_back({s, !hasLoop(b), turns});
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
		std::function<void(Expr *)> split = [&](Expr *x) {
			if (x->type == ExprType::BINARY && static_cast<BinExpr *>(x)->op == TokenType::AND && !static_cast<BinExpr *>(x)->res && !static_cast<BinExpr *>(x)->bar && !static_cast<BinExpr *>(x)->unary) { split(static_cast<BinExpr *>(x)->left); split(static_cast<BinExpr *>(x)->right); }
			else conj.push_back(x);
		};
		split(w->condition);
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
			if (q->type != StmtType::FOR_EACH && q->type != StmtType::WHILE) return;
			const long long t = literalTurns(q);
			if (!t) known = false; else in = std::max(in, t);
		}, [](Expr *) {});
		return known ? std::max(b - a + 1, 1LL) * in : 0;
	}
	bool run(Stmt *root) {
		if (!pureStmt(root, p) || !p.hasLoop) return false;
		if (const long long t = literalTurns(root)) if (t <= 40) return false;
		Emitter::visitStmts({root}, [&](Stmt *s) {
			if (s->type != StmtType::ASSIGN || static_cast<AssignStmt *>(s)->target->type != ExprType::INDEX) return;
			Expr *t = static_cast<AssignStmt *>(s)->target;
			while (t->type == ExprType::INDEX) t = static_cast<IndexExpr *>(t)->base;
			stores.push_back(t);
			elemStores = true;
		}, [](Expr *) {});
		for (const std::string &n : p.targets) {
			if (p.lets.count(n)) continue;
			VarInfo *v = e.find(n);
			if (!v || v->boxed || v->global || v->viaRef || v->isAlias || v->capBoxed || v->borrowed || v->refElem || v->eref || v->vref || !v->alive.empty() || e.refNames.count(n)) plainTargets = false;
		}
		for (Expr *t : stores) if (!rootPlace(t)) return false; // (a store the walk does not understand: `stable` could not judge it)
		Emitter::visitStmts({root}, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::VAR) nodes.emplace(static_cast<VarExpr *>(x)->name, x); });
		for (const std::string &n : p.targets) { // the value an outer variable has in front of the region
			if (p.lets.count(n) || !nodes.count(n)) continue;
			VarInfo *v = intVar(n);
			scope.push_back({n, v ? of(def("ys::rg_at(" + e.ex(nodes[n]).c + ")")) : RgV{}, {}});
		}
		stmt(root);
		return !accs.empty();
	}
};

} // namespace

// pureIndex, and also the declared fields of an object variable or of self
bool Emitter::quiet(Expr *e) { Planner pn(*this); return pureExpr(e, pn.p); }
// the same for a list: `x`, `obj.f`, `x[i]`, `obj.f[i][j]` with quiet indexes
bool Emitter::quietRow(Expr *e) {
	Planner pn(*this);
	for (; e->type == ExprType::INDEX; e = static_cast<IndexExpr *>(e)->base) if (!pureExpr(static_cast<IndexExpr *>(e)->index, pn.p)) return false;
	return e->type == ExprType::VAR || (e->type == ExprType::GET && pn.plainField(static_cast<GetExpr *>(e)));
}

struct NestGuard { // the state of one region, reset also when emission throws
	Emitter *e;
	explicit NestGuard(Emitter *em) : e(em) {}
	~NestGuard() { e->nestInner.clear(); e->verFast.clear(); e->verSafe.clear(); e->verDiv.clear(); e->inNest = false; }
};

void Emitter::forEach(ForEachStmt *f, std::string &out, int d) {
	versioned(f, out, d, [&](std::string &o, int dd) { forEachBody(f, o, dd); });
}

// a loop: the plan of its region in front of it when it is the outermost loop of one, then the loop (an innermost one twice: the unchecked copy behind the flags, and as written)
void Emitter::versioned(Stmt *f, std::string &out, int d, const std::function<void(std::string &, int)> &emit) {
	if (!proofsOn || gSpawnTicks) { emit(out, d); return; }
	if (inNest) { versionedInner(f, out, d, emit); return; }
	NestGuard g(this);
	std::string pre;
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
	out += I + "if (" + pl.guard + ") {\n";
	for (const void *n : pl.nodes) verFast.insert(n);
	for (const void *n : pl.safe) verSafe.insert(n);
	for (const void *n : pl.div) verDiv.insert(n);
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
	verVal = pl.valued;
	emit(out, d + 1);
	verVal = false;
	verRow.clear();
	for (const void *n : pl.nodes) verFast.erase(n);
	for (const void *n : pl.safe) verSafe.erase(n);
	for (const void *n : pl.div) verDiv.erase(n);
	out += I + "} else {\n";
	emit(out, d + 1);
	out += I + "}\n";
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
		if (!proven) gain[a.loop] = true;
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
			if (!a.intElem || a.depth < 3 || a.chain.size() > 2 || std::bitset<32>(mask).count() >= a.depth) continue;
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
	std::set<std::string> used;
	for (auto it = plans.begin(); it != plans.end();) {
		if (!gain[it->first]) { it = plans.erase(it); continue; }
		for (auto &fl : need[it->first]) { it->second.guard += (it->second.guard.empty() ? "" : " && ") + fl; used.insert(fl); }
		++it;
	}
	if (plans.empty()) return;
	// the intervals the questions name, then the questions
	std::set<size_t> live;
	std::function<void(const std::string &)> mark = [&](const std::string &t) {
		for (size_t i = 0; (i = t.find('\x02', i)) != std::string::npos; i++) { const size_t n = std::stoul(t.substr(i + 1)); if (live.insert(n).second) mark(pn.defs[n]); }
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
	for (auto &kv : plans) nestInner[kv.first] = std::move(kv.second);
}
} // namespace ysemit
