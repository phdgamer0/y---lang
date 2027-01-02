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

// the `mutate` argument of an in-place method of a string or a list, null when the call has none (`s.sort(false)`: that one is `reverse`)
static Expr *mutateArg(MethodCallExpr *m) {
	const bool str = !m->object->sty || m->object->sty->k == TK::Str;
	if (m->args.empty() || (!str && m->method != "sort" && m->method != "reverse")) return nullptr;
	Expr *a = m->method == "sort" ? (m->args.size() > 1 ? m->args[1] : nullptr) : str ? m->args.back() : m->args[0]; // (`xs.reverse(true, fn)`)
	return a && a->sty && a->sty->k == TK::Bool ? a : nullptr;
}

// `s.upper(false)`, `s.strip("a", false)`, `xs.sort(true, false)`: a method that is told to make a copy
bool Emitter::copyAsked(MethodCallExpr *m) {
	Expr *a = mutateArg(m);
	return a && a->type == ExprType::BOOL && !static_cast<BoolExpr *>(a)->value;
}

// 0 no change of the receiver, 1 changes it and returns it, 2 changes it and returns something else, 3 the same as 1 but only a flag at run time decides (`modify_original`)
int Emitter::aliasMutKind(MethodCallExpr *m) {
	if (!m->res || m->res->kind != Resolved::BuiltinMethod || !m->object->sty) return 0;
	switch (m->object->sty->k) {
	case TK::Str: {
		if (!strInPlace().count(m->method)) return 0;
		if (strFlagged().count(m->method))
			if (Expr *a = mutateArg(m)) return a->type != ExprType::BOOL ? 3 : copyAsked(m) ? 0 : 1;
		return 1;
	}
	case TK::List: case TK::Dict: case TK::Set: {
		const std::string &sg = m->res->sig;
		if (sg.empty() || sg[0] != '!') return 0;
		if (m->object->sty->k == TK::List)
			if (Expr *a = mutateArg(m)) return a->type != ExprType::BOOL ? 3 : copyAsked(m) ? 0 : 1;
		return sg.find("-> self") != std::string::npos ? 1 : 2;
	}
	default: return 0;
	}
}

// `xs.sort().reverse()`, `t.trim().upper()`: in the VM an in-place method hands its receiver on, so the next method works on xs itself. Returns xs when the chain in front of m is
// such a one (methodCall runs it as a statement, then calls m on xs), null when m works on a value of its own.
Expr *Emitter::chainRoot(MethodCallExpr *m) {
	Expr *x = m->object;
	bool flag = false, plain = true;
	while (x->type == ExprType::METHOD_CALL) {
		auto *in = static_cast<MethodCallExpr *>(x);
		const int k = aliasMutKind(in);
		if (!(k & 1)) break;
		flag |= k == 3; // `t.upper(f)`: only f says at run time whether that is t itself
		x = in->object;
	}
	const bool writes = aliasMutKind(m);
	if (x == m->object) { // `xs.first().append("!")`: the very element of xs
		if (writes && handsOut(x)) unsup("an in-place method on a value that something else holds (the VM changes that very object)", m->line, m->col);
		return nullptr;
	}
	if (x->type != ExprType::VAR && x->type != ExprType::GET && x->type != ExprType::INDEX) return nullptr; // a temporary
	if (x->type == ExprType::INDEX && (static_cast<IndexExpr *>(x)->index->type == ExprType::RANGE || static_cast<IndexExpr *>(x)->index->type == ExprType::SLICE || !static_cast<IndexExpr *>(x)->base->sty || static_cast<IndexExpr *>(x)->base->sty->k == TK::Str)) return nullptr;
	if (!simpleObj(x)) { // evaluated twice
		plain = !runsCode(x);
		for (Expr *y = m; plain && y != x; y = static_cast<MethodCallExpr *>(y)->object) for (Expr *a : static_cast<MethodCallExpr *>(y)->args) plain = !effectful(a);
	}
	const bool str = x->sty && x->sty->k == TK::Str;
	if (!flag && plain && (isPlace(x) || (str && (strPlace(x) || x->type == ExprType::INDEX))) && !(str && rebinds(effOf(m->args), x, true, true))) return x;
	if (writes) unsup("an in-place method on the result of another one, on a receiver of this kind", m->line, m->col);
	return nullptr;
}

// x is no place, but its value may be the very object that a variable, a field or a collection holds: `a if c else b`, `xs.first()`, `max(xs)`, `sorted(xs)[0]`. A change of it shows there.
bool Emitter::handsOut(Expr *x) {
	auto element = [](Expr *c) { // the signature says that the result is an element (`-> T`, `-> V | None`), not a new value
		const size_t at = c->res->sig.rfind("-> ");
		const std::string r = at == std::string::npos ? "" : c->res->sig.substr(at + 3);
		return !r.empty() && std::string("TKV").find(r[0]) != std::string::npos && (r.size() == 1 || r[1] == ' ');
	};
	auto shares = [&](Expr *c) { // a collection that is no place: its elements can be those of another one
		while (c->type == ExprType::METHOD_CALL && c->res && c->res->kind == Resolved::BuiltinMethod && c->sty && static_cast<MethodCallExpr *>(c)->object->sty) {
			c = static_cast<MethodCallExpr *>(c)->object;
			if (c->sty->k == TK::Str) return false; // `"a b".split(" ")`
		}
		return true;
	};
	switch (x->type) {
	case ExprType::TERNARY: case ExprType::BINARY: {
		if (x->type == ExprType::BINARY && static_cast<BinExpr *>(x)->op != TokenType::AND && static_cast<BinExpr *>(x)->op != TokenType::OR) return false;
		Expr *a = x->type == ExprType::TERNARY ? static_cast<TernaryExpr *>(x)->trueBranch : static_cast<BinExpr *>(x)->left, *b = x->type == ExprType::TERNARY ? static_cast<TernaryExpr *>(x)->falseBranch : static_cast<BinExpr *>(x)->right;
		return aliasOf(x).kind || handsOut(a) || handsOut(b);
	}
	case ExprType::METHOD_CALL: {
		auto *m = static_cast<MethodCallExpr *>(x);
		if (!m->res || m->res->kind != Resolved::BuiltinMethod || !element(m) || m->method.find("op") != std::string::npos) return false; // (pop, MaxHeapPop, MinHeapPop take it out)
		const TK k = m->object->sty ? m->object->sty->k : TK::Invalid;
		return (k == TK::List || k == TK::Tuple || k == TK::Dict || k == TK::Set) && shares(x);
	}
	case ExprType::CALL: return x->res && !x->res->decl && (static_cast<CallExpr *>(x)->name == "max" || static_cast<CallExpr *>(x)->name == "min" || static_cast<CallExpr *>(x)->name == "RandChoice");
	case ExprType::INDEX: {
		Expr *b = x;
		while (b->type == ExprType::INDEX) {
			auto *ix = static_cast<IndexExpr *>(b);
			if (!ix->base->sty || ix->base->sty->k == TK::Str) return false;
			if (ix->index->type == ExprType::RANGE || ix->index->type == ExprType::SLICE) return b != x; // `xs[0..2]` itself is a new list, `xs[0..2][0]` is an element of xs
			b = ix->base;
		}
		return b->type != ExprType::VAR && b->type != ExprType::GET && !(b->res && b->res->decl) && shares(b); // (`f()[0]`: twinCallOf and cellShape know what f hands back)
	}
	default: return false;
	}
}

// what an operand is: kind 1 the receiver itself (a place read, or the result of an in-place call on a place), kind 2 the same but not something this file can hold as a reference
Emitter::AliasIn Emitter::aliasOf(Expr *c) {
	AliasIn r;
	switch (c->type) {
	case ExprType::VAR: case ExprType::GET: case ExprType::INDEX: {
		if (!c->sty) return r;
		TK k = c->sty->k;
		if (k != TK::Str && k != TK::List && k != TK::Dict && k != TK::Set && k != TK::Bytes) return r;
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
				if (cl->modes[i] == CopyMode::REF) {
					const FuncStmt *d = cl->res ? cl->res->decl : nullptr;
					if (cl->args[i]->sty && cl->args[i]->sty->k == TK::Str && d && fns.count(d)) { const Writes &w = writesOf(d, false); if (!w.all && !w.ip.count("std::string")) continue; } // it can only give the variable a new string: the old one is copied where it is read
					std::string k = aliasKey(cl->args[i]);
					if (!k.empty()) out.push_back(k);
				}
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

bool Emitter::strPlace(Expr *x) {
	return x->sty && x->sty->k == TK::Str && (x->type == ExprType::GET ? classOfType(static_cast<GetExpr *>(x)->object->sty) != nullptr : isPlace(x));
}

int Emitter::strChange(Expr *place, const std::vector<Expr *> &later) {
	if (!strPlace(place) || rawEm.count(place)) return 0;
	const Eff e = effOf(later);
	const bool local = localArg(place, K::S) && !e.given.count(static_cast<VarExpr *>(place)->name);
	const bool rep = !local && rebinds(e, place, false, true); // (fills everStr)
	bool in = !local && strTouched(place, e);
	const std::string key = aliasKey(place);
	std::vector<std::string> ms;
	if (!key.empty()) for (Expr *x : later) aliasMuts(x, ms);
	for (auto &m : ms) in |= keysMeet(key, m);
	return (rep ? 1 : 0) + (in ? 2 : 0);
}

// e can change the string in `place` in place
bool Emitter::strTouched(Expr *place, const Eff &e) {
	if (e.ip.count("std::string")) return true;
	if (!e.all) return false;
	rebinds(e, place, false, true); // everStr
	if (place->type == ExprType::VAR) { VarInfo *vi = find(static_cast<VarExpr *>(place)->name); return everStr.count(static_cast<VarExpr *>(place)->name) || ((!vi || vi->viaRef || vi->isAlias) && !everStr.empty()); }
	return everStr.count("[]") || everStr.count(place->type == ExprType::GET ? "." + static_cast<GetExpr *>(place)->name : "[]");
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
			if (kids[i]->sty && kids[i]->sty->k == TK::Str) { // a string operand: the VM holds the object itself
				Expr *root = kids[i];
				while (root->type == ExprType::METHOD_CALL && aliasMutKind(static_cast<MethodCallExpr *>(root))) root = static_cast<MethodCallExpr *>(root)->object;
				const int ch = strChange(root, std::vector<Expr *>(kids.begin() + i + 1, kids.end()));
				if (ch == 3) unsup("an operand that a later operand of the same expression both changes in place and replaces", x->line, x->col);
				if (ch == 2 && root != kids[i] && a.kind != 1) unsup("a string operand that a later operand of the same expression can change in place", x->line, x->col);
				if (ch == 2 || (ch == 1 && root == kids[i] && x->type != ExprType::LIST && x->type != ExprType::TUPLE && x->type != ExprType::DICT)) { bad = true; break; } // (a literal builds its elements in order)
			}
			if (kids[i]->type == ExprType::LIST || kids[i]->type == ExprType::TUPLE || kids[i]->type == ExprType::DICT) // a literal holds the string objects themselves, the C++ copies
				for (Expr *el : aliasKids(kids[i])) if (strChange(el, std::vector<Expr *>(kids.begin() + i + 1, kids.end())) & 2) unsup("a string in a literal that a later operand of the same expression can change in place", x->line, x->col);
			if (!a.kind && x->type == ExprType::FSTRING && kids[i]->sty && kindOf(kids[i]->sty) == K::G && !(kids[i]->type == ExprType::OWNERSHIP)) // `f"{rows[0:1]} {cut(@rows)}"`: a new list that holds the same rows
				for (size_t j = i + 1; j < kids.size(); j++) if (turnSeen(kids[i], kids[j])) unsup("a list in an f-string whose rows a later part may change", x->line, x->col);
			if (!a.kind) continue;
			if (x->type == ExprType::FSTRING && kids[i]->sty) { // the text is put together at the end: a call further on that changes the list, dict, set or string in place shows
				const Eff e = effOf(std::vector<Expr *>(kids.begin() + i + 1, kids.end()));
				const bool shared = !localArg(kids[i], kindOf(kids[i]->sty));
				if (shared && ((e.all && !(strFrozen && kids[i]->sty->k == TK::Str)) || e.ip.count(cppT(kids[i]->sty)))) {
					if (a.kind == 2) unsup("a string element or field in an f-string whose later part changes a string in place (the VM shows the changed one)", x->line, x->col);
					bad = true;
					break;
				}
			}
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
	for (size_t ci = 0; ci < kids.size(); ci++) {
		Expr *c = kids[ci];
		if (c->type == ExprType::NUMBER || c->type == ExprType::STRING || c->type == ExprType::BOOL) continue;
		AliasIn a = aliasOf(c);
		std::string t = tmp();
		if (const int ch = strChange(c, std::vector<Expr *>(kids.begin() + ci + 1, kids.end()))) { // a new string in the place: the old one is copied; a change in place is seen through a reference
			TempObj owner(*this, c);
			pre += owner.pre + (ch == 1 ? "std::string " : "auto &&") + t + " = " + ex(c).c + "; ";
			rawEm[c] = Em{t, K::S, false, c->sty};
			set.push_back(c);
			continue;
		}
		if (a.kind == 1 && c->type != ExprType::METHOD_CALL && c->sty && rebinds(effOf(std::vector<Expr *>(kids.begin() + ci + 1, kids.end())), c, false, true)) { // a later operand can also give the place a new value
			std::string bind, place;
			if ((c->sty->k == TK::Str && !strPins) || !holdPlace(c, bind, place)) unsup("an operand that a later operand of the same expression both changes in place and replaces", c->line, c->col);
			pre += bind;
			rawEm[c] = Em{place, kindOf(c->sty), false, c->sty};
			set.push_back(c);
			continue;
		}
		if (a.kind == 1) {
			TempObj owner(*this, c);
			pre += owner.pre;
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
			rawEm[c] = Em{v.big ? "ys::clone(" + t + ")" : t, v.k, v.big, v.ty ? v.ty : c->sty};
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
bool Emitter::aliasChangedAfter(const std::string &key, Expr *v, const std::vector<Stmt *> *body) {
	if (!body && (!cur || !cur->f)) return false;
	if (!body) body = &cur->f->body;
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
	auto indexed = [&](Stmt *st) -> Expr * { // `s[0] = "x"`: also a change in place
		if (st->type != StmtType::ASSIGN || static_cast<AssignStmt *>(st)->target->type != ExprType::INDEX) return nullptr;
		Expr *b = static_cast<IndexExpr *>(static_cast<AssignStmt *>(st)->target)->base;
		std::string k = b->sty && b->sty->k == TK::Str ? aliasKey(b) : std::string();
		return !k.empty() && keysMeet(k, key) ? b : nullptr;
	};
	auto after = [&](Expr *y) { return std::make_pair(y->line, y->col) > std::make_pair(v->line, v->col); };
	visitStmts(*body, [&](Stmt *st) {
		if (Expr *b = indexed(st)) if (after(b)) later = true;
		if (later || !(st->type == StmtType::WHILE || st->type == StmtType::DO_WHILE || st->type == StmtType::FOR || st->type == StmtType::FOR_EACH)) return;
		bool has = false, rebound = false; // rebound: the receiver is a new value in every pass (the loop variable, a `let` in the body), so a held result cannot meet a change of the next pass
		int n = 0;
		std::string root = key.substr(0, key.find_first_of(".["));
		if (st->type == StmtType::FOR_EACH) {
			auto *fe = static_cast<ForEachStmt *>(st);
			for (size_t i = 0; i < fe->loopVars.size(); i++) if (fe->loopVars[i] == root && !(i < fe->isRef.size() && fe->isRef[i])) rebound = true;
		}
		visitStmt(st, [&](Stmt *b) { if (b->type == StmtType::LET && static_cast<LetStmt *>(b)->name == root) rebound = true; if (indexed(b)) n++; }, [&](Expr *y) { if (y == v) has = true; if (site(y)) n++; });
		if (has && n > 0 && !rebound) later = true;
	}, [&](Expr *y) { if (site(y) && !inside.count(y) && after(y)) later = true; });
	return later;
}

// a result that is the receiver itself, stored where the VM keeps it as that very object (a list / tuple / dict element, an element or field assigned): the native
// store copies, so a later change of the receiver would show in the VM only. Refused when the function changes the same place twice or in a loop.
// `xs.sort()`, `rows.first()`, `sorted(rows)[0]`: a list, dict or set that something else holds as well
bool Emitter::sharedResult(Expr *x) {
	if (!x->sty || (x->sty->k != TK::List && x->sty->k != TK::Dict && x->sty->k != TK::Set)) return false;
	return (x->type == ExprType::METHOD_CALL && aliasOf(x).kind) || ((x->type == ExprType::METHOD_CALL || x->type == ExprType::INDEX) && handsOut(x));
}

void Emitter::aliasStore(Expr *v) {
	if (!v || v->type != ExprType::METHOD_CALL) return;
	AliasIn a = aliasOf(v);
	if (!a.kind) return;
	if (aliasChangedAfter(a.key, v)) unsup("the result of an in-place change of `" + a.key + "` stored in a collection or field while the function changes `" + a.key + "` again (the VM returns the receiver itself, so the stored value follows later changes)", v->line, v->col);
}

namespace {
bool holdsStr(TypeP t) {
	if (!t) return true;
	if (t->k == TK::Union) return std::any_of(t->args.begin(), t->args.end(), [](TypeP a) { return holdsStr(a); });
	return t->k == TK::Str || t->k == TK::Any || t->k == TK::Invalid;
}
typedef std::set<std::string> Places;
// the container types in `t` whose own slots hold strings, as places (a set copies what is put into it)
void strSlots(TypeP t, Places &out) {
	if (!t) return;
	if ((t->k == TK::List || t->k == TK::Dict || t->k == TK::Tuple || t->k == TK::Vector) && std::any_of(t->args.begin(), t->args.end(), [](TypeP a) { return holdsStr(a); })) out.insert("c:" + t->str());
	for (TypeP a : t->args) strSlots(a, out);
}
bool strListT(TypeP t) { return t && t->k == TK::List && t->args.size() == 1 && t->args[0]->k == TK::Str; }
} // namespace

// The VM puts the very string of a variable, element or field into a list, tuple, dict or field, so a later in-place change (`s.append(..)`, `s[0] = ..`) shows in both; a native tuple, dict or
// field holds a copy of its own (only the elements of a list[str] are shared cells). Places are joined where the VM shares a string between them: variables of a function, the slots of a
// container type, the fields of a name. A store that copies is refused when a string that can be the same one is changed in place somewhere.
void Emitter::checkStrCells(const std::vector<Stmt *> &program) {
	struct Unit { const std::vector<Stmt *> *body; std::set<std::string> own; };
	struct Store { Expr *v; Places from; std::string any; bool shared; const Unit *u; };
	std::map<std::string, std::string> up;
	std::function<std::string(const std::string &)> root = [&](const std::string &x) { auto it = up.find(x); return it == up.end() || it->second == x ? x : it->second = root(it->second); };
	auto join = [&](const Places &p, const std::string &x) { for (auto &a : p) up[root(a)] = root(x); };
	std::vector<Store> stores;
	std::map<std::string, Places> compVars; // a comprehension variable is the element itself
	std::set<const Expr *> shown; // literals that are only printed: nothing can change their strings any more (strict_emit_alias.cpp aliasEmit orders the operands)
	std::function<void(Expr *)> show = [&](Expr *x) {
		if (!x || !(x->type == ExprType::LIST || x->type == ExprType::TUPLE || x->type == ExprType::DICT)) return;
		shown.insert(x);
		sw::kids(x, show);
	};
	Places changed, hard; // places changed in place; variables something outside their function can change (globals, captures, references)
	std::deque<Unit> units; // (its elements stay where they are)
	Unit *u = nullptr;
	std::function<void(Expr *, Places &)> places = [&](Expr *x, Places &p) { // where the string that `x` hands over may live
		if (!x || !holdsStr(x->sty)) return;
		switch (x->type) {
		case ExprType::VAR: {
			const std::string &n = static_cast<VarExpr *>(x)->name;
			auto it = compVars.find(n);
			if (it != compVars.end()) p.insert(it->second.begin(), it->second.end());
			if (it == compVars.end() || u->own.count(n)) { p.insert("v:" + n); if (!u->own.count(n)) hard.insert("v:" + n); }
			break;
		}
		case ExprType::INDEX: if (TypeP t = static_cast<IndexExpr *>(x)->base->sty) if (t->k != TK::Str) strSlots(t, p); break;
		case ExprType::GET: p.insert("f:" + static_cast<GetExpr *>(x)->name); break;
		case ExprType::OWNERSHIP: if (static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF) places(static_cast<OwnershipExpr *>(x)->expr, p); break;
		case ExprType::TERNARY: places(static_cast<TernaryExpr *>(x)->trueBranch, p); places(static_cast<TernaryExpr *>(x)->falseBranch, p); break;
		case ExprType::BINARY: { auto *b = static_cast<BinExpr *>(x); if (b->op == TokenType::AND || b->op == TokenType::OR) places(b->left, p), places(b->right, p); break; }
		case ExprType::CALL: { // `max(a, b)` hands over one of them
			auto *c = static_cast<CallExpr *>(x);
			if (x->res && x->res->kind == Resolved::Builtin && (c->name == "max" || c->name == "min")) for (Expr *a : c->args) { places(a, p); strSlots(a->sty, p); }
			break;
		}
		case ExprType::METHOD_CALL: {
			auto *m = static_cast<MethodCallExpr *>(x);
			if (!m->res || m->res->kind != Resolved::BuiltinMethod || !m->object->sty) break;
			if (m->object->sty->k == TK::Str) { if (aliasMutKind(m)) places(m->object, p); break; }
			if (m->method == "join" || m->method == "to_string") break;
			strSlots(m->object->sty, p); // `d.get(k, a)`, `xs.pop()`
			for (Expr *a : m->args) places(a, p);
			break;
		}
		default: break;
		}
	};
	auto put = [&](Expr *v, const std::string &to, bool cells) { // `v` stored in a slot of `to`; cells: the slots are the shared cells of a list[str]
		Places p;
		places(v, p);
		if (p.empty()) return;
		if (v->type == ExprType::OWNERSHIP) { join(p, to); return; } // `[@s[0]]`: a reference on purpose, built as one
		bool shared = cells && v->sty && v->sty->k == TK::Str && (v->type == ExprType::VAR || v->type == ExprType::GET || (v->type == ExprType::INDEX && strListT(static_cast<IndexExpr *>(v)->base->sty)));
		join(p, to);
		stores.push_back({v, p, to, shared, u});
	};
	auto slots = [&](TypeP t, const std::function<void(const std::string &)> &f) { if (!t || t->k == TK::Set) return; Places p; TypeP own = t; if (std::any_of(own->args.begin(), own->args.end(), [](TypeP a) { return holdsStr(a); })) f("c:" + t->str()); };
	auto pour = [&](Expr *from, Places src, TypeP to) { // the strings of one container handed to another: `tuple(xs)`, `d.values()`, `xs + ys`
		Places dst;
		strSlots(to, dst);
		if (src.empty() || dst.empty()) return;
		for (auto &d : dst) join(src, d);
		src.insert(dst.begin(), dst.end());
		if (src.size() > 1 || !strListT(to)) stores.push_back({from, src, *dst.begin(), false, u});
	};
	auto mark = [&](Expr *x, bool out) {
		Places p;
		places(x, p);
		for (auto &a : p) { changed.insert(a); if (out && a[0] == 'v') hard.insert(a); }
	};
	std::function<void(const std::vector<Stmt *> &, const std::vector<ParamSpec> *)> scan = [&](const std::vector<Stmt *> &body, const std::vector<ParamSpec> *ps) {
		Unit *before = u;
		units.push_back({&body, {}});
		u = &units.back();
		if (ps) for (auto &q : *ps) { u->own.insert(q.name); if (q.mode == CopyMode::REF && holdsStr(q.sty)) hard.insert("v:" + q.name); }
		if (before) visitStmts(body, [&](Stmt *st) { // a top-level name belongs to no function
			if (st->type == StmtType::LET) u->own.insert(static_cast<LetStmt *>(st)->name);
			else if (st->type == StmtType::MULTI_LET) for (auto &n : static_cast<MultiLetStmt *>(st)->names) u->own.insert(n);
			else if (st->type == StmtType::FOR_EACH) for (auto &n : static_cast<ForEachStmt *>(st)->loopVars) u->own.insert(n);
		}, [](Expr *) {});
		visitStmts(body, [&](Stmt *st) {
			switch (st->type) {
			case StmtType::FUNC: scan(static_cast<FuncStmt *>(st)->body, &static_cast<FuncStmt *>(st)->params); break;
			case StmtType::CLASS: { auto *c = static_cast<ClassStmt *>(st); for (auto *bd : {&c->publicBody, &c->privateBody, &c->protectedBody}) scan(*bd, nullptr); break; }
			case StmtType::LET: { auto *l = static_cast<LetStmt *>(st); if (l->name.rfind("self.", 0) == 0) put(l->value, "f:" + l->name.substr(5), false); break; }
			case StmtType::ASSIGN: {
				auto *a = static_cast<AssignStmt *>(st);
				if (a->target->type == ExprType::INDEX) {
					Expr *b = static_cast<IndexExpr *>(a->target)->base;
					if (b->sty && b->sty->k == TK::Str) mark(b, false);
					else if (a->op == TokenType::ASSIGN) slots(b->sty, [&](const std::string &to) { put(a->value, to, strListT(b->sty)); /* a dict key is copied (27 Dec 2026): nothing shares it */ });
				} else if (a->target->type == ExprType::GET && a->op == TokenType::ASSIGN) put(a->value, "f:" + static_cast<GetExpr *>(a->target)->name, false);
				break;
			}
			case StmtType::FOR_EACH: {
				auto *f = static_cast<ForEachStmt *>(st);
				for (size_t i = 0; i < f->loopVars.size(); i++) if (i < f->isRef.size() && f->isRef[i]) { // `for @x in xs`
					Places p;
					for (Expr *c : f->collections) strSlots(c->sty, p);
					join(p, "v:" + f->loopVars[i]);
					hard.insert("v:" + f->loopVars[i]);
				}
				break;
			}
			default: break;
			}
		}, [&](Expr *x) {
			if (x->type == ExprType::FSTRING || (x->type == ExprType::CALL && isPrintFn(static_cast<CallExpr *>(x)->name))) sw::kids(x, show);
			if (shown.count(x)) return;
			switch (x->type) {
			case ExprType::LAMBDA: scan(static_cast<LambdaExpr *>(x)->body, &static_cast<LambdaExpr *>(x)->params); break;
			case ExprType::LIST: slots(x->sty, [&](const std::string &to) { for (Expr *e : static_cast<ListExpr *>(x)->elements) put(e, to, strListT(x->sty)); }); break;
			case ExprType::TUPLE: slots(x->sty, [&](const std::string &to) { for (Expr *e : static_cast<TupleExpr *>(x)->elements) put(e, to, false); }); break;
			case ExprType::DICT: slots(x->sty, [&](const std::string &to) { for (auto &kv : static_cast<DictExpr *>(x)->items) { put(kv.second, to, false); } /* the keys are copied (27 Dec 2026) */ }); break;
			case ExprType::SPREAD: { Places p; strSlots(static_cast<SpreadExpr *>(x)->expr->sty, p); pour(x, p, static_cast<SpreadExpr *>(x)->expr->sty); break; }
			case ExprType::COMPREHENSION: {
				auto *c = static_cast<CompExpr *>(x);
				if (c->iterable) strSlots(c->iterable->sty, compVars[c->varName]);
				for (auto &cl : c->rest) if (cl.iterable) strSlots(cl.iterable->sty, compVars[cl.var]);
				slots(x->sty, [&](const std::string &to) { put(c->expression, to, strListT(x->sty)); put(c->valueExpr, to, false); });
				break;
			}
			case ExprType::BINARY: {
				auto *b = static_cast<BinExpr *>(x);
				if (b->op == TokenType::PLUS) for (Expr *s : {b->left, b->right}) { Places p; strSlots(s->sty, p); pour(s, p, x->sty); }
				break;
			}
			case ExprType::INDEX: { auto *i = static_cast<IndexExpr *>(x); if (i->index->type == ExprType::RANGE || i->index->type == ExprType::SLICE) { Places p; strSlots(i->base->sty, p); pour(x, p, x->sty); } break; }
			case ExprType::OWNERSHIP: if (static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF) mark(static_cast<OwnershipExpr *>(x)->expr, true); break;
			case ExprType::CALL: case ExprType::METHOD_CALL: {
				const std::vector<Expr *> &args = x->type == ExprType::CALL ? static_cast<CallExpr *>(x)->args : static_cast<MethodCallExpr *>(x)->args;
				if (x->res && x->res->decl) { // `f(s)` of `f(@s: str)`
					for (size_t i = 0; i < args.size() && i < x->res->decl->params.size(); i++) if (x->res->decl->params[i].mode == CopyMode::REF) mark(args[i], true);
				} else if (x->res && x->res->kind == Resolved::FunctionValue) { for (Expr *a : args) if (a->type != ExprType::VAR) mark(a, true); }
				if (!x->res || (x->res->kind != Resolved::Builtin && x->res->kind != Resolved::BuiltinMethod)) break;
				Places p;
				for (Expr *a : args) strSlots(a->sty, p);
				if (x->type == ExprType::CALL) { pour(x, p, x->sty); break; }
				auto *m = static_cast<MethodCallExpr *>(x);
				TypeP rt = m->object->sty;
				if (!rt) break;
				if (rt->k == TK::Str) {
					if (!aliasMutKind(m)) break;
					Expr *r = m->object;
					while (r->type == ExprType::METHOD_CALL) r = static_cast<MethodCallExpr *>(r)->object;
					if (r->type == ExprType::INDEX && static_cast<IndexExpr *>(r)->base->sty && static_cast<IndexExpr *>(r)->base->sty->k == TK::Tuple) unsup("a string of a tuple changed in place (the VM's elements of a tuple are const)", x->line, x->col);
					mark(m->object, false);
					break;
				}
				static const std::set<std::string> reads = {"contains", "count", "index", "find", "has", "remove", "discard", "join", "get", "pop"};
				if (!reads.count(m->method)) {
					slots(rt, [&](const std::string &to) { for (Expr *a : args) put(a, to, strListT(rt)); });
					pour(x, p, rt);
				}
				Places q;
				strSlots(rt, q);
				if (m->method != "map") pour(x, q, x->sty);
				break;
			}
			default: break;
			}
		});
		u = before;
	};
	scan(program, nullptr);
	listStrChanged = false; // is any text that a list[str] holds (or that is joined with one) changed in place? (gFieldInitOk)
	{
		Places cRoots;
		for (auto &kv : up) { if (kv.first.compare(0, 2, "c:") == 0) cRoots.insert(root(kv.first)); if (kv.second.compare(0, 2, "c:") == 0) cRoots.insert(root(kv.second)); }
		for (auto &c : changed) if (c.compare(0, 2, "c:") == 0 || cRoots.count(root(c))) listStrChanged = true;
	}
	if (changed.empty()) return;
	auto live = [&](const Store &s, const std::string &p) { return changed.count(p) && (p[0] != 'v' || hard.count(p) || aliasChangedAfter(p.substr(2), s.v, s.u->body)); };
	Places hot; // the groups of places in which a string is changed while another place may hold it
	for (auto &c : changed) if (c[0] != 'v' || hard.count(c)) hot.insert(root(c));
	const Places outside = hot; // without the changes of a function's own variable
	for (auto &s : stores) for (auto &p : s.from) if (p[0] == 'v' && live(s, p)) hot.insert(root(p));
	for (auto &s : stores) {
		if (s.shared) continue;
		bool own = s.from.size() == 1 && (*s.from.begin())[0] == 'v' && !hard.count(*s.from.begin()); // one variable of this function: only its own changes, or those through a container, reach the string
		if (own ? live(s, *s.from.begin()) || outside.count(root(*s.from.begin())) : hot.count(root(s.any)))
			unsup("a string that something else holds stored in a tuple, dict, field or another list while a string of that kind is changed in place (the VM shares it)", s.v->line, s.v->col);
	}
}

} // namespace ysemit
