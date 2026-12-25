// Strict native backend, N9 (report D206): an in-place method returns its receiver itself in the VM, so an expression that changes one variable twice
// shows the last value in every use of it (`println(s.upper(), s.lower())` prints `ab ab`). The native code copies at each step. This file finds the
// expressions where that is visible and builds them the VM's way: the operands are evaluated in order, an operand that is the receiver itself is held
// as a reference (`auto &&`), everything is read when the operator or call runs. An expression with a single use costs nothing: only a node with two
// operands where an earlier one is the receiver of a change and a later one changes the same place goes through here.
#include "strict_emit_internal.hpp"

namespace ysemit {
namespace {
// str methods that change the receiver and return it (docs/agent-cheatsheet.md); the twins (`uppered` ...) are another method name
const std::set<std::string> &strInPlace() {
	static const std::set<std::string> s = {"upper", "lower", "capitalize", "casefold", "swapcase", "title", "reverse", "sort", "trim", "trim_left", "trim_right", "strip", "lstrip", "rstrip", "center", "ljust", "rjust",
		"pad_left", "pad_right", "zfill", "replace", "replace_first", "replace_last", "remove", "remove_prefix", "remove_suffix", "insert", "append", "indent", "dedent", "wrap", "truncate", "repeat", "squeeze",
		"snake_case", "kebab_case", "camel_case", "slug", "escape", "unescape", "resize", "reserve"};
	return s;
}
// the methods whose last argument is `modify_original`: `false` makes a copy
const std::set<std::string> &strFlagged() {
	static const std::set<std::string> s = {"upper", "lower", "capitalize", "casefold", "strip", "lstrip", "rstrip", "ljust", "rjust", "center", "reverse", "sort"};
	return s;
}
std::vector<std::string> keyParts(const std::string &k) {
	std::vector<std::string> r;
	std::string cur;
	for (char c : k) {
		if ((c == '.' || c == '[') && !cur.empty()) { r.push_back(cur); cur.clear(); }
		cur += c;
	}
	if (!cur.empty()) r.push_back(cur);
	return r;
}
// two places that may be one object: the same variable / field / element, one inside the other, `[?]` (an index that is not a literal) against any element
bool keysMeet(const std::string &a, const std::string &b) {
	auto A = keyParts(a), B = keyParts(b);
	for (size_t i = 0; i < std::min(A.size(), B.size()); i++) {
		if (A[i] == B[i]) continue;
		if (A[i][0] == '[' && B[i][0] == '[' && (A[i] == "[?]" || B[i] == "[?]")) continue;
		return false;
	}
	return true;
}
} // namespace

std::string Emitter::aliasKey(Expr *x) {
	switch (x->type) {
	case ExprType::VAR: return static_cast<VarExpr *>(x)->name;
	case ExprType::GET: {
		auto *g = static_cast<GetExpr *>(x);
		std::string k = aliasKey(g->object);
		return k.empty() ? k : k + "." + g->name;
	}
	case ExprType::INDEX: {
		auto *i = static_cast<IndexExpr *>(x);
		if (i->index->type == ExprType::RANGE || i->index->type == ExprType::SLICE) return "";
		std::string k = aliasKey(i->base);
		if (k.empty()) return k;
		if (i->index->type == ExprType::NUMBER) return k + "[" + static_cast<NumberExpr *>(i->index)->raw + "]";
		return k + "[?]";
	}
	default: return "";
	}
}

// 0 no change of the receiver, 1 changes it and returns it, 2 changes it and returns something else, 3 the same as 1 but only a flag at run time decides (`modify_original`)
int Emitter::aliasMutKind(MethodCallExpr *m) {
	if (!m->res || m->res->kind != Resolved::BuiltinMethod || !m->object->sty) return 0;
	switch (m->object->sty->k) {
	case TK::Str: {
		if (!strInPlace().count(m->method)) return 0;
		if (strFlagged().count(m->method) && !m->args.empty() && m->args.back()->sty && m->args.back()->sty->k == TK::Bool) {
			if (m->args.back()->type != ExprType::BOOL) return 3;
			if (!static_cast<BoolExpr *>(m->args.back())->value) return 0;
		}
		return 1;
	}
	case TK::List: case TK::Dict: case TK::Set: {
		const std::string &sg = m->res->sig;
		if (sg.empty() || sg[0] != '!') return 0;
		return sg.find("-> self") != std::string::npos ? 1 : 2;
	}
	default: return 0;
	}
}

// what an operand is: kind 1 the receiver itself (a place read, or the result of an in-place call on a place), kind 2 the same but not something this file can hold as a reference
Emitter::AliasIn Emitter::aliasOf(Expr *c) {
	AliasIn r;
	switch (c->type) {
	case ExprType::VAR: case ExprType::GET: case ExprType::INDEX: {
		if (!c->sty) return r;
		TK k = c->sty->k;
		if (k != TK::Str && k != TK::List && k != TK::Dict && k != TK::Set) return r;
		std::string key = aliasKey(c);
		if (key.empty()) return r;
		// the VM changes a string element or field in place only for some methods (a copy for the others): not held
		r.kind = c->type != ExprType::VAR && k == TK::Str ? 2 : 1;
		r.key = key;
		return r;
	}
	case ExprType::METHOD_CALL: {
		auto *m = static_cast<MethodCallExpr *>(c);
		int mk = aliasMutKind(m);
		if (mk != 1 && mk != 3) return r;
		bool unsure = mk == 3;
		Expr *root = m->object;
		while (root->type == ExprType::METHOD_CALL) {
			auto *in = static_cast<MethodCallExpr *>(root);
			int ik = aliasMutKind(in);
			if (ik != 1 && ik != 3) return r; // a chain through a method that builds a new value
			if (ik == 3) unsure = true;
			root = in->object;
		}
		std::string key = aliasKey(root);
		if (key.empty()) return r;
		if (root->type == ExprType::GET && root->sty && root->sty->k == TK::Str) return r; // a string field changed in place is refused where the method is built
		r.key = key;
		r.kind = unsure || (root->type != ExprType::VAR && root->sty && root->sty->k == TK::Str) || !isPlace(root) || !simpleObj(root) ? 2 : 1;
		return r;
	}
	case ExprType::TERNARY: {
		auto *t = static_cast<TernaryExpr *>(c);
		for (Expr *b : {t->trueBranch, t->falseBranch}) { AliasIn x = aliasOf(b); if (x.kind) { x.kind = 2; return x; } }
		return r;
	}
	case ExprType::BINARY: {
		auto *b = static_cast<BinExpr *>(c);
		if (b->op != TokenType::AND && b->op != TokenType::OR) return r;
		for (Expr *s : {b->left, b->right}) { AliasIn x = aliasOf(s); if (x.kind) { x.kind = 2; return x; } }
		return r;
	}
	case ExprType::LIST: case ExprType::TUPLE: { // a literal holds the receiver itself (the VM does not copy an element): later changes show in it
		std::vector<Expr *> els = aliasKids(c);
		for (Expr *e : els) { AliasIn x = aliasOf(e); if (x.kind && e->type == ExprType::METHOD_CALL) { x.kind = 2; return x; } }
		return r;
	}
	default: return r;
	}
}

// the places an operand changes (an in-place method of any kind, a `@x` argument)
void Emitter::aliasMuts(Expr *c, std::vector<std::string> &out) {
	visit(c, [&](Expr *y) {
		if (y->type == ExprType::METHOD_CALL) {
			auto *m = static_cast<MethodCallExpr *>(y);
			if (aliasMutKind(m)) {
				Expr *r = m->object;
				while (r->type == ExprType::METHOD_CALL) r = static_cast<MethodCallExpr *>(r)->object;
				std::string k = aliasKey(r);
				if (!k.empty()) out.push_back(k);
			}
		} else if (y->type == ExprType::CALL) {
			auto *cl = static_cast<CallExpr *>(y);
			for (size_t i = 0; i < cl->args.size() && i < cl->modes.size(); i++)
				if (cl->modes[i] == CopyMode::REF) { std::string k = aliasKey(cl->args[i]); if (!k.empty()) out.push_back(k); }
		}
	});
}

// the operands of a node that holds each operand's value until the node itself runs; empty for any other node
std::vector<Expr *> Emitter::aliasKids(Expr *x) {
	std::vector<Expr *> k;
	switch (x->type) {
	case ExprType::CALL: {
		auto *c = static_cast<CallExpr *>(x);
		if (c->callee || c->spawnInner || c->name == "__format__") return k;
		for (Expr *a : c->args) {
			if (a->type == ExprType::OWNERSHIP) return {}; // a spread, @x, $x argument: bound by the callee's own rules
			if (a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON) return {}; // a named argument
			k.push_back(a);
		}
		for (size_t i = 0; i < c->modes.size(); i++) if (c->modes[i] != CopyMode::SHALLOW) return {};
		return k;
	}
	case ExprType::METHOD_CALL: {
		auto *m = static_cast<MethodCallExpr *>(x);
		if (m->spawnInner) return k;
		for (Expr *a : m->args) {
			if (a->type == ExprType::OWNERSHIP) return {};
			k.push_back(a);
		}
		return k;
	}
	case ExprType::BINARY: {
		auto *b = static_cast<BinExpr *>(x);
		if (b->op == TokenType::AND || b->op == TokenType::OR || b->op == TokenType::COLON || b->op == TokenType::IS_IN || b->op == TokenType::IS_NOT_IN) return k;
		if (!b->left || !b->right) return k; // a prefix operator has one operand
		return {b->left, b->right};
	}
	case ExprType::TUPLE: return static_cast<TupleExpr *>(x)->elements;
	case ExprType::LIST: return static_cast<ListExpr *>(x)->elements;
	case ExprType::DICT:
		for (auto &kv : static_cast<DictExpr *>(x)->items) { k.push_back(kv.first); k.push_back(kv.second); }
		return k;
	case ExprType::FSTRING:
		for (Expr *p : static_cast<FStringExpr *>(x)->parts) {
			if (p->type == ExprType::STRING) continue;
			if (p->type == ExprType::CALL && static_cast<CallExpr *>(p)->name == "__format__") { // formatted when its turn comes: its operands are values
				for (Expr *a : static_cast<CallExpr *>(p)->args) k.push_back(a);
				continue;
			}
			k.push_back(p);
		}
		return k;
	default: return k;
	}
}

bool Emitter::aliasConflict(Expr *x) {
	auto it = aliasMemo.find(x);
	if (it != aliasMemo.end()) return it->second;
	bool bad = false;
	std::vector<Expr *> kids = aliasKids(x);
	if (kids.size() >= 2) {
		std::set<Expr *> fmtArgs; // a `{v:spec}` part reads its value at once: not an alias
		if (x->type == ExprType::FSTRING)
			for (Expr *p : static_cast<FStringExpr *>(x)->parts)
				if (p->type == ExprType::CALL && static_cast<CallExpr *>(p)->name == "__format__") for (Expr *a : static_cast<CallExpr *>(p)->args) fmtArgs.insert(a);
		for (size_t i = 0; i + 1 < kids.size() && !bad; i++) {
			if (fmtArgs.count(kids[i])) continue;
			AliasIn a = aliasOf(kids[i]);
			if (!a.kind) continue;
			for (size_t j = i + 1; j < kids.size() && !bad; j++) {
				std::vector<std::string> ms;
				aliasMuts(kids[j], ms);
				for (auto &k : ms)
					if (keysMeet(a.key, k)) {
						if (a.kind == 2) unsup("an expression that changes `" + a.key + "` twice, the first result held through a `?:` / and / or / run-time flag / string element (the VM returns the receiver itself, so every use shows the last value)", x->line, x->col);
						bad = true;
						break;
					}
			}
		}
	}
	aliasMemo[x] = bad;
	return bad;
}

Em Emitter::aliasEmit(Expr *x, bool discard) {
	std::vector<Expr *> kids = aliasKids(x);
	std::string pre = "\001 ";
	std::vector<Expr *> set;
	for (Expr *c : kids) {
		if (c->type == ExprType::NUMBER || c->type == ExprType::STRING || c->type == ExprType::BOOL) continue;
		AliasIn a = aliasOf(c);
		std::string t = tmp();
		if (a.kind == 1) {
			Em v;
			if (c->type == ExprType::METHOD_CALL) { // run the change as a statement, then the receiver itself is the value
				Expr *root = c;
				while (root->type == ExprType::METHOD_CALL) root = static_cast<MethodCallExpr *>(root)->object;
				Expr *savedDiscard = discardExpr;
				discardExpr = c;
				Em d = ex(c);
				discardExpr = savedDiscard;
				Em r = ex(root);
				v = Em{"(" + d.c + ", " + r.c + ")", r.k, false, c->sty};
			} else v = ex(c);
			if (v.k == K::N || v.big) unsup("operand of this type next to a change of the same variable", c->line, c->col);
			pre += "auto &&" + t + " = " + v.c + "; ";
			rawEm[c] = Em{t, v.k, false, v.ty ? v.ty : c->sty};
		} else {
			Em v = ex(c);
			if (v.k == K::N) unsup("operand without a value next to a change of the same variable", c->line, c->col);
			pre += (v.big ? "ys::IT " : "auto ") + t + " = " + v.c + "; ";
			rawEm[c] = Em{t, v.k, v.big, v.ty ? v.ty : c->sty};
		}
		set.push_back(c);
	}
	aliasBusy.insert(x);
	Em r = ex(x, discard);
	aliasBusy.erase(x);
	for (Expr *c : set) rawEm.erase(c);
	return Em{pre + r.c + "; })", r.k, r.big, r.ty};
}

// whether the current function changes `key` in place after the expression `v` ran: later in the text, or anywhere in a loop that holds `v` (it runs again on the same object)
bool Emitter::aliasChangedAfter(const std::string &key, Expr *v) {
	if (!cur || !cur->f) return false;
	bool later = false;
	std::set<Expr *> inside; // v and its operands: they ran before the result was stored
	visit(v, [&](Expr *y) { inside.insert(y); });
	auto site = [&](Expr *y) -> bool {
		if (y->type != ExprType::METHOD_CALL) return false;
		auto *m = static_cast<MethodCallExpr *>(y);
		if (!aliasMutKind(m)) return false;
		Expr *r = m->object;
		while (r->type == ExprType::METHOD_CALL) r = static_cast<MethodCallExpr *>(r)->object;
		std::string k = aliasKey(r);
		return !k.empty() && keysMeet(k, key);
	};
	visitStmts(cur->f->body, [&](Stmt *st) {
		if (later || !(st->type == StmtType::WHILE || st->type == StmtType::DO_WHILE || st->type == StmtType::FOR || st->type == StmtType::FOR_EACH)) return;
		bool has = false, rebound = false; // rebound: the receiver is a new value in every pass (the loop variable, a `let` in the body), so a held result cannot meet a change of the next pass
		int n = 0;
		std::string root = key.substr(0, key.find_first_of(".["));
		if (st->type == StmtType::FOR_EACH) {
			auto *fe = static_cast<ForEachStmt *>(st);
			for (size_t i = 0; i < fe->loopVars.size(); i++) if (fe->loopVars[i] == root && !(i < fe->isRef.size() && fe->isRef[i])) rebound = true;
		}
		visitStmt(st, [&](Stmt *b) { if (b->type == StmtType::LET && static_cast<LetStmt *>(b)->name == root) rebound = true; }, [&](Expr *y) { if (y == v) has = true; if (site(y)) n++; });
		if (has && n > 0 && !rebound) later = true;
	}, [&](Expr *y) { if (site(y) && !inside.count(y) && std::make_pair(y->line, y->col) > std::make_pair(v->line, v->col)) later = true; });
	return later;
}

// a result that is the receiver itself, stored where the VM keeps it as that very object (a list / tuple / dict element, an element or field assigned): the native
// store copies, so a later change of the receiver would show in the VM only. Refused when the function changes the same place twice or in a loop.
void Emitter::aliasStore(Expr *v) {
	if (!v || v->type != ExprType::METHOD_CALL) return;
	AliasIn a = aliasOf(v);
	if (!a.kind) return;
	if (aliasChangedAfter(a.key, v)) unsup("the result of an in-place change of `" + a.key + "` stored in a collection or field while the function changes `" + a.key + "` again (the VM returns the receiver itself, so the stored value follows later changes)", v->line, v->col);
}

} // namespace ysemit
