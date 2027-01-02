// Value-range analysis for the strict native backend (docs/longtail.md "Native speed 3b proofs").
// Per function: intervals of the int variables at every point (flow sensitive, loops by widening and narrowing, branch refinement),
// from which the emitter learns which `+ - *` cannot leave 64 bits, which `%` `//` have non-negative operands, and which list
// indexes are inside the list. Everything it does not understand is "top" (the whole int64 range), so a fact is only given when proven.
//
// What makes a name tracked: an int variable that is a local or a by-value parameter and is never passed as `@x`, bound by `= @x`,
// captured by a closure, changed by `++` inside an expression, or by `skip` / `delete`. A call cannot change a tracked variable (no alias
// exists), so an expression has one value of each variable.
// Counters (C2): an int that is only ever set to small constants and moved by at most 8 per statement stays within +-(2**61 + 2**32):
// reaching 2**61 takes 2**58 increments, years of run time (accepted by the owner).
#pragma once
#include "ylang/ast.hpp"
#include "ylang/int128.hpp"
#include "ylang/strict_types.hpp"
#include "../strict_walk.hpp"
#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace rng {
struct Facts {
	std::unordered_set<const void *> safe;   // BinExpr / AssignStmt / IncDecExpr whose `+ - *` result stays in int64
	std::unordered_set<const void *> nonneg; // BinExpr / AssignStmt `%` `//` with a non-negative dividend and a positive divisor
	std::unordered_set<const void *> inb;    // IndexExpr into a list with an index inside it
	std::unordered_set<const void *> halve; // WhileStmt that is a `Halving` whose count stays in int64: written with a count of leading zeros
	// B8: `xs[i]` (xs a local list or by-value parameter nothing can resize, i a plain int variable) not proven here: IndexExpr -> (list name, index variable);
	// the emitter proves it once before a counted loop over i (0 <= start, end <= size) and runs the loop unchecked
	std::unordered_map<const void *, std::pair<std::string, std::string>> cand;
	// B4: every self call passes `p - k` (k >= 1) for the parameter number recParam, p is never assigned, and at every call p >= recLo:
	// the depth below an entry with p = p0 is at most p0 - recLo + 1 frames
	bool recOk = false;
	int recParam = -1;
	long long recLo = 0;
	std::map<std::string, long long> need; // list fields of `self` the entry test may assume: how many elements the proven indexes want
	bool retSeen = false; // the int results of the function lie in [retLo, retHi]
	long long retLo = 0, retHi = 0;
	std::unordered_map<const void *, long long> term; // AssignStmt `f += n` / `f -= n` (f a float, n an int): the largest |n| (saturated at 2**63 - 1)
};

// what the emitter tells the analysis about calls and globals
struct Table { long long lo = 0, hi = 0, n = 0; bool ints = false; }; // a constant global list of numbers: how many, and what its ints lie in
struct Hooks {
	std::function<const Table *(const std::string &name)> table; // the global `let const` list of this name, null: there is none
	std::function<const Table *(const Resolved *call)> result; // what the int result of a function of the program lies in, null: not known
	std::function<bool(const std::string &name, size_t pos)> refParam; // a function / method of this name has a `@x` parameter at pos
	std::function<bool(const std::string &name)> isGlobal; // the program has a global variable of this name
	std::function<bool(const std::string &name, long long &v)> intConst; // the global `let const` int of this name is the literal v
	std::function<bool(const std::string &enumName, long long &lo, long long &hi)> enumRange; // every member of the enum is an int in [lo, hi]
};

// `while x > 1 do: { x = x >> 1 n++ }` (or `x > 0`, `x // 2`, the two statements in any order): n grows by the number of bits
struct Halving { std::string x, n; int stop = 0; };
inline bool halving(const WhileStmt *w, Halving &h) {
	auto lit = [](Expr *e, int v) { return e && e->type == ExprType::NUMBER && !static_cast<NumberExpr *>(e)->isFloat && !static_cast<NumberExpr *>(e)->fw && static_cast<NumberExpr *>(e)->val == v; };
	auto var = [](Expr *e) { return e && e->type == ExprType::VAR && e->sty && e->sty->k == TK::Int ? static_cast<VarExpr *>(e)->name : std::string(); };
	if (!w->condition || w->condition->type != ExprType::BINARY || w->body.size() != 2) return false;
	auto *c = static_cast<BinExpr *>(w->condition);
	if (c->op != TokenType::GT || !c->left || !(lit(c->right, 0) || lit(c->right, 1))) return false;
	h.stop = lit(c->right, 1);
	h.x = var(c->left);
	bool half = false, step = false;
	for (Stmt *s : w->body) {
		if (s->type == StmtType::EXPR) {
			Expr *x = static_cast<ExprStmt *>(s)->expr;
			if (x && x->type == ExprType::INC_DEC && static_cast<IncDecExpr *>(x)->isIncrement) { h.n = var(static_cast<IncDecExpr *>(x)->expr); step = true; }
		} else if (s->type == StmtType::ASSIGN) {
			auto *a = static_cast<AssignStmt *>(s);
			const std::string t = var(a->target);
			if (a->lockType || t.empty()) return false;
			if (t != h.x) { h.n = t; step = a->op == TokenType::PLUS_EQ && lit(a->value, 1); continue; }
			if (a->op == TokenType::ASSIGN && a->value && a->value->type == ExprType::BINARY) {
				auto *b = static_cast<BinExpr *>(a->value);
				half = b->left && !b->unary && var(b->left) == h.x && ((b->op == TokenType::BITWISE_SHR && lit(b->right, 1)) || (b->op == TokenType::FLOOR_DIV && lit(b->right, 2)));
			} else half = (a->op == TokenType::BITWISE_SHR_EQ && lit(a->value, 1)) || (a->op == TokenType::FLOOR_DIV_EQ && lit(a->value, 2));
		}
	}
	return half && step && !h.x.empty() && !h.n.empty() && h.x != h.n;
}

typedef y_i128 W; // the intervals are exact 128-bit integers (cl.exe: the class in int128.hpp)
static const W MINI = -((W)1 << 63), MAXI = ((W)1 << 63) - 1;
static const W MAXLEN = (W)1 << 40; // no list or string holds more elements than this
static const W INF = (W)1 << 100;
static const W CNT = ((W)1 << 61) + ((W)1 << 32); // counter bound
struct Iv {
	W lo = MINI, hi = MAXI;
	bool empty() const { return lo > hi; }
};
inline Iv mk(W a, W b) { Iv r; r.lo = a; r.hi = b; return r; }
inline Iv clip(Iv a) { if (a.lo < MINI) a.lo = MINI; if (a.hi > MAXI) a.hi = MAXI; if (a.lo > a.hi) { a.lo = MINI; a.hi = MAXI; } return a; }
inline Iv hull(const Iv &a, const Iv &b) { return mk(a.lo < b.lo ? a.lo : b.lo, a.hi > b.hi ? a.hi : b.hi); }
inline Iv meet(const Iv &a, const Iv &b) { Iv r = mk(a.lo > b.lo ? a.lo : b.lo, a.hi < b.hi ? a.hi : b.hi); return r.empty() ? a : r; } // an empty meet is dead code: keep the old value (sound)
inline bool within(const Iv &a, const Iv &b) { return a.lo >= b.lo && a.hi <= b.hi; }
inline bool fits(const Iv &a) { return a.lo >= MINI && a.hi <= MAXI; }
inline W isqrt(W v) { if (v < 0) return -1; W r = 0; for (W b = (W)1 << 31; b; b >>= 1) if ((r + b) * (r + b) <= v) r += b; return r; }
inline W fdivW(W a, W b) { W q = a / b; if ((a % b != 0) && ((a < 0) != (b < 0))) q--; return q; }

// what a run-time test at the entry of a function lets the analysis assume (the emitter makes the test and a copy of the function that uses the facts)
struct Entry {
	std::map<std::string, Iv> params;    // int parameters and the interval they lie in
	std::map<std::string, W> fields;     // fields of `self` that hold a list: at least this many elements (nothing in the function can resize them)
	bool empty() const { return params.empty() && fields.empty(); }
};

inline bool intLit(Expr *x, W &v) {
	if (!x || x->type != ExprType::NUMBER || !x->sty || x->sty->k != TK::Int) return false;
	auto *n = static_cast<NumberExpr *>(x);
	if (n->isFloat || n->fw || n->raw.empty()) return false;
	errno = 0;
	char *end = nullptr;
	long long t = strtoll(n->raw.c_str(), &end, 0);
	if (errno || (end && *end)) return false;
	v = t;
	return true;
}
// `(x && M) === 0` with H the highest bit of M: a number from -H to 2H - 1 has the bit H set unless it is 0..H-1
inline bool maskTest(Expr *m, Expr *zero, std::string *var, W *high) {
	W z, mask = 0;
	if (!intLit(zero, z) || z != 0 || !m || m->type != ExprType::BINARY) return false;
	auto *a = static_cast<BinExpr *>(m);
	if (!a->left || a->unary || a->op != TokenType::BITWISE_AND) return false;
	Expr *x = a->left;
	if (!intLit(a->right, mask)) { x = a->right; if (!intLit(a->left, mask)) return false; }
	if (mask <= 0 || mask >= ((W)1 << 61)) return false;
	W h = 1;
	while (h * 2 <= mask) h *= 2;
	if (high) *high = h;
	if (var) { if (!x || x->type != ExprType::VAR || !(x->sty && x->sty->k == TK::Int)) return false; *var = static_cast<VarExpr *>(x)->name; }
	return true;
}

struct Env {
	std::map<std::string, Iv> v, len;
	std::map<std::string, std::string> below; // loop variable -> list: 0 <= v < length(list)
	bool dead = false;
};

class Analysis {
public:
	Analysis(Facts &f, const Hooks &h) : F(f), H(h) {}
	std::string selfName;
	const std::set<const void *> *assume = nullptr; // D226: IndexExpr nodes whose value the emitter checks at run time to lie in [0, 2**31 - 1] (a versioned copy of a loop)
	const FuncStmt *selfDecl = nullptr;
	const Entry *entry = nullptr;
	void run(const std::vector<ParamSpec> &params, const std::vector<Stmt *> &body, bool hasUserCall) {
		userCalls = hasUserCall;
		scan(body, params);
		recPick(params);
		Env e;
		for (const ParamSpec &p : params) {
			if (p.isVariadic || p.isKwargs || p.mode == CopyMode::REF || !p.sty) continue;
			if (p.sty->k == TK::Int && !bad.count(p.name)) e.v[p.name] = Iv();
			if (p.sty->k == TK::List && trusted(p.name)) e.len[p.name] = mk(0, MAXLEN);
		}
		if (entry) for (auto &kv : entry->params) { auto it = e.v.find(kv.first); if (it != e.v.end()) it->second = kv.second; }
		record = true;
		block(body, e);
		if (recParam >= 0 && !recBad && recSeen) { F.recOk = true; F.recParam = recParam; F.recLo = (long long)recLo; }
	}

private:
	Facts &F;
	const Hooks &H;
	std::set<std::string> bad;          // names that are never tracked
	std::set<std::string> unstableList; // names used in a way that could change a list's length (or alias it)
	std::set<std::string> counters;     // C2
	std::set<std::string> localLists;   // list names declared exactly once in the function (a `let` or a parameter): no global of that name is meant
	std::set<std::string> localStrs;    // the same for texts
	std::map<std::string, Iv> consts;   // names set once to a constant and never changed
	std::set<std::string> own;          // every name the function declares: none of them means a global
	const Table *tableOf(Expr *e) const { return H.table && e && e->type == ExprType::VAR && !own.count(static_cast<VarExpr *>(e)->name) ? H.table(static_cast<VarExpr *>(e)->name) : nullptr; }
	bool userCalls = false;
	bool record = false;
	// B4 bookkeeping
	std::vector<std::vector<bool>> recShapes; // per self call: which parameter positions hold `p - k`, k a literal >= 1
	bool recBad = false, recSeen = false;
	int recParam = -1;
	std::set<std::string> assignedNames;      // every name an assignment or `++` can change
	W recLo = MAXI;
	int loopDepth = 0;
	// trip counts (accumulators): a variable that a counted loop only ever bumps (`v += e`) stays within entry + trips * (what one turn can add)
	struct Bump { std::string var; W neg = 0, pos = 0; bool init = false; };
	struct Coll { size_t depth; std::map<const void *, Bump> m; };
	std::vector<W> mults;     // the trip bound of each active loop, outermost first (INF: not counted)
	std::vector<Coll *> colls; // the loops whose turns are being summed right now
	static W mulSat(W a, W b) { if (a == 0 || b == 0) return 0; if (a >= INF || b >= INF) return INF; W r = a * b; return r >= INF ? INF : r; }
	void noteBump(const void *key, const std::string &var, W lo, W hi) { // one execution of `var += [lo, hi]`
		for (Coll *c : colls) {
			W mult = 1;
			for (size_t i = c->depth; i < mults.size(); i++) mult = mulSat(mult, mults[i]);
			Bump &b = c->m[key];
			W neg = lo < 0 ? lo : 0, pos = hi > 0 ? hi : 0;
			W n = neg == 0 ? 0 : (mult >= INF ? -INF : -mulSat(-neg, mult)), p = mulSat(pos, mult);
			if (!b.init) { b.var = var; b.neg = n; b.pos = p; b.init = true; }
			else { if (n < b.neg) b.neg = n; if (p > b.pos) b.pos = p; }
		}
	}
	// the only changes of v in the statements are `v += e`, `v -= e`, `v++`, `v--`
	static bool bumpOnlyIn(const std::vector<Stmt *> &body, const std::string &v) {
		bool ok = true;
		sw::visitStmts(body, [&](Stmt *s) {
			switch (s->type) {
			case StmtType::ASSIGN: { auto *a = static_cast<AssignStmt *>(s); if (a->target->type == ExprType::VAR && static_cast<VarExpr *>(a->target)->name == v && a->op != TokenType::PLUS_EQ && a->op != TokenType::MINUS_EQ) ok = false; break; }
			case StmtType::LET: if (static_cast<LetStmt *>(s)->name == v) ok = false; break;
			case StmtType::MULTI_LET: for (auto &n : static_cast<MultiLetStmt *>(s)->names) if (n == v) ok = false; break;
			case StmtType::MULTI_ASSIGN: for (Expr *t : static_cast<MultiAssignStmt *>(s)->targets) if (t->type == ExprType::VAR && static_cast<VarExpr *>(t)->name == v) ok = false; break;
			case StmtType::FOR_EACH: for (auto &n : static_cast<ForEachStmt *>(s)->loopVars) if (n == v) ok = false; break;
			case StmtType::TRY: for (auto &c : static_cast<TryStmt *>(s)->catches) if (c.binding == v) ok = false; break;
			default: break;
			}
		}, [](Expr *) {});
		return ok;
	}
	// after the fixpoint of a counted loop (at most T turns): bump-only variables get entry + T * (what a turn can add)
	void tripRefine(Env &pre, const Env &entry, const std::vector<Stmt *> &body, W T, const std::function<Env(const Env &)> &pass, const std::set<std::string> &m) {
		if (T >= INF) return;
		std::vector<std::string> vars;
		for (auto &n : m) if (pre.v.count(n) && entry.v.count(n) && !bad.count(n) && bumpOnlyIn(body, n)) vars.push_back(n);
		if (vars.empty()) return;
		Coll c;
		c.depth = mults.size();
		colls.push_back(&c);
		bool rec = record; record = false;
		pass(pre);
		record = rec;
		colls.pop_back();
		for (auto &n : vars) {
			W neg = 0, pos = 0;
			for (auto &kv : c.m) if (kv.second.var == n) { neg += kv.second.neg; pos += kv.second.pos; if (neg < -INF) neg = -INF; if (pos > INF) pos = INF; }
			Iv en = entry.v.find(n)->second;
			Iv d;
			d.lo = neg <= -INF ? MINI : en.lo + (neg == 0 ? 0 : -mulSat(T, -neg));
			d.hi = pos >= INF ? MAXI : en.hi + mulSat(T, pos);
			pre.v[n] = meet(pre.v[n], clip(d));
		}
	}
	struct Ctx { std::vector<Env> breaks, conts; bool isSwitch = false; };
	std::vector<Ctx> ctxs;

	bool stable(const std::string &n) const { return !unstableList.count(n) && !bad.count(n); }
	bool trusted(const std::string &n) const { return stable(n) && localLists.count(n) > 0; } // a list nothing can resize behind this function's back
	bool trustedStr(const std::string &n) const { return stable(n) && localStrs.count(n) > 0; } // a text nothing can change behind this function's back
	static bool isIntT(const SType *t) { return t && t->k == TK::Int; }
	static bool isCallNamed(Expr *e, const char *n) { return e && e->type == ExprType::CALL && !static_cast<CallExpr *>(e)->callee && static_cast<CallExpr *>(e)->name == n; }
	static bool isReadOnlyBuiltin(Expr *e) { // built-in functions that only read a list they are given
		if (!e || e->type != ExprType::CALL || static_cast<CallExpr *>(e)->callee || !e->res || e->res->kind != Resolved::Builtin) return false;
		const std::string &n = static_cast<CallExpr *>(e)->name;
		return isPrintFn(n) || n == "str" || n == "sum" || n == "min" || n == "max";
	}
	static bool isLen(Expr *e) { return (isCallNamed(e, "length") || isCallNamed(e, "len")) && static_cast<CallExpr *>(e)->args.size() == 1; }

	// the interval of an expression that reads no variable but constants (literals, `% c`)
	bool cx(Expr *e, Iv &out) const {
		if (!e) return false;
		if (e->type == ExprType::NUMBER) {
			auto *n = static_cast<NumberExpr *>(e);
			if (n->isFloat || n->fw || !isIntT(e->sty) || n->raw.empty()) return false;
			errno = 0;
			char *end = nullptr;
			long long v = strtoll(n->raw.c_str(), &end, 0);
			if (errno || (end && *end)) return false;
			out = mk(v, v);
			return true;
		}
		if (e->type == ExprType::VAR) {
			auto it = consts.find(static_cast<VarExpr *>(e)->name);
			if (it == consts.end()) return false;
			out = it->second;
			return true;
		}
		if (e->type != ExprType::BINARY) return false;
		auto *b = static_cast<BinExpr *>(e);
		if (!b->left || b->bar || !isIntT(b->sty)) return false;
		Iv l, r;
		if (b->unary) { if (b->op != TokenType::MINUS || !cx(b->right, r)) return false; out = mk(-r.hi, -r.lo); return fits(out); }
		if (b->op == TokenType::MOD) { // floor `%` by a positive constant: 0 .. c-1 whatever the dividend
			if (!cx(b->right, r) || r.lo <= 0) return false;
			out = mk(0, r.hi - 1);
			return true;
		}
		if (!cx(b->left, l) || !cx(b->right, r)) return false;
		switch (b->op) {
		case TokenType::PLUS: out = mk(l.lo + r.lo, l.hi + r.hi); break;
		case TokenType::MINUS: out = mk(l.lo - r.hi, l.hi - r.lo); break;
		case TokenType::STAR: { W c[4] = {l.lo * r.lo, l.lo * r.hi, l.hi * r.lo, l.hi * r.hi}; out = mk(c[0], c[0]); for (W x : c) { if (x < out.lo) out.lo = x; if (x > out.hi) out.hi = x; } break; }
		default: return false;
		}
		return fits(out);
	}

	// ------------------------------------------------------------------ prepass
	struct Mod { bool reset; Expr *e; bool bump; };
	// a range loop: a..b / range(n) / range(a, b) / range(a, b, step)
	static bool rangeOf(Expr *c, Expr **a, Expr **b, Expr **step, bool *incl) {
		if (!c) return false;
		if (c->type == ExprType::RANGE) {
			auto *r = static_cast<RangeExpr *>(c);
			if (!r->start || !r->end || !r->startInclusive) return false;
			if (a) { *a = r->start; *b = r->end; *step = r->step; *incl = r->endInclusive; }
			return true;
		}
		if (isCallNamed(c, "range")) {
			auto *k = static_cast<CallExpr *>(c);
			if (k->args.empty() || k->args.size() > 3) return false;
			if (a) {
				*incl = false;
				*step = k->args.size() == 3 ? k->args[2] : nullptr;
				if (k->args.size() == 1) { *a = nullptr; *b = k->args[0]; } else { *a = k->args[0]; *b = k->args[1]; } // nullptr: starts at 0
			}
			return true;
		}
		return false;
	}
	static bool leaves(const std::vector<Stmt *> &b) { // every way through b ends in break, continue, return or throw
		if (b.empty() || !b.back()) return false;
		Stmt *s = b.back();
		if (s->type == StmtType::BREAK || s->type == StmtType::CONTINUE || s->type == StmtType::RETURN || s->type == StmtType::THROW) return true;
		if (s->type != StmtType::IF) return false;
		auto *i = static_cast<IfStmt *>(s);
		for (auto &el : i->elifs) if (!leaves(el.second)) return false;
		return leaves(i->body) && leaves(i->elseBody);
	}
	static bool overInts(const ForEachStmt *f) { // `for d in xs`, `for d in [a, b]`: an int of a list
		Expr *c = f->collections[0];
		return c && (c->type == ExprType::VAR || c->type == ExprType::LIST) && c->sty && c->sty->k == TK::List && f->varStys.size() == 1 && isIntT(f->varStys[0]) && !(f->isRef.size() == 1 && f->isRef[0]);
	}
	bool isSelf(Expr *e) const { return !selfName.empty() && e->type == ExprType::CALL && !static_cast<CallExpr *>(e)->callee && static_cast<CallExpr *>(e)->name == selfName && e->res && e->res->kind == Resolved::UserFunction && e->res->decl == selfDecl; }
	void selfShape(CallExpr *c, const std::vector<ParamSpec> &params) {
		if (c->args.size() != params.size()) { recBad = true; return; }
		std::vector<bool> shape(params.size(), false);
		for (size_t i = 0; i < c->args.size(); i++) {
			Expr *a = c->args[i];
			if (a->type == ExprType::SPREAD || (a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON)) { recBad = true; return; }
			if (a->type != ExprType::BINARY) continue;
			auto *b = static_cast<BinExpr *>(a);
			Iv k;
			if (b->left && !b->unary && b->op == TokenType::MINUS && b->left->type == ExprType::VAR && static_cast<VarExpr *>(b->left)->name == params[i].name && cx(b->right, k) && k.lo >= 1) shape[i] = true;
		}
		recShapes.push_back(shape);
	}
	void recPick(const std::vector<ParamSpec> &params) {
		if (selfName.empty() || recBad || recShapes.empty()) return;
		for (size_t i = 0; i < params.size(); i++) {
			bool all = true;
			for (auto &sh : recShapes) if (!sh[i]) all = false;
			const ParamSpec &p = params[i];
			if (all && isIntT(p.sty) && p.mode != CopyMode::REF && !p.isVariadic && !p.isKwargs && !bad.count(p.name) && !assignedNames.count(p.name)) { recParam = (int)i; return; }
		}
	}
	void scan(const std::vector<Stmt *> &body, const std::vector<ParamSpec> &params) {
		std::map<std::string, int> decls, listDecls, strDecls;
		std::map<std::string, std::vector<Mod>> mods;
		std::set<std::string> otherMod;
		for (const ParamSpec &p : params) { own.insert(p.name); if (p.mode == CopyMode::REF || p.isVariadic || p.isKwargs) { bad.insert(p.name); unstableList.insert(p.name); } }
		auto killName = [&](const std::string &n) { bad.insert(n); unstableList.insert(n); };
		auto markIn = [&](Expr *x) { sw::visit(x, [&](Expr *y) { if (y->type == ExprType::VAR) killName(static_cast<VarExpr *>(y)->name); }); };
		auto nested = [&](const std::vector<Stmt *> &b) { // every name a nested function or lambda mentions or declares
			sw::visitStmts(b, [&](Stmt *s) {
				if (s->type == StmtType::LET) killName(static_cast<LetStmt *>(s)->name);
				if (s->type == StmtType::ASSIGN) markIn(static_cast<AssignStmt *>(s)->target);
			}, [&](Expr *y) { if (y->type == ExprType::VAR) killName(static_cast<VarExpr *>(y)->name); });
		};
		std::function<void(Expr *, Expr *)> expr = [&](Expr *e, Expr *parent) {
			if (!e) return;
			switch (e->type) {
			case ExprType::VAR: {
				bool ok = parent && ((parent->type == ExprType::INDEX && static_cast<IndexExpr *>(parent)->base == e && static_cast<IndexExpr *>(parent)->index->type != ExprType::SLICE && static_cast<IndexExpr *>(parent)->index->type != ExprType::RANGE) || isLen(parent) || parent->type == ExprType::FSTRING || isReadOnlyBuiltin(parent));
				if (!ok) unstableList.insert(static_cast<VarExpr *>(e)->name);
				return;
			}
			case ExprType::OWNERSHIP: markIn(static_cast<OwnershipExpr *>(e)->expr); return;
			case ExprType::LAMBDA: {
				auto *l = static_cast<LambdaExpr *>(e);
				for (auto &c : l->captures) killName(c.name);
				for (auto &p : l->params) killName(p.name);
				nested(l->body);
				return;
			}
			case ExprType::INC_DEC: markIn(static_cast<IncDecExpr *>(e)->expr); return;
			case ExprType::COMPREHENSION: sw::visit(e, [&](Expr *y) { if (isSelf(y)) recBad = true; }); break;
			case ExprType::CALL: case ExprType::METHOD_CALL: {
				if (e->type == ExprType::CALL && isSelf(e)) selfShape(static_cast<CallExpr *>(e), params);
				const std::vector<Expr *> &args = e->type == ExprType::CALL ? static_cast<CallExpr *>(e)->args : static_cast<MethodCallExpr *>(e)->args;
				std::string nm = e->type == ExprType::CALL ? static_cast<CallExpr *>(e)->name : static_cast<MethodCallExpr *>(e)->method;
				bool known = e->res && (e->res->kind == Resolved::Builtin || e->res->kind == Resolved::BuiltinMethod || e->res->kind == Resolved::ModuleFunction || e->res->kind == Resolved::EnumMember);
				if (!known)
					for (size_t i = 0; i < args.size(); i++)
						if (args[i] && args[i]->type == ExprType::VAR && (!H.refParam || H.refParam(nm, i) || !e->res || !e->res->decl)) killName(static_cast<VarExpr *>(args[i])->name);
				break;
			}
			default: break;
			}
			sw::kids(e, [&](Expr *k) { expr(k, e); });
		};
		auto addMod = [&](Expr *target, bool reset, Expr *val, bool bump) {
			if (target && target->type == ExprType::VAR) mods[static_cast<VarExpr *>(target)->name].push_back(Mod{reset, val, bump});
		};
		// a `let` in an inner block that hides a variable of a block around it: two variables under one name, and a `break` or an assignment in front of the `let` would mix them up
		std::vector<std::set<std::string>> open(1);
		for (const ParamSpec &p : params) open[0].insert(p.name);
		std::function<void(const std::vector<Stmt *> &)> stmts = [&](const std::vector<Stmt *> &ss) {
			struct Scope { std::vector<std::set<std::string>> &o; Scope(std::vector<std::set<std::string>> &x) : o(x) { o.emplace_back(); } ~Scope() { o.pop_back(); } } scope(open);
			for (Stmt *s : ss) {
				if (!s) continue;
				switch (s->type) {
				case StmtType::LET: {
					auto *l = static_cast<LetStmt *>(s);
					if (l->value && l->value->type == ExprType::OWNERSHIP) killName(l->name);
					decls[l->name]++;
					own.insert(l->name);
					for (size_t i = 0; i + 1 < open.size(); i++) if (open[i].count(l->name)) bad.insert(l->name);
					open.back().insert(l->name);
					if (l->sty && l->sty->k == TK::List) listDecls[l->name]++;
					if (l->sty && l->sty->k == TK::Str) strDecls[l->name]++;
					if (isIntT(l->sty)) mods[l->name].push_back(Mod{true, l->value, false});
					else otherMod.insert(l->name);
					expr(l->value, nullptr);
					break;
				}
				case StmtType::MULTI_LET: { auto *m = static_cast<MultiLetStmt *>(s); for (auto &n : m->names) { killName(n); own.insert(n); } for (Expr *v : m->values) expr(v, nullptr); break; }
				case StmtType::MULTI_ASSIGN: { auto *m = static_cast<MultiAssignStmt *>(s); for (Expr *t : m->targets) markIn(t); for (Expr *v : m->values) expr(v, nullptr); break; }
				case StmtType::ASSIGN: {
					auto *a = static_cast<AssignStmt *>(s);
					if (a->target->type == ExprType::VAR) {
						const std::string &n = static_cast<VarExpr *>(a->target)->name;
						unstableList.insert(n);
						assignedNames.insert(n);
						if (a->op == TokenType::ASSIGN) {
							bool bump = false;
							if (a->value->type == ExprType::BINARY) { // `v = v + e` / `v = v - e`
								auto *b = static_cast<BinExpr *>(a->value);
								if (b->left && !b->unary && (b->op == TokenType::PLUS || b->op == TokenType::MINUS) && b->left->type == ExprType::VAR && static_cast<VarExpr *>(b->left)->name == n) { addMod(a->target, false, b->right, true); bump = true; }
							}
							if (!bump) addMod(a->target, true, a->value, false);
						} else if (a->op == TokenType::PLUS_EQ || a->op == TokenType::MINUS_EQ) addMod(a->target, false, a->value, true);
						else otherMod.insert(n);
					}
					expr(a->target, nullptr);
					expr(a->value, nullptr);
					break;
				}
				case StmtType::EXPR: {
					Expr *x = static_cast<ExprStmt *>(s)->expr;
					if (x && x->type == ExprType::INC_DEC && static_cast<IncDecExpr *>(x)->expr->type == ExprType::VAR) assignedNames.insert(static_cast<VarExpr *>(static_cast<IncDecExpr *>(x)->expr)->name);
					if (x && x->type == ExprType::INC_DEC) { addMod(static_cast<IncDecExpr *>(x)->expr, false, nullptr, true); expr(static_cast<IncDecExpr *>(x)->expr, x); }
					else expr(x, nullptr);
					break;
				}
				case StmtType::RETURN: expr(static_cast<ReturnStmt *>(s)->value, nullptr); break;
				case StmtType::DELETE: markIn(static_cast<DeleteStmt *>(s)->target); break;
				case StmtType::FUNC: { auto *f = static_cast<FuncStmt *>(s); killName(f->name); own.insert(f->name); for (auto &c : f->captures) killName(c.name); for (auto &p : f->params) killName(p.name); nested(f->body); break; }
				case StmtType::IF: { auto *i = static_cast<IfStmt *>(s); expr(i->condition, nullptr); stmts(i->body); for (auto &el : i->elifs) { expr(el.first, nullptr); stmts(el.second); } stmts(i->elseBody); break; }
				case StmtType::WHILE: expr(static_cast<WhileStmt *>(s)->condition, nullptr); stmts(static_cast<WhileStmt *>(s)->body); break;
				case StmtType::DO_WHILE: expr(static_cast<DoWhileStmt *>(s)->condition, nullptr); stmts(static_cast<DoWhileStmt *>(s)->body); break;
				case StmtType::FOR: { auto *f = static_cast<ForStmt *>(s); stmts(f->inits); expr(f->condition, nullptr); stmts(f->steps); stmts(f->body); break; }
				case StmtType::FOR_EACH: {
					auto *f = static_cast<ForEachStmt *>(s);
					const bool range = f->collections.size() == 1 && f->loopVars.size() == 1 && (rangeOf(f->collections[0], nullptr, nullptr, nullptr, nullptr) || overInts(f)); // (one variable of its own per turn)
					for (size_t i = 0; i < f->loopVars.size(); i++) {
						otherMod.insert(f->loopVars[i]);
						own.insert(f->loopVars[i]);
						if ((i < f->isRef.size() && f->isRef[i]) || !range) killName(f->loopVars[i]);
					}
					for (Expr *c : f->collections) { if (!(c && c->type == ExprType::VAR)) expr(c, nullptr); } // iterating a list does not change it
					if (range) { // a loop variable the body assigns (or skips past) is not an interval of the range or list
						const std::string &lv = f->loopVars[0];
						sw::visitStmts(f->body, [&](Stmt *b) {
							if (b->type == StmtType::SKIP && !sw::plainSkip(b)) killName(lv);
							if (b->type == StmtType::ASSIGN && static_cast<AssignStmt *>(b)->target->type == ExprType::VAR && static_cast<VarExpr *>(static_cast<AssignStmt *>(b)->target)->name == lv) killName(lv);
						}, [](Expr *) {});
					}
					stmts(f->body);
					break;
				}
				case StmtType::TRY: {
					auto *t = static_cast<TryStmt *>(s);
					stmts(t->tryBlock);
					for (auto &c : t->catches) { if (!c.binding.empty()) { killName(c.binding); own.insert(c.binding); } stmts(c.body); }
					stmts(t->elseBlock); stmts(t->finallyBlock);
					break;
				}
				case StmtType::SWITCH: { auto *w = static_cast<SwitchStmt *>(s); expr(w->target, nullptr); for (auto &c : w->cases) { expr(c.value, nullptr); stmts(c.body); } stmts(w->defaultBody); break; }
				case StmtType::THROW: expr(static_cast<ThrowStmt *>(s)->message, nullptr); break;
				case StmtType::ASSERT: expr(static_cast<AssertStmt *>(s)->condition, nullptr); expr(static_cast<AssertStmt *>(s)->message, nullptr); break;
				default: break;
				}
			}
		};
		stmts(body);
		auto isParam = [&](const std::string &n) { for (const ParamSpec &p : params) if (p.name == n) return true; return false; };
		// names stand for variables here. A `let` in an inner block and a global of the same name are two variables under one name: nothing is known about either
		if (H.isGlobal) for (auto &kv : decls) if (H.isGlobal(kv.first)) { bad.insert(kv.first); listDecls.erase(kv.first); strDecls.erase(kv.first); }
		for (auto &kv : listDecls) if (kv.second == 1 && decls[kv.first] == 1 && !isParam(kv.first)) localLists.insert(kv.first);
		for (const ParamSpec &p : params) if (p.sty && p.sty->k == TK::List && !decls.count(p.name) && !userCalls) localLists.insert(p.name);
		for (auto &kv : strDecls) if (kv.second == 1 && decls[kv.first] == 1 && !isParam(kv.first)) localStrs.insert(kv.first);
		for (const ParamSpec &p : params) if (p.sty && p.sty->k == TK::Str && !decls.count(p.name) && !userCalls) localStrs.insert(p.name);
		for (auto &kv : mods) { // constants: declared once, never changed, initialised by a constant
			const std::string &n = kv.first;
			if (bad.count(n) || otherMod.count(n) || decls[n] != 1 || kv.second.size() != 1 || !kv.second[0].reset || isParam(n)) continue;
			Iv r;
			if (cx(kv.second[0].e, r)) consts[n] = r;
		}
		for (auto &kv : mods) { // counters (C2): every change is a small constant bump or a reset to a small constant
			const std::string &n = kv.first;
			if (bad.count(n) || otherMod.count(n) || isParam(n)) continue;
			bool ok = true, anyBump = false;
			for (const Mod &m : kv.second) {
				Iv r;
				if (m.bump) {
					anyBump = true;
					if (m.e && (!cx(m.e, r) || r.lo < -8 || r.hi > 8)) ok = false;
				} else if (m.reset) {
					if (!cx(m.e, r) || r.lo < -((W)1 << 32) || r.hi > ((W)1 << 32)) ok = false;
				} else ok = false;
			}
			if (ok && anyBump) counters.insert(n);
		}
	}

	// ------------------------------------------------------------------ expressions
	static Iv binop(TokenType op, const Iv &a, const Iv &b, bool &safe, bool &nn) {
		safe = false; nn = false;
		switch (op) {
		case TokenType::PLUS: { Iv r = mk(a.lo + b.lo, a.hi + b.hi); safe = fits(r); return clip(r); }
		case TokenType::MINUS: { Iv r = mk(a.lo - b.hi, a.hi - b.lo); safe = fits(r); return clip(r); }
		case TokenType::STAR: {
			W c[4] = {a.lo * b.lo, a.lo * b.hi, a.hi * b.lo, a.hi * b.hi};
			Iv r = mk(c[0], c[0]);
			for (W x : c) { if (x < r.lo) r.lo = x; if (x > r.hi) r.hi = x; }
			safe = fits(r);
			return clip(r);
		}
		case TokenType::MOD: {
			if (b.lo <= 0 && b.hi >= 0) return Iv();
			if (b.lo > 0) { nn = a.lo >= 0; Iv r = mk(0, b.hi - 1); if (a.lo >= 0 && a.hi < r.hi) r.hi = a.hi; return r; }
			return mk(b.lo + 1, 0);
		}
		case TokenType::FLOOR_DIV: {
			if (b.lo <= 0 && b.hi >= 0) return Iv();
			if (b.lo <= -1 && b.hi >= -1 && a.lo == MINI) return Iv();
			W c[4] = {fdivW(a.lo, b.lo), fdivW(a.lo, b.hi), fdivW(a.hi, b.lo), fdivW(a.hi, b.hi)};
			Iv r = mk(c[0], c[0]);
			for (W x : c) { if (x < r.lo) r.lo = x; if (x > r.hi) r.hi = x; }
			nn = a.lo >= 0 && b.lo > 0;
			return clip(r);
		}
		// bits: what is known about numbers that are not negative
		case TokenType::BITWISE_AND: return a.lo >= 0 && b.lo >= 0 ? mk(0, a.hi < b.hi ? a.hi : b.hi) : a.lo >= 0 ? mk(0, a.hi) : b.lo >= 0 ? mk(0, b.hi) : Iv();
		case TokenType::BITWISE_OR: case TokenType::BITWISE_XOR: {
			if (a.lo < 0 || b.lo < 0) return Iv();
			W top = 1;
			while (top <= a.hi || top <= b.hi) top *= 2;
			return mk(op == TokenType::BITWISE_OR ? (a.lo > b.lo ? a.lo : b.lo) : (W)0, top - 1);
		}
		case TokenType::BITWISE_SHR: {
			if (b.lo < 0) return Iv();
			if (b.hi > 62) return a.lo >= 0 ? mk(0, a.hi) : Iv();
			safe = true;
			const W s = (W)1 << (int)b.lo, t = (W)1 << (int)b.hi;
			return mk(a.lo >= 0 ? fdivW(a.lo, t) : fdivW(a.lo, s), a.hi >= 0 ? fdivW(a.hi, s) : fdivW(a.hi, t));
		}
		case TokenType::BITWISE_SHL: {
			if (a.lo < 0 || b.lo < 0 || b.hi > 62) return Iv();
			Iv r = mk(a.lo * ((W)1 << (int)b.lo), a.hi * ((W)1 << (int)b.hi));
			safe = fits(r);
			return clip(r);
		}
		default: return Iv();
		}
	}
	void note(const void *n, bool safe, bool nn) {
		if (!record) return;
		if (safe) F.safe.insert(n);
		if (nn) F.nonneg.insert(n);
	}
	Iv varIv(const Env &e, const std::string &n) const {
		auto it = e.v.find(n);
		if (it != e.v.end()) return it->second;
		auto c = consts.find(n);
		if (c != consts.end() && !bad.count(n)) return c->second;
		long long g;
		if (H.intConst && !own.count(n) && H.intConst(n, g)) return mk(g, g); // (a name the function declares itself is not the global)
		return Iv();
	}
	// an Enum (its members are ints): the value is one of the members, whatever the expression
	bool enumR(const SType *t, Iv &out) const {
		long long lo, hi;
		if (!t || t->k != TK::Enum || !H.enumRange || !H.enumRange(t->name, lo, hi)) return false;
		out = mk(lo, hi);
		return true;
	}
	bool intLike(const SType *t) const { Iv x; return isIntT(t) || enumR(t, x); }
	Iv resultIv(Expr *x) const {
		const Table *t = isIntT(x->sty) && x->res && H.result ? H.result(x->res) : nullptr;
		return t ? mk(t->lo, t->hi) : Iv();
	}
	// x was evaluated to its end: every variable it certainly used as an index of a list or text is a position in one (either sign). Not for the other operands of x itself: C++ leaves their order open
	void indexed(Expr *x, Env &e) {
		if (!x) return;
		if (x->type == ExprType::OWNERSHIP || x->type == ExprType::LAMBDA || x->type == ExprType::COMPREHENSION) return;
		if (x->type == ExprType::TERNARY) { indexed(static_cast<TernaryExpr *>(x)->condition, e); return; }
		if (x->type == ExprType::BINARY) {
			auto *b = static_cast<BinExpr *>(x);
			if (b->op == TokenType::AND || b->op == TokenType::OR) { indexed(b->left, e); return; }
		} else if (x->type == ExprType::INDEX) {
			auto *ix = static_cast<IndexExpr *>(x);
			if (ix->index->type == ExprType::VAR && isIntT(ix->index->sty) && ix->base->sty && (ix->base->sty->k == TK::List || ix->base->sty->k == TK::Str)) {
				const std::string &n = static_cast<VarExpr *>(ix->index)->name;
				auto it = e.v.find(n);
				if (it != e.v.end() && !bad.count(n)) { const Iv m = meet(it->second, mk(-MAXLEN, MAXLEN)); if (!m.empty()) it->second = m; }
			}
		}
		sw::kids(x, [&](Expr *k) { indexed(k, e); });
	}
	static bool fixedIv(const TypeP &t, Iv &r) { // the values of a fixed-width type narrower than 64 bits
		if (!t || t->k != TK::Fixed) return false;
		const std::string &n = t->name;
		const bool u = n.compare(0, 4, "uint") == 0;
		if (!u && n.compare(0, 3, "int") != 0) return false;
		const int bits = atoi(n.c_str() + (u ? 4 : 3));
		if (bits != 8 && bits != 16 && bits != 32) return false;
		r = u ? mk(0, ((W)1 << bits) - 1) : mk(-((W)1 << (bits - 1)), ((W)1 << (bits - 1)) - 1);
		return true;
	}
	Iv quietEv(Expr *x, Env &e) { // again, without noting anything
		const bool rec = record;
		record = false;
		const Iv r = ev(x, e);
		record = rec;
		return r;
	}
	Iv ev(Expr *x, Env &e) {
		const Iv r = ev1(x, e);
		Iv en;
		return x && enumR(x->sty, en) ? en : r;
	}
	Iv ev1(Expr *x, Env &e) {
		if (!x) return Iv();
		switch (x->type) {
		case ExprType::NUMBER: { Iv r; if (cx(x, r)) return r; return Iv(); }
		case ExprType::VAR: {
			const std::string &n = static_cast<VarExpr *>(x)->name;
			if (!isIntT(x->sty) || bad.count(n)) return Iv();
			return varIv(e, n);
		}
		case ExprType::BINARY: {
			auto *b = static_cast<BinExpr *>(x);
			if (!b->left) { ev(b->right, e); return Iv(); }
			if ((b->op == TokenType::AND || b->op == TokenType::OR) && !b->unary) { // the right side runs only when the left one held (or did not)
				ev(b->left, e);
				Env right = e;
				indexed(b->left, right);
				refine(right, b->left, b->op == TokenType::AND);
				if (!right.dead) ev(b->right, right);
				return Iv();
			}
			Iv l = ev(b->left, e), r = ev(b->right, e);
			if (b->unary) return b->op == TokenType::MINUS && isIntT(b->sty) && isIntT(b->right->sty) ? clip(mk(-r.hi, -r.lo)) : Iv(); // `-x`: the emitter keeps its own code for it
			if (b->bar || !isIntT(b->sty) || !intLike(b->left->sty) || !intLike(b->right->sty)) return Iv();
			bool safe, nn;
			Iv res = binop(b->op, l, r, safe, nn);
			if (b->op == TokenType::PLUS || b->op == TokenType::MINUS || b->op == TokenType::STAR || b->op == TokenType::MOD || b->op == TokenType::FLOOR_DIV || b->op == TokenType::BITWISE_SHL || b->op == TokenType::BITWISE_SHR) note(b, safe, nn);
			return res;
		}
		case ExprType::CALL: {
			auto *c = static_cast<CallExpr *>(x);
			for (Expr *a : c->args) if (!(a && a->type == ExprType::VAR)) ev(a, e);
			if (record && recParam >= 0 && isSelf(x)) {
				Iv p = varIv(e, static_cast<VarExpr *>(static_cast<BinExpr *>(c->args[recParam])->left)->name);
				recSeen = true;
				if (p.lo < -((W)1 << 62)) recBad = true; else if (p.lo < recLo) recLo = p.lo;
			}
			if (isLen(x)) {
				Expr *a = c->args[0];
				if (!a->sty || !(a->sty->k == TK::List || a->sty->k == TK::Str || a->sty->k == TK::Set || a->sty->k == TK::Dict || a->sty->k == TK::Tuple || a->sty->k == TK::Bytes)) return Iv(); // a class may define its own length
				if (const Table *t = tableOf(a)) return mk(t->n, t->n);
				if (a->type == ExprType::VAR) { auto it = e.len.find(static_cast<VarExpr *>(a)->name); if (it != e.len.end() && trusted(static_cast<VarExpr *>(a)->name) && (a->sty && (a->sty->k == TK::List))) return it->second; }
				return mk(0, MAXLEN);
			}
			if (!c->callee && x->res && x->res->kind == Resolved::Builtin && isIntT(x->sty) && c->args.size() == 1 && c->args[0] && c->args[0]->sty) { // `int(data[i])` of a bytes, `ord(c)`
				Iv r;
				if (c->name == "int" && fixedIv(c->args[0]->sty, r)) return r;
				if (c->name == "ord" && c->args[0]->sty->k == TK::Str) return mk(0, 0x10FFFF);
			}
			if (!c->callee && x->res && x->res->kind == Resolved::Builtin && isIntT(x->sty) && !c->args.empty() && std::all_of(c->args.begin(), c->args.end(), [](Expr *a) { return a && isIntT(a->sty); })) {
				auto of = [&](Expr *a) { return a->type == ExprType::VAR ? (bad.count(static_cast<VarExpr *>(a)->name) ? Iv() : varIv(e, static_cast<VarExpr *>(a)->name)) : quietEv(a, e); };
				if ((c->name == "min" || c->name == "max") && c->args.size() > 1) {
					Iv r = of(c->args[0]);
					for (size_t i = 1; i < c->args.size(); i++) {
						const Iv o = of(c->args[i]);
						if (c->name == "min") r = mk(r.lo < o.lo ? r.lo : o.lo, r.hi < o.hi ? r.hi : o.hi);
						else r = mk(r.lo > o.lo ? r.lo : o.lo, r.hi > o.hi ? r.hi : o.hi);
					}
					return r;
				}
				if (c->name == "abs" && c->args.size() == 1) {
					const Iv o = of(c->args[0]);
					note(x, o.lo > MINI, o.lo >= 0);
					return o.lo >= 0 ? o : o.hi <= 0 ? mk(-o.hi, -o.lo) : mk(0, -o.lo > o.hi ? -o.lo : o.hi); // (2**63 for the smallest int)
				}
			}
			return resultIv(x);
		}
		case ExprType::METHOD_CALL: sw::kids(x, [&](Expr *k) { ev(k, e); }); return resultIv(x);
		case ExprType::INDEX: {
			auto *ix = static_cast<IndexExpr *>(x);
			Iv i = ev(ix->index, e);
			if (const Table *t = isIntT(ix->index->sty) ? tableOf(ix->base) : nullptr) {
				if (record && i.lo >= 0 && i.hi < (W)t->n) F.inb.insert(ix);
				return t->ints ? mk(t->lo, t->hi) : Iv();
			}
			if (ix->base->type != ExprType::VAR) ev(ix->base, e);
			if (entry && record && ix->base->type == ExprType::GET && isIntT(ix->index->sty) && ix->index->type != ExprType::SLICE && ix->index->type != ExprType::RANGE) { // `self.cells[i]` with the length tested at the entry
				auto *g = static_cast<GetExpr *>(ix->base);
				auto fl = entry->fields.find(g->name);
				if (fl != entry->fields.end() && g->object->type == ExprType::VAR && static_cast<VarExpr *>(g->object)->name == "self" && i.lo >= 0 && i.hi < fl->second) { F.inb.insert(ix); long long &nd = F.need[g->name]; if ((long long)i.hi + 1 > nd) nd = (long long)i.hi + 1; }
			}
			if (ix->base->type == ExprType::VAR && ix->index->type != ExprType::SLICE && ix->index->type != ExprType::RANGE && ix->base->sty && ix->base->sty->k == TK::List && isIntT(ix->index->sty)) {
				const std::string &ln = static_cast<VarExpr *>(ix->base)->name;
				bool ok = false;
				if (trusted(ln) && i.lo >= 0) {
					auto it = e.len.find(ln);
					if (it != e.len.end() && i.hi < it->second.lo) ok = true;
					if (!ok && ix->index->type == ExprType::VAR) { auto b = e.below.find(static_cast<VarExpr *>(ix->index)->name); if (b != e.below.end() && b->second == ln) ok = true; }
				}
				if (ok && record) F.inb.insert(ix);
				if (!ok && record && trusted(ln) && ix->index->type == ExprType::VAR) F.cand[ix] = {ln, static_cast<VarExpr *>(ix->index)->name};
			}
			if (record && ix->base->type == ExprType::VAR && ix->index->type == ExprType::VAR && ix->base->sty && ix->base->sty->k == TK::Str && isIntT(ix->index->sty) && trustedStr(static_cast<VarExpr *>(ix->base)->name))
				F.cand[ix] = {static_cast<VarExpr *>(ix->base)->name, static_cast<VarExpr *>(ix->index)->name}; // `s[i]`: the loop in front checks the length once
			if (assume && assume->count(x)) return mk(0, ((W)1 << 31) - 1);
			return Iv();
		}
		case ExprType::TERNARY: {
			auto *t = static_cast<TernaryExpr *>(x);
			ev(t->condition, e);
			Env a = e, b = e;
			refine(a, t->condition, true); refine(b, t->condition, false);
			Iv p = ev(t->trueBranch, a), q = ev(t->falseBranch, b);
			return isIntT(x->sty) ? hull(p, q) : Iv();
		}
		case ExprType::OWNERSHIP: case ExprType::LAMBDA: case ExprType::COMPREHENSION: return Iv(); // their own scopes: left alone
		default: break;
		}
		sw::kids(x, [&](Expr *k) { ev(k, e); });
		return Iv();
	}

	// ------------------------------------------------------------------ refinement by a condition
	void constrainVar(Env &e, Expr *vexp, TokenType op, const Iv &o) {
		if (!vexp || vexp->type != ExprType::VAR || !isIntT(vexp->sty)) return;
		const std::string &n = static_cast<VarExpr *>(vexp)->name;
		if (bad.count(n)) return;
		Iv r = varIv(e, n);
		switch (op) {
		case TokenType::LT: if (o.hi - 1 < r.hi) r.hi = o.hi - 1; break;
		case TokenType::LTE: if (o.hi < r.hi) r.hi = o.hi; break;
		case TokenType::GT: if (o.lo + 1 > r.lo) r.lo = o.lo + 1; break;
		case TokenType::GTE: if (o.lo > r.lo) r.lo = o.lo; break;
		default: return;
		}
		if (!r.empty()) e.v[n] = r;
	}
	static TokenType flip(TokenType op) {
		switch (op) { case TokenType::LT: return TokenType::GT; case TokenType::LTE: return TokenType::GTE; case TokenType::GT: return TokenType::LT; case TokenType::GTE: return TokenType::LTE; default: return op; }
	}
	static bool negate(TokenType op, TokenType &out) {
		switch (op) { case TokenType::LT: out = TokenType::GTE; return true; case TokenType::LTE: out = TokenType::GT; return true; case TokenType::GT: out = TokenType::LTE; return true; case TokenType::GTE: out = TokenType::LT; return true; default: return false; }
	}
	void maskedZero(Env &e, Expr *m, Expr *zero) {
		std::string n;
		W h = 0;
		if (!maskTest(m, zero, &n, &h) || bad.count(n)) return;
		Iv r = varIv(e, n);
		if (r.lo >= -h && r.hi <= 2 * h - 1) { r = meet(r, mk(0, h - 1)); e.v[n] = r; }
	}
	void refine(Env &e, Expr *c, bool pos) {
		if (!c || e.dead || c->type != ExprType::BINARY) return;
		auto *b = static_cast<BinExpr *>(c);
		if (!b->left) { if (b->op == TokenType::NOT) refine(e, b->right, !pos); return; }
		if (b->op == TokenType::AND && pos) { refine(e, b->left, true); refine(e, b->right, true); return; }
		if (b->op == TokenType::OR && !pos) { refine(e, b->left, false); refine(e, b->right, false); return; }
		if ((b->op == TokenType::STRICT_EQ && pos) || (b->op == TokenType::STRICT_NEQ && !pos)) { maskedZero(e, b->left, b->right); maskedZero(e, b->right, b->left); return; }
		TokenType op = b->op;
		if (op != TokenType::LT && op != TokenType::LTE && op != TokenType::GT && op != TokenType::GTE) return;
		if (!pos && !negate(op, op)) return;
		if (!isIntT(b->left->sty) || !isIntT(b->right->sty)) return;
		Env tmp = e;
		bool rec = record; record = false;
		Iv l = ev(b->left, tmp), r = ev(b->right, tmp);
		record = rec;
		constrainVar(e, b->left, op, r);
		constrainVar(e, b->right, flip(op), l);
		auto sq = [&](Expr *s, TokenType o, const Iv &lim) { // v * v <= c
			if (!s || s->type != ExprType::BINARY) return;
			auto *m = static_cast<BinExpr *>(s);
			if (!m->left || m->unary || m->op != TokenType::STAR || m->left->type != ExprType::VAR || m->right->type != ExprType::VAR) return;
			const std::string &n = static_cast<VarExpr *>(m->left)->name;
			if (n != static_cast<VarExpr *>(m->right)->name || bad.count(n) || !isIntT(m->left->sty)) return;
			if (o != TokenType::LT && o != TokenType::LTE) return;
			W hi = o == TokenType::LT ? lim.hi - 1 : lim.hi;
			if (hi < 0) return;
			W s0 = isqrt(hi);
			Iv nv = varIv(e, n);
			if (s0 < nv.hi) nv.hi = s0;
			if (-s0 > nv.lo) nv.lo = -s0;
			if (!nv.empty()) e.v[n] = nv;
		};
		sq(b->left, op, r);
		sq(b->right, flip(op), l);
		auto lt = [&](Expr *v, Expr *other, TokenType o) { // i < length(xs)
			if (o != TokenType::LT || !v || v->type != ExprType::VAR || !isLen(other)) return;
			Expr *a = static_cast<CallExpr *>(other)->args[0];
			if (a->type != ExprType::VAR) return;
			const std::string &ln = static_cast<VarExpr *>(a)->name, &vn = static_cast<VarExpr *>(v)->name;
			if (trusted(ln) && !bad.count(vn)) e.below[vn] = ln;
		};
		lt(b->left, b->right, op);
		lt(b->right, b->left, flip(op));
	}

	// ------------------------------------------------------------------ environments
	static Env joinE(const Env &a, const Env &b) {
		if (a.dead) return b;
		if (b.dead) return a;
		Env r;
		for (auto &kv : a.v) { auto it = b.v.find(kv.first); if (it != b.v.end()) r.v[kv.first] = hull(kv.second, it->second); }
		for (auto &kv : a.len) { auto it = b.len.find(kv.first); if (it != b.len.end()) r.len[kv.first] = hull(kv.second, it->second); }
		for (auto &kv : a.below) { auto it = b.below.find(kv.first); if (it != b.below.end() && it->second == kv.second) r.below[kv.first] = kv.second; }
		return r;
	}
	static bool leq(const Env &a, const Env &b) { // every fact of b holds in a
		if (a.dead) return true;
		if (b.dead) return false;
		for (auto &kv : b.v) { auto it = a.v.find(kv.first); if (it == a.v.end() || !within(it->second, kv.second)) return false; }
		for (auto &kv : b.len) { auto it = a.len.find(kv.first); if (it == a.len.end() || !within(it->second, kv.second)) return false; }
		for (auto &kv : b.below) { auto it = a.below.find(kv.first); if (it == a.below.end() || it->second != kv.second) return false; }
		return true;
	}
	Env widenE(const Env &old, const Env &nw) {
		if (old.dead) return nw;
		if (nw.dead) return old;
		Env r = joinE(old, nw);
		for (auto &kv : r.v) {
			auto o = old.v.find(kv.first);
			if (o == old.v.end()) continue;
			bool cnt = counters.count(kv.first) > 0;
			if (kv.second.lo < o->second.lo) kv.second.lo = cnt ? -CNT : MINI;
			if (kv.second.hi > o->second.hi) kv.second.hi = cnt ? CNT : MAXI;
		}
		return r;
	}
	void modified(const std::vector<Stmt *> &b, std::set<std::string> &out) { // names a statement list can change
		sw::visitStmts(b, [&](Stmt *s) {
			if (s->type == StmtType::ASSIGN) { Expr *t = static_cast<AssignStmt *>(s)->target; if (t->type == ExprType::VAR) out.insert(static_cast<VarExpr *>(t)->name); }
			else if (s->type == StmtType::LET) out.insert(static_cast<LetStmt *>(s)->name);
			else if (s->type == StmtType::MULTI_LET) for (auto &n : static_cast<MultiLetStmt *>(s)->names) out.insert(n);
			else if (s->type == StmtType::MULTI_ASSIGN) { for (Expr *t : static_cast<MultiAssignStmt *>(s)->targets) if (t->type == ExprType::VAR) out.insert(static_cast<VarExpr *>(t)->name); }
			else if (s->type == StmtType::FOR_EACH) for (auto &n : static_cast<ForEachStmt *>(s)->loopVars) out.insert(n);
			else if (s->type == StmtType::TRY) for (auto &c : static_cast<TryStmt *>(s)->catches) out.insert(c.binding);
			else if (s->type == StmtType::EXPR) { Expr *x = static_cast<ExprStmt *>(s)->expr; if (x && x->type == ExprType::INC_DEC && static_cast<IncDecExpr *>(x)->expr->type == ExprType::VAR) out.insert(static_cast<VarExpr *>(static_cast<IncDecExpr *>(x)->expr)->name); }
		}, [](Expr *) {});
	}
	void topify(Env &e, const std::set<std::string> &names) {
		for (auto &n : names) {
			auto it = e.v.find(n);
			if (it != e.v.end()) it->second = counters.count(n) ? mk(-CNT, CNT) : Iv();
			e.below.erase(n);
		}
	}

	// ------------------------------------------------------------------ statements
	void block(const std::vector<Stmt *> &ss, Env &e) {
		std::map<std::string, std::pair<bool, Iv>> savedV, savedL;
		for (Stmt *s : ss)
			if (s && s->type == StmtType::LET) {
				const std::string &n = static_cast<LetStmt *>(s)->name;
				if (savedV.count(n)) continue;
				auto it = e.v.find(n); savedV[n] = {it != e.v.end(), it != e.v.end() ? it->second : Iv()};
				auto jt = e.len.find(n); savedL[n] = {jt != e.len.end(), jt != e.len.end() ? jt->second : Iv()};
			}
		for (Stmt *s : ss) { if (e.dead) break; stmt(s, e); }
		for (auto &kv : savedV) { if (kv.second.first) e.v[kv.first] = kv.second.second; else e.v.erase(kv.first); e.below.erase(kv.first); }
		for (auto &kv : savedL) { if (kv.second.first) e.len[kv.first] = kv.second.second; else e.len.erase(kv.first); }
	}
	Iv listLen(Expr *v, Env &e) {
		if (!v) return mk(0, MAXLEN);
		if (v->type == ExprType::LIST) {
			auto *l = static_cast<ListExpr *>(v);
			for (Expr *x : l->elements) if (!x || x->type == ExprType::SPREAD) return mk(0, MAXLEN);
			return mk((W)l->elements.size(), (W)l->elements.size());
		}
		if (v->type == ExprType::BINARY) {
			auto *b = static_cast<BinExpr *>(v);
			if (b->left && !b->unary && b->op == TokenType::STAR && !b->bar) {
				Expr *lst = nullptr, *cnt = nullptr;
				if (b->left->type == ExprType::LIST) { lst = b->left; cnt = b->right; } else if (b->right->type == ExprType::LIST) { lst = b->right; cnt = b->left; }
				if (lst && static_cast<ListExpr *>(lst)->elements.size() == 1 && static_cast<ListExpr *>(lst)->elements[0]->type != ExprType::SPREAD && isIntT(cnt->sty)) {
					Env tmp = e;
					bool rec = record; record = false;
					Iv c = ev(cnt, tmp);
					record = rec;
					Iv r = mk(c.lo < 0 ? 0 : c.lo, c.hi < 0 ? 0 : (c.hi > MAXLEN ? MAXLEN : c.hi));
					if (r.hi < r.lo) r.hi = r.lo;
					return r;
				}
			}
		}
		return mk(0, MAXLEN);
	}
	void setVar(Env &e, const std::string &n, Iv r) {
		e.below.erase(n);
		if (bad.count(n)) { e.v.erase(n); return; }
		e.v[n] = clip(r);
	}
	void stmt(Stmt *s, Env &e) {
		switch (s->type) {
		case StmtType::LET: {
			auto *l = static_cast<LetStmt *>(s);
			Iv r = l->value ? ev(l->value, e) : Iv();
			indexed(l->value, e);
			e.below.erase(l->name);
			if (isIntT(l->sty) && !bad.count(l->name)) e.v[l->name] = clip(r); else e.v.erase(l->name);
			if (l->sty && l->sty->k == TK::List && stable(l->name)) e.len[l->name] = listLen(l->value, e); else e.len.erase(l->name);
			break;
		}
		case StmtType::MULTI_LET: { auto *m = static_cast<MultiLetStmt *>(s); for (Expr *v : m->values) ev(v, e); for (auto &n : m->names) { e.v.erase(n); e.len.erase(n); e.below.erase(n); } break; }
		case StmtType::MULTI_ASSIGN: { auto *m = static_cast<MultiAssignStmt *>(s); for (Expr *v : m->values) ev(v, e); for (Expr *t : m->targets) { if (t->type == ExprType::VAR) { e.v.erase(static_cast<VarExpr *>(t)->name); e.below.erase(static_cast<VarExpr *>(t)->name); } else ev(t, e); } break; }
		case StmtType::ASSIGN: {
			auto *a = static_cast<AssignStmt *>(s);
			if (a->target->type != ExprType::VAR) { ev(a->target, e); ev(a->value, e); indexed(a->target, e); indexed(a->value, e); break; }
			const std::string &n = static_cast<VarExpr *>(a->target)->name;
			Iv cur = varIv(e, n);
			Iv rhs = ev(a->value, e);
			indexed(a->value, e);
			if (record && (a->op == TokenType::PLUS_EQ || a->op == TokenType::MINUS_EQ) && a->target->sty && a->target->sty->k == TK::Float && isIntT(a->value->sty)) {
				W m = -rhs.lo > rhs.hi ? -rhs.lo : rhs.hi;
				long long &t = F.term[a];
				t = std::max<long long>(t, m > MAXI ? (long long)MAXI : (long long)m);
			}
			if (!isIntT(a->target->sty) || !isIntT(a->value->sty)) { e.v.erase(n); e.below.erase(n); break; }
			if (a->op == TokenType::ASSIGN) { setVar(e, n, rhs); break; }
			TokenType op = (TokenType)-1;
			switch (a->op) {
			case TokenType::PLUS_EQ: op = TokenType::PLUS; break;
			case TokenType::MINUS_EQ: op = TokenType::MINUS; break;
			case TokenType::STAR_EQ: op = TokenType::STAR; break;
			case TokenType::MOD_EQ: op = TokenType::MOD; break;
			case TokenType::FLOOR_DIV_EQ: op = TokenType::FLOOR_DIV; break;
			default: break;
			}
			if (op == (TokenType)-1) { setVar(e, n, Iv()); break; }
			bool safe, nn;
			Iv res = binop(op, cur, rhs, safe, nn);
			note(a, safe, nn);
			if (!colls.empty() && (op == TokenType::PLUS || op == TokenType::MINUS) && !bad.count(n)) noteBump(a, n, op == TokenType::PLUS ? rhs.lo : -rhs.hi, op == TokenType::PLUS ? rhs.hi : -rhs.lo);
			setVar(e, n, res);
			break;
		}
		case StmtType::EXPR: {
			Expr *x = static_cast<ExprStmt *>(s)->expr;
			if (x && x->type == ExprType::INC_DEC && static_cast<IncDecExpr *>(x)->expr->type == ExprType::VAR && isIntT(static_cast<IncDecExpr *>(x)->expr->sty)) {
				auto *d = static_cast<IncDecExpr *>(x);
				const std::string &n = static_cast<VarExpr *>(d->expr)->name;
				bool safe, nn;
				Iv res = binop(d->isIncrement ? TokenType::PLUS : TokenType::MINUS, varIv(e, n), mk(1, 1), safe, nn);
				note(d, safe, false);
				if (!colls.empty() && !bad.count(n)) noteBump(d, n, d->isIncrement ? 1 : -1, d->isIncrement ? 1 : -1);
				setVar(e, n, res);
			} else { ev(x, e); indexed(x, e); }
			break;
		}
		case StmtType::RETURN: {
			const Iv r = clip(ev(static_cast<ReturnStmt *>(s)->value, e));
			if (record) {
				F.retLo = F.retSeen && F.retLo < (long long)r.lo ? F.retLo : (long long)r.lo;
				F.retHi = F.retSeen && F.retHi > (long long)r.hi ? F.retHi : (long long)r.hi;
				F.retSeen = true;
			}
			e.dead = true;
			break;
		}
		case StmtType::THROW: ev(static_cast<ThrowStmt *>(s)->message, e); e.dead = true; break;
		case StmtType::BREAK: if (!ctxs.empty()) ctxs.back().breaks.push_back(e); e.dead = true; break;
		case StmtType::SKIP: ev(static_cast<SkipStmt *>(s)->count, e); [[fallthrough]]; // the next turn starts with the values the variables have here
		case StmtType::CONTINUE: for (size_t i = ctxs.size(); i-- > 0;) if (!ctxs[i].isSwitch) { ctxs[i].conts.push_back(e); break; } e.dead = true; break;
		case StmtType::ASSERT: { auto *a = static_cast<AssertStmt *>(s); ev(a->condition, e); ev(a->message, e); refine(e, a->condition, true); break; }
		case StmtType::DELETE: ev(static_cast<DeleteStmt *>(s)->target, e); break;
		case StmtType::IF: {
			auto *i = static_cast<IfStmt *>(s);
			ev(i->condition, e);
			indexed(i->condition, e);
			Env rest = e, t = e;
			refine(t, i->condition, true);
			refine(rest, i->condition, false);
			block(i->body, t);
			Env out = t;
			for (auto &el : i->elifs) {
				ev(el.first, rest);
				indexed(el.first, rest);
				Env t2 = rest;
				refine(t2, el.first, true);
				refine(rest, el.first, false);
				block(el.second, t2);
				out = joinE(out, t2);
			}
			block(i->elseBody, rest);
			e = joinE(out, rest);
			break;
		}
		case StmtType::WHILE: {
			auto *w = static_cast<WhileStmt *>(s);
			Halving h;
			const bool halves = halving(w, h) && !bad.count(h.x) && !bad.count(h.n) && e.v.count(h.x) && e.v.count(h.n);
			const Iv x0 = halves ? varIv(e, h.x) : Iv(), n0 = halves ? varIv(e, h.n) : Iv();
			loopGeneric(e, w->condition, w->body, nullptr, nullptr);
			if (halves && !e.dead && n0.hi + 63 <= MAXI) {
				setVar(e, h.n, mk(n0.lo, n0.hi + 63 - h.stop));
				setVar(e, h.x, x0.hi <= h.stop ? x0 : mk(x0.lo < h.stop ? x0.lo : (W)h.stop, h.stop));
				if (record) F.halve.insert(w);
			}
			break;
		}
		case StmtType::FOR: {
			auto *f = static_cast<ForStmt *>(s);
			Env in = e;
			std::map<std::string, std::pair<bool, Iv>> saved;
			for (Stmt *i : f->inits) if (i && i->type == StmtType::LET) { const std::string &n = static_cast<LetStmt *>(i)->name; auto it = e.v.find(n); saved[n] = {it != e.v.end(), it != e.v.end() ? it->second : Iv()}; }
			for (Stmt *i : f->inits) { if (in.dead) break; stmt(i, in); }
			loopGeneric(in, f->condition, f->body, &f->steps, nullptr);
			for (auto &kv : saved) { if (kv.second.first) in.v[kv.first] = kv.second.second; else in.v.erase(kv.first); in.below.erase(kv.first); }
			e = std::move(in);
			break;
		}
		case StmtType::DO_WHILE: {
			auto *w = static_cast<DoWhileStmt *>(s);
			std::set<std::string> m;
			modified(w->body, m);
			topify(e, m);
			ctxs.push_back(Ctx());
			Env b = e;
			block(w->body, b);
			Ctx c = ctxs.back(); ctxs.pop_back();
			for (auto &ce : c.conts) b = joinE(b, ce);
			if (!b.dead) ev(w->condition, b);
			for (auto &be : c.breaks) e = joinE(e, be);
			break;
		}
		case StmtType::FOR_EACH: forEach(static_cast<ForEachStmt *>(s), e); break;
		case StmtType::TRY: {
			auto *t = static_cast<TryStmt *>(s);
			std::set<std::string> m;
			modified(t->tryBlock, m);
			for (auto &c : t->catches) modified(c.body, m);
			modified(t->elseBlock, m);
			modified(t->finallyBlock, m);
			topify(e, m);
			Env base = e, b = base;
			block(t->tryBlock, b);
			for (auto &c : t->catches) { Env ce = base; block(c.body, ce); }
			Env el = base;
			block(t->elseBlock, el);
			Env fin = base;
			block(t->finallyBlock, fin);
			e = std::move(base);
			break;
		}
		case StmtType::SWITCH: {
			auto *w = static_cast<SwitchStmt *>(s);
			ev(w->target, e);
			bool once = w->defaultBody.empty() || leaves(w->defaultBody);
			for (auto &c : w->cases) once = once && leaves(c.body);
			if (once) { // no body comes to its end, where the switch would start again
				ctxs.push_back(Ctx());
				ctxs.back().isSwitch = true;
				for (auto &c : w->cases) { ev(c.value, e); Env ce = e; block(c.body, ce); }
				Env out = e;
				block(w->defaultBody, out);
				const Ctx c = ctxs.back();
				ctxs.pop_back();
				for (auto &be : c.breaks) out = joinE(out, be);
				e = std::move(out);
				break;
			}
			std::set<std::string> m;
			for (auto &c : w->cases) modified(c.body, m);
			modified(w->defaultBody, m);
			topify(e, m);
			Env base = e;
			ctxs.push_back(Ctx());
			ctxs.back().isSwitch = true;
			for (auto &c : w->cases) { Env ce = base; ev(c.value, ce); block(c.body, ce); }
			Env de = base;
			block(w->defaultBody, de);
			ctxs.pop_back();
			e = std::move(base);
			break;
		}
		default: break;
		}
	}

	// the head env of a loop: the least post-fixpoint by widening, then two narrowing rounds. `iterate(head)` runs one pass of the body
	Env fixpoint(const Env &entry, const std::function<Env(const Env &)> &iterate, const std::set<std::string> &m, const std::string &lv) {
		bool rec = record;
		record = false;
		auto next = [&](const Env &h) { Env n = joinE(entry, iterate(h)); if (!lv.empty()) { n.v.erase(lv); n.below.erase(lv); } return n; };
		Env pre = entry;
		bool ok = false;
		if (loopDepth <= 3)
			for (int it = 0; it < 8; it++) {
				Env n = next(pre);
				if (leq(n, pre)) { ok = true; break; }
				pre = it < 2 ? joinE(pre, n) : widenE(pre, n);
			}
		if (ok) {
			for (int k = 0; k < 2; k++) pre = next(pre);
			if (!leq(next(pre), pre)) ok = false;
		}
		if (!ok) { pre = entry; topify(pre, m); }
		record = rec;
		return pre;
	}
	// a loop of at most T <= 8 turns: the state after 0, 1, .. T turns, joined (exact where the fixpoint would widen: `code = code * 3 + m` over five marks stays below 3**5)
	int unrollLeft = 2000; // passes over loop bodies this function may spend on it
	bool unrollable(W T) const { return T <= 8 && T <= unrollLeft; }
	Env unroll(const Env &entry, const std::function<Env(const Env &)> &iterate, const std::string &lv, int T) {
		bool rec = record;
		record = false;
		Env pre = entry, head = entry;
		for (int k = 0; k < T && !head.dead; k++) {
			unrollLeft--;
			head = iterate(head);
			if (!lv.empty()) { head.v.erase(lv); head.below.erase(lv); }
			pre = joinE(pre, head);
		}
		record = rec;
		return pre;
	}
	// while-like loop: `cond` (may be null), body, C-style `steps`
	void loopGeneric(Env &e, Expr *cond, const std::vector<Stmt *> &body, const std::vector<Stmt *> *steps, void *) {
		std::set<std::string> m;
		modified(body, m);
		if (steps) modified(*steps, m);
		auto pass = [&](const Env &head) {
			Env post = head;
			if (cond) { Env t = post; ev(cond, t); indexed(cond, post); refine(post, cond, true); }
			ctxs.push_back(Ctx());
			block(body, post);
			Ctx c = ctxs.back(); ctxs.pop_back();
			for (auto &ce : c.conts) post = joinE(post, ce);
			if (steps && !post.dead) block(*steps, post);
			lastBreaks = c.breaks;
			return post;
		};
		loopDepth++;
		mults.push_back(INF);
		Env pre = fixpoint(e, pass, m, "");
		loopDepth--;
		Env tmp = pre;
		if (cond) ev(cond, tmp);
		Env post = pass(pre); // the recorded pass
		mults.pop_back();
		Env out = pre;
		if (cond) refine(out, cond, false);
		for (auto &be : lastBreaks) out = joinE(out, be);
		e = std::move(out);
	}
	std::vector<Env> lastBreaks;
	// a range loop checks start, end and step to lie within +-2**53 before its first turn (ys::range_check, the VM's "range bound is too large"): what runs after it knows that
	static Iv r53(Iv v) { return meet(v, mk(-((W)1 << 53), (W)1 << 53)); }

	void forEach(ForEachStmt *f, Env &e) {
		Expr *a = nullptr, *b = nullptr, *step = nullptr;
		bool incl = false;
		const std::string var = f->loopVars.empty() ? std::string() : f->loopVars[0];
		bool isRange = f->collections.size() == 1 && f->loopVars.size() == 1 && rangeOf(f->collections[0], &a, &b, &step, &incl) && !bad.count(var) && !f->varStys.empty() && isIntT(f->varStys[0]);
		std::set<std::string> m;
		modified(f->body, m);
		Iv lv;
		std::string belowList;
		if (isRange) {
			Iv ia = r53(a ? ev(a, e) : mk(0, 0)), ib = r53(ev(b, e)), is = step ? r53(ev(step, e)) : mk(1, 1);
			if (is.lo == is.hi && is.lo > 0) lv = mk(ia.lo, incl ? ib.hi : ib.hi - 1);
			else if (is.lo == is.hi && is.lo < 0) lv = mk(incl ? ib.lo : ib.lo + 1, ia.hi);
			if (lv.empty()) lv = Iv();
			lv = clip(lv);
			if (is.lo == is.hi && is.lo > 0 && !incl && ia.lo >= 0 && isLen(b) && static_cast<CallExpr *>(b)->args[0]->type == ExprType::VAR) {
				const std::string &ln = static_cast<VarExpr *>(static_cast<CallExpr *>(b)->args[0])->name;
				if (trusted(ln)) belowList = ln;
			}
		} else for (Expr *c : f->collections) ev(c, e);
		const bool ints = !isRange && f->collections.size() == 1 && f->loopVars.size() == 1 && overInts(f) && !bad.count(var);
		W known = INF; // the elements of a list written out or of a constant table
		if (ints) {
			Expr *c = f->collections[0];
			if (const Table *t = tableOf(c)) { if (t->ints) lv = mk(t->lo, t->hi); known = t->n; }
			else if (c->type == ExprType::LIST) {
				auto &el = static_cast<ListExpr *>(c)->elements;
				bool all = !el.empty();
				for (Expr *x : el) if (!x || x->type == ExprType::SPREAD || !isIntT(x->sty)) all = false;
				if (all) {
					lv = quietEv(el[0], e);
					for (Expr *x : el) lv = hull(lv, quietEv(x, e));
					lv = clip(lv);
					known = (W)el.size();
				}
			}
		}
		W T = INF; // the most turns of this loop
		if (isRange) {
			Iv ia = r53(a ? ev(a, e) : mk(0, 0)), ib = r53(ev(b, e)), is = step ? r53(ev(step, e)) : mk(1, 1);
			if (is.lo == is.hi && is.lo != 0) {
				W span = is.lo > 0 ? ib.hi - ia.lo : ia.hi - ib.lo, st = is.lo > 0 ? is.lo : -is.lo;
				if (span < 0) T = 0;
				else if (span < ((W)1 << 62)) T = incl ? span / st + 1 : (span + st - 1) / st;
			}
		} else if (!f->collections.empty()) {
			T = MAXLEN;
			for (Expr *c : f->collections) if (!c->sty || !(c->sty->k == TK::List || c->sty->k == TK::Str || c->sty->k == TK::Set || c->sty->k == TK::Dict || c->sty->k == TK::Tuple || c->sty->k == TK::Bytes)) T = INF;
			if (known < T) T = known;
			Expr *c0 = f->collections.size() == 1 ? f->collections[0] : nullptr; // a list nothing can resize: its length now is its length in every turn
			if (c0 && c0->type == ExprType::VAR && c0->sty && c0->sty->k == TK::List && trusted(static_cast<VarExpr *>(c0)->name)) {
				auto it = e.len.find(static_cast<VarExpr *>(c0)->name);
				if (it != e.len.end() && it->second.hi < T) T = it->second.hi < 0 ? 0 : it->second.hi;
			}
		}
		auto withVar = [&](Env h) {
			for (auto &n : f->loopVars) { h.v.erase(n); h.below.erase(n); h.len.erase(n); }
			if (isRange || ints) { h.v[var] = lv; if (!belowList.empty()) h.below[var] = belowList; }
			return h;
		};
		auto pass = [&](const Env &head) {
			Env post = withVar(head);
			ctxs.push_back(Ctx());
			block(f->body, post);
			Ctx c = ctxs.back(); ctxs.pop_back();
			for (auto &ce : c.conts) post = joinE(post, ce);
			lastBreaks = c.breaks;
			return post;
		};
		loopDepth++;
		mults.push_back(T);
		const std::string lvName = isRange || ints ? var : std::string();
		Env pre;
		const bool unrolled = unrollable(T);
		if (unrolled) pre = unroll(e, pass, lvName, (int)T);
		else pre = fixpoint(e, pass, m, lvName);
		loopDepth--;
		if (!unrolled) tripRefine(pre, e, f->body, T, pass, m);
		pass(pre); // the recorded pass
		mults.pop_back();
		Env out = pre;
		for (auto &be : lastBreaks) out = joinE(out, be);
		e = out;
		for (auto &n : f->loopVars) { e.v.erase(n); e.below.erase(n); }
	}
};

// the highest bit of every mask M in a test `(x && M) === 0` / `!== 0` of the function
inline void maskHighs(const std::vector<Stmt *> &body, std::set<long long> &out) {
	sw::visitStmts(body, [](Stmt *) {}, [&](Expr *x) {
		if (x->type != ExprType::BINARY) return;
		auto *b = static_cast<BinExpr *>(x);
		if (!b->left || b->unary || (b->op != TokenType::STRICT_EQ && b->op != TokenType::STRICT_NEQ)) return;
		W h;
		if (maskTest(b->left, b->right, nullptr, &h) || maskTest(b->right, b->left, nullptr, &h)) out.insert((long long)h);
	});
}

inline Facts analyze(const FuncStmt *self, const std::vector<ParamSpec> &params, const std::vector<Stmt *> &body, const Hooks &h, bool hasUserCall, const std::set<const void *> *assume = nullptr, const Entry *entry = nullptr) {
	Facts f;
	Analysis a(f, h);
	a.assume = assume;
	a.entry = entry;
	if (self) { a.selfName = self->name; a.selfDecl = self; }
	a.run(params, body, hasUserCall);
	return f;
}
} // namespace rng
