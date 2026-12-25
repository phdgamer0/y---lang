// Strict native backend, B8 for nests (report D226): bounds checks of list accesses in the innermost loops of a counted loop nest, hoisted by versioning.
//
// A "region" is a counted loop whose whole body (nested loops included) can neither resize, replace nor free a list: only scalar `let`s, scalar and
// scalar-element stores, `if`, counted loops, `break` / `continue` and a few built-ins on scalars (`pureStmt` below). Nothing in it runs user code, so no
// alias, closure, method, destructor or other task can change a list while it runs. Before the region the emitter asks `ys::ix_fit` (strict_rt.hpp) once
// whether every index the region's innermost loops use lies inside its list for the whole range of its loop variables. Each such innermost loop is then
// written twice: `if (fits) { loop with ys::atu } else { the loop as written }`. The question only answers yes or no and raises nothing, so an error
// still comes from the original loop at the same iteration, after the same effects, and a loop that runs zero times asks for nothing.
//
// Indexes it understands: a loop variable of the region (its bounds a literal, a plain int local the region does not change, or `length(list)`), such a
// local, a literal; lists: a plain local list or by-value parameter, one or two levels (`x[i]`, `x[i][k]`). Everything else keeps its check.
#include "strict_emit_internal.hpp"
#include <bitset>

namespace ysemit {
namespace {
bool scalarT(const SType *t) { return t && (t->k == TK::Int || t->k == TK::Float || t->k == TK::Bool); }
bool listT(const SType *t) { return t && t->k == TK::List; }

struct Pure {
	std::set<std::string> assigned; // names a `let`, an assignment, `++` or a loop header of the region binds
	std::set<std::string> lets, targets; // the `let`s of the region; the scalars it assigns or increments
	bool ok = true;
	bool hasLoop = false;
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

struct Bound { bool ok = false; std::string txt; };
struct LoopVar { std::string name; bool ok = false; std::string lo, hi; };
struct Access { IndexExpr *inner = nullptr, *outer = nullptr; std::string list, listName, s1, s2; std::string key; unsigned mask = 0; bool intElem = false; size_t depth = 0; };
} // namespace
bool pureIndex(Expr *e) { Pure p; return pureExpr(e, p); } // D226: a scalar index with no effect but a read of an element; evaluating it twice is not observable

// the parts of a counted loop: start (null: 0), end, and whether the shape is the plain `a..b` / `range(a, b)` the spans understand
static bool rangeParts(ForEachStmt *f, Expr *&a, Expr *&b) {
	a = b = nullptr;
	Expr *c = f->collections[0];
	if (c->type == ExprType::RANGE) {
		auto *r = static_cast<RangeExpr *>(c);
		if (r->step || r->endInclusive) return false;
		a = r->start; b = r->end;
		return b != nullptr;
	}
	auto *cl = static_cast<CallExpr *>(c);
	if (cl->args.size() == 1) b = cl->args[0];
	else if (cl->args.size() == 2) { a = cl->args[0]; b = cl->args[1]; }
	else return false;
	return true;
}

struct NestGuard { // the state of one region, reset also when emission throws
	Emitter *e;
	explicit NestGuard(Emitter *em) : e(em) {}
	~NestGuard() { e->nestInner.clear(); e->verFast.clear(); e->inNest = false; }
};

void Emitter::forEach(ForEachStmt *f, std::string &out, int d) {
	if (!proofsOn || gSpawnTicks) { forEachBody(f, out, d); return; }
	if (inNest) { forEachBodyV(f, out, d); return; }
	NestGuard g(this);
	nestPlan(f, out, d);
	forEachBodyV(f, out, d);
}

// the loop as written, or, for an innermost loop of a planned region, the unchecked copy behind the flags and then the loop as written
void Emitter::forEachBodyV(ForEachStmt *f, std::string &out, int d) {
	auto it = nestInner.find(f);
	if (it == nestInner.end()) { forEachBody(f, out, d); return; }
	NestInner pl = std::move(it->second);
	nestInner.erase(it);
	const std::string I = ind(d);
	out += I + "if (" + pl.guard + ") {\n";
	for (const void *n : pl.nodes) verFast.insert(n);
	for (auto &r : pl.rows) { // the rows that stay the same through the loop, fetched once (the guard holds: the index is inside the list)
		Em base = ex(r.node->base), idx = ex(r.node->index);
		out += I + "    auto &" + r.name + " = ys::dr(ys::atu(" + base.c + ", " + idx.c + "));\n";
	}
	verRow = pl.rowOf;
	verVal = pl.valued;
	forEachBody(f, out, d + 1);
	verVal = false;
	verRow.clear();
	for (const void *n : pl.nodes) verFast.erase(n);
	out += I + "} else {\n";
	forEachBody(f, out, d + 1);
	out += I + "}\n";
}

// plans the region that starts at `f` (if it is one) and writes the questions in front of it
void Emitter::nestPlan(ForEachStmt *f, std::string &out, int d) {
	if (compBodies.count(f)) return;
	Pure p;
	if (!pureStmt(f, p) || !p.hasLoop) return;
	// a loop variable may not be bound twice in the region (an inner loop of the same name, a `let` of it)
	{
		std::set<std::string> seen;
		bool bad = false;
		std::function<void(const std::vector<Stmt *> &)> walk = [&](const std::vector<Stmt *> &b) {
			for (Stmt *s : b) {
				if (s->type == StmtType::FOR_EACH) { auto *l = static_cast<ForEachStmt *>(s); if (!seen.insert(l->loopVars[0]).second) bad = true; walk(l->body); }
				else if (s->type == StmtType::IF) { auto *i = static_cast<IfStmt *>(s); walk(i->body); walk(i->elseBody); for (auto &e : i->elifs) walk(e.second); }
			}
		};
		std::vector<Stmt *> one = {f};
		walk(one);
		if (bad) return;
		visitStmts(one, [&](Stmt *s) {
			if (s->type == StmtType::LET && seen.count(static_cast<LetStmt *>(s)->name)) bad = true;
			if (s->type == StmtType::ASSIGN && static_cast<AssignStmt *>(s)->target->type == ExprType::VAR && seen.count(static_cast<VarExpr *>(static_cast<AssignStmt *>(s)->target)->name)) bad = true;
			if (s->type == StmtType::EXPR && static_cast<ExprStmt *>(s)->expr && static_cast<ExprStmt *>(s)->expr->type == ExprType::INC_DEC) {
				Expr *t = static_cast<IncDecExpr *>(static_cast<ExprStmt *>(s)->expr)->expr;
				if (t->type == ExprType::VAR && seen.count(static_cast<VarExpr *>(t)->name)) bad = true;
			}
		}, [](Expr *) {});
		if (bad) return;
	}
	auto plainInt = [&](const std::string &n) -> VarInfo * {
		if (p.assigned.count(n) || refNames.count(n)) return nullptr; // a name with a reference to it can change under that other name
		VarInfo *bi = find(n);
		if (!bi || bi->k != K::I || bi->boxed || bi->global || bi->dyn || bi->typedBig || bi->viaRef || bi->isAlias || bi->eref || bi->vref || bi->capBoxed || bi->borrowed || bi->refElem || !bi->alive.empty() || !bi->gcnt.empty() || bigT(bi->ty) || bi->cpp.empty()) return nullptr;
		return bi;
	};
	auto plainList = [&](const std::string &n, bool nested) -> VarInfo * {
		if (p.assigned.count(n)) return nullptr;
		VarInfo *lv = find(n);
		if (!lv || lv->boxed || lv->global || lv->dyn || lv->viaRef || lv->refElem || lv->borrowed || lv->eref || lv->isAlias || lv->capBoxed || lv->cpp.empty() || !lv->alive.empty() || !lv->gcnt.empty()) return nullptr;
		if (nested ? lv->k != K::G : !(lv->k == K::G || isList(lv->k))) return nullptr;
		return lv;
	};
	auto lit = [&](Expr *x, std::string &txt) {
		auto *nx = x && x->type == ExprType::NUMBER ? static_cast<NumberExpr *>(x) : nullptr;
		if (!nx || nx->isFloat || nx->fw || !(nx->val >= 0 && nx->val < 9007199254740992.0)) return false;
		txt = std::to_string((long long)nx->val);
		return true;
	};
	// a bound of a loop: a literal, a plain int local the region does not change, `length(list)`
	auto bound = [&](Expr *x, std::string &txt) {
		if (!x) { txt = "0"; return true; }
		if (lit(x, txt)) return true;
		if (x->type == ExprType::VAR) { VarInfo *bi = plainInt(static_cast<VarExpr *>(x)->name); if (bi) { txt = bi->cpp; return true; } return false; }
		if (builtinFn(x)) {
			auto *c = static_cast<CallExpr *>(x);
			if ((c->name == "length" || c->name == "len") && c->args.size() == 1 && c->args[0]->type == ExprType::VAR) {
				VarInfo *lv = plainList(static_cast<VarExpr *>(c->args[0])->name, false);
				if (lv) { txt = "(int64_t)" + lv->cpp + ".size()"; return true; }
			}
		}
		return false;
	};

	std::vector<LoopVar> scope;
	std::map<std::string, std::string> flagOf; // the question as text -> its flag
	std::string pre;
	std::map<const ForEachStmt *, NestInner> plans;
	std::map<const ForEachStmt *, std::vector<Access>> accOf;
	bool any = false;

	// the span of one index expression: a loop variable of the region, a plain int local the region keeps, or a non-negative literal
	unsigned usedMask = 0; // the loops of the scope whose variable the spans of the access being collected use
	auto spanOf = [&](Expr *e, std::string &txt) {
		if (!e || !e->sty || e->sty->k != TK::Int) return false;
		std::string l;
		if (lit(e, l)) { txt = "ys::ix_at(" + l + ")"; return true; }
		if (e->type != ExprType::VAR) return false;
		const std::string &n = static_cast<VarExpr *>(e)->name;
		for (size_t i = scope.size(); i-- > 0;) if (scope[i].name == n) {
			if (!scope[i].ok) return false;
			usedMask |= 1u << i;
			txt = "ys::ix_span(" + scope[i].lo + ", " + scope[i].hi + ")";
			return true;
		}
		VarInfo *bi = plainInt(n);
		if (!bi) return false;
		txt = "ys::ix_at(" + bi->cpp + ")";
		return true;
	};

	std::function<void(Expr *, std::vector<Access> &)> collect = [&](Expr *e, std::vector<Access> &acc) {
		if (!e) return;
		if (e->type == ExprType::INDEX) {
			auto *ix = static_cast<IndexExpr *>(e);
			IndexExpr *inner = nullptr;
			Expr *b = ix->base;
			if (b->type == ExprType::INDEX && static_cast<IndexExpr *>(b)->base->type == ExprType::VAR) inner = static_cast<IndexExpr *>(b);
			Expr *vb = inner ? inner->base : b;
			if (vb->type == ExprType::VAR) {
				const std::string &ln = static_cast<VarExpr *>(vb)->name;
				VarInfo *lv = plainList(ln, inner != nullptr);
				std::string s1, s2;
				usedMask = 0;
				bool good = lv && spanOf(inner ? inner->index : ix->index, s1) && (!inner || spanOf(ix->index, s2));
				if (good && inner && !(listT(inner->sty) && ix->sty && scalarT(ix->sty) == true)) good = false; // two levels: a row, then a scalar of it
				if (good && !inner && lv->k == K::G && ix->sty && !scalarT(ix->sty)) good = false;
				if (good) {
					Access a;
					a.inner = inner; a.outer = ix; a.list = lv->cpp; a.listName = ln; a.s1 = s1; a.s2 = s2; a.mask = usedMask; a.depth = scope.size();
					a.intElem = ix->sty && ix->sty->k == TK::Int && !bigT(ix->sty);
					a.key = "ys::ix_fit(" + lv->cpp + ", " + s1 + (inner ? ", " + s2 : "") + ")";
					acc.push_back(a);
				}
			}
		}
		kids(e, [&](Expr *k) { collect(k, acc); });
	};
	std::function<void(const std::vector<Stmt *> &, std::vector<Access> &)> collectB = [&](const std::vector<Stmt *> &b, std::vector<Access> &acc) {
		for (Stmt *s : b) {
			switch (s->type) {
			case StmtType::LET: collect(static_cast<LetStmt *>(s)->value, acc); break;
			case StmtType::ASSIGN: collect(static_cast<AssignStmt *>(s)->target, acc); collect(static_cast<AssignStmt *>(s)->value, acc); break;
			case StmtType::EXPR: collect(static_cast<ExprStmt *>(s)->expr, acc); break;
			case StmtType::IF: {
				auto *i = static_cast<IfStmt *>(s);
				collect(i->condition, acc); collectB(i->body, acc); collectB(i->elseBody, acc);
				for (auto &e : i->elifs) { collect(e.first, acc); collectB(e.second, acc); }
				break;
			}
			case StmtType::FOR_EACH: break; // an innermost loop has none
			default: break;
			}
		}
	};
	std::function<void(ForEachStmt *)> loop = [&](ForEachStmt *l) {
		Expr *a, *b;
		LoopVar lv;
		lv.name = l->loopVars[0];
		std::string lo, hi;
		lv.ok = rangeParts(l, a, b) && bound(a, lo) && bound(b, hi);
		if (lv.ok) { lv.lo = lo; lv.hi = hi; }
		scope.push_back(lv);
		bool inner = true;
		std::function<void(const std::vector<Stmt *> &)> subs = [&](const std::vector<Stmt *> &bl) {
			for (Stmt *s : bl) {
				if (s->type == StmtType::FOR_EACH) { inner = false; loop(static_cast<ForEachStmt *>(s)); }
				else if (s->type == StmtType::IF) { auto *i = static_cast<IfStmt *>(s); subs(i->body); subs(i->elseBody); for (auto &e : i->elifs) subs(e.second); }
			}
		};
		subs(l->body);
		if (inner) {
			std::vector<Access> acc;
			collectB(l->body, acc);
			NestInner pl;
			std::set<std::string> seenFlags;
			for (Access &a2 : acc) {
				auto fo = flagOf.find(a2.key);
				if (fo == flagOf.end()) {
					const std::string fl = tmp("fits");
					pre += ind(d) + "const bool " + fl + " = " + a2.key + ";\n";
					fo = flagOf.emplace(a2.key, fl).first;
				}
				if (seenFlags.insert(fo->second).second) pl.guard += (pl.guard.empty() ? "" : " && ") + fo->second;
				pl.nodes.push_back(a2.outer);
				if (a2.inner) pl.nodes.push_back(a2.inner);
			}
			// `x[i][k]` with i the same in every turn of this loop: the row is fetched once in front of the unchecked copy
			// (a loop that runs no turn fetches nothing: the copy with a fetch is taken only when the loop has a turn; the flags alone are true for a list nobody indexes then)
			for (Access &a2 : acc) {
				if (!lv.ok || !a2.inner || a2.inner->index->type != ExprType::VAR || static_cast<VarExpr *>(a2.inner->index)->name == l->loopVars[0]) continue;
				bool dup = false;
				for (auto &r : pl.rows) if (r.node->base->type == ExprType::VAR && a2.inner->base->type == ExprType::VAR && static_cast<VarExpr *>(r.node->base)->name == static_cast<VarExpr *>(a2.inner->base)->name && static_cast<VarExpr *>(r.node->index)->name == static_cast<VarExpr *>(a2.inner->index)->name) { pl.rowOf[a2.inner] = r.name; dup = true; }
				if (dup) continue;
				NestRow nr;
				nr.node = a2.inner;
				nr.name = tmp("row");
				pl.rows.push_back(nr);
				pl.rowOf[a2.inner] = nr.name;
			}
			if (!pl.rows.empty()) pl.guard += " && " + lv.lo + " < " + lv.hi;
			if (!pl.nodes.empty()) { plans[l] = pl; accOf[l] = acc; any = true; }
		}
		scope.pop_back();
	};
	loop(f);
	if (!any) return;
	// Element values (D226 (d)): a loop three deep whose access leaves one loop out (`a[i][k] * b[k][j]` in i, j, k) reads each element many times. The elements the
	// copy reads are scanned once (O(rows x columns), against O(n**3) turns); when all lie in [0, 2**31 - 1] the copy is analysed again with that as the value of
	// those reads, so a product of two cannot overflow and a `%` has a non-negative operand. Sound only if (1) every scalar the region assigns is declared inside it
	// (what the assumption gives a variable cannot flow into a copy that was not taken), (2) no store of the region can reach a scanned list: not the same name, and
	// where the two could still share storage (rows, references) it is compared at run time (ix_apart).
	if (cur && cur->f && !compBodies.count(f)) {
		bool locals = true;
		for (const std::string &t : p.targets) if (!p.lets.count(t)) locals = false;
		std::set<std::string> roots; // lists the region stores into
		bool storesOk = locals;
		visitStmts({f}, [&](Stmt *st) {
			if (st->type != StmtType::ASSIGN || static_cast<AssignStmt *>(st)->target->type != ExprType::INDEX) return;
			Expr *t = static_cast<AssignStmt *>(st)->target;
			int lvls = 0;
			while (t->type == ExprType::INDEX) { t = static_cast<IndexExpr *>(t)->base; lvls++; }
			if (t->type != ExprType::VAR || lvls > 2) storesOk = false; else roots.insert(static_cast<VarExpr *>(t)->name);
		}, [](Expr *) {});
		bool inFn = false;
		visitStmts(cur->f->body, [&](Stmt *st) { if (st == f) inFn = true; }, [](Expr *) {});
		std::set<const void *> assume;
		std::map<const ForEachStmt *, std::vector<std::string>> need;
		std::map<std::string, std::string> valFlag, apartFlag;
		std::string pre2;
		for (auto &kv : accOf) {
			if (!storesOk || !inFn) break;
			for (Access &a2 : kv.second) {
				if (!a2.intElem || a2.depth < 3 || std::bitset<32>(a2.mask).count() >= a2.depth || roots.count(a2.listName)) continue;
				VarInfo *xv = find(a2.listName);
				bool ok = xv != nullptr;
				std::vector<std::string> aps;
				for (const std::string &t : roots) {
					VarInfo *tv = find(t);
					if (!tv || t == a2.listName) { ok = false; break; }
					// lists of rows can share cells; a list held under its own name (a local, a by-value parameter: the call copies what the callee can write, D227)
					// shares its storage with none, a reference, a global or a borrowed one can be the scanned list or one of its rows
					const bool own = !tv->boxed && !tv->global && !tv->dyn && !tv->viaRef && !tv->refElem && !tv->borrowed && !tv->eref && !tv->isAlias && !tv->capBoxed;
					const std::string tt = cppT(tv->ty), xt = cppT(xv->ty);
					if (tt == xt ? (tv->k == K::G || !own) : (!own && xt.find(tt) != std::string::npos)) {
						auto fo = apartFlag.find(t + "|" + a2.listName);
						if (fo == apartFlag.end()) {
							const std::string fl = tmp("apart");
							pre2 += ind(d) + "const bool " + fl + " = ys::ix_apart(" + tv->cpp + ", " + xv->cpp + ");\n";
							fo = apartFlag.emplace(t + "|" + a2.listName, fl).first;
						}
						aps.push_back(fo->second);
					}
				}
				if (!ok) continue;
				const std::string key = "ys::ix_vals(" + a2.list + ", " + a2.s1 + (a2.inner ? ", " + a2.s2 : "") + ", 0, 2147483647)";
				auto fo = valFlag.find(key);
				if (fo == valFlag.end()) {
					const std::string fl = tmp("vals");
					pre2 += ind(d) + "const bool " + fl + " = " + key + ";\n";
					fo = valFlag.emplace(key, fl).first;
				}
				need[kv.first].push_back(fo->second);
				for (auto &x : aps) need[kv.first].push_back(x);
				assume.insert(a2.outer);
			}
		}
		if (!assume.empty()) {
			rng::Facts got;
			computeFacts(cur->f, &assume, &got);
			if (std::getenv("YS_DEBUG_PROOFS")) fprintf(stderr, "nest %s: assumed %zu nodes, %zu safe %zu nonneg\n", cur->f->name.c_str(), assume.size(), got.safe.size(), got.nonneg.size());
			for (auto *q : got.safe) rfv.safe.insert(q);
			for (auto *q : got.nonneg) rfv.nonneg.insert(q);
			pre += pre2;
			for (auto &kv : need) {
				NestInner &pl = plans[kv.first];
				std::set<std::string> seen;
				for (auto &fl : kv.second) if (seen.insert(fl).second) pl.guard += " && " + fl;
				pl.valued = true;
			}
		}
	}
	out += pre;
	inNest = true;
	nestInner = std::move(plans);
}
} // namespace ysemit
