// Strict native backend, storage A (30 Dec 2026): classes whose objects are held in place (`ys::held<C>`) instead of behind a counted handle (`ys::op<C>`).
// A small object that never changes after its constructor and is never tested for identity cannot be told from a copy of it, so the object itself stands where its
// handle would: in a variable, a field, an element of a list. No allocation, no reference count, no jump to another cache line.
// The rule is a whitelist over the whole program (the main file and every module): a use of the class that is not known here keeps the handle.
// YS_NO_VALUES=1 switches it off, YS_VALUES_LOG=1 prints for each class why it is or is not held in place.
#include "strict_emit_internal.hpp"
#include "ylang/str_twins.hpp"
#include <cstdio>

namespace ysemit {

std::set<std::string> gValCls; // the classes held in place
std::set<std::string> gValOpt; // those of them a `C | None` type names: their place needs a flag
bool gNoValues = false;

static const size_t kMaxValueBytes = 64; // above this a copy costs more than the count it saves

// methods of a list / dict / tuple that move, read or order whole elements and never look at which object an element is
static bool moverMethod(const std::string &m) {
	static const std::set<std::string> r = {"append", "insert", "pop", "clear", "reverse", "reversed", "copy", "to_list", "extend", "length", "is_empty", "first", "last", "get", "keys", "values", "items", "has", "map", "filter", "select", "reject", "each",
	                                        "sort", "sorted", "sort_by", "sorted_by", "find", "find_index", "any", "all", "none", "reduce", "fold"};
	return r.count(m) > 0;
}
// those that compare elements with `===`
static bool equalMethod(const std::string &m) { return m == "contains" || m == "index" || m == "count" || m == "remove"; }

// hooks that make an object more than its fields, or change it in place
static bool plainHook(const std::string &n) {
	static const std::set<std::string> bad = {"__destruct__", "__copy__", "__clone__", "__ref__", "__put__", "__delete__", "__increment__", "__decrement__", "__advance__", "__traverse__", "__missing__", "__not_missing__", "__plus_eq__", "__minus_eq__",
	                                          "__times_eq__", "__divide_eq__", "__int_divide_eq__", "__modulo_eq__", "__power_eq__", "__and_equals__", "__or_equals__", "__xor_equals__", "__shl_equals__", "__shr_equals__"};
	return !bad.count(n);
}

bool Emitter::valDeep(CInfo &ci) {
	for (LetStmt *l : allFields(ci)) if (kindOf(l->sty) == K::O) { const std::string &n = classOfType(l->sty)->name; if (!gValCls.count(n) || valDeep(classes[n])) return true; }
	return false;
}

void Emitter::computeValueClasses(const std::vector<Stmt *> &program) {
	gValCls.clear();
	gValOpt.clear();
	if (gNoValues || getenv("YS_NO_VALUES")) return;
	const bool log = getenv("YS_VALUES_LOG") != nullptr;
	std::set<std::string> cand, opt, written, eq; // written: a field may change after the constructor; eq: compared field by field somewhere
	std::map<std::string, std::string> why;
	auto drop = [&](const std::string &c, const std::string &reason, int line = 0) { if (cand.erase(c)) why[c] = reason + (line ? " (line " + std::to_string(line) + ")" : ""); };
	std::function<void(TypeP, std::set<std::string> &)> names = [&](TypeP t, std::set<std::string> &out) { // every class a type mentions
		if (!t) return;
		if (t->k == TK::Class || t->k == TK::ClassObj) out.insert(t->name);
		for (TypeP a : t->args) names(a, out);
		names(t->ret, out);
	};
	auto dropAll = [&](TypeP t, const std::string &reason, int line = 0) { std::set<std::string> s; names(t, s); for (auto &c : s) drop(c, reason, line); };
	auto everything = [&](const std::string &reason, int line) { for (const std::string &c : std::set<std::string>(cand)) drop(c, reason, line); };
	auto equal = [&](TypeP t) { names(t, eq); };
	auto objOf = [&](Expr *x) -> const SType * { return x && x->sty ? classOfType(x->sty) : nullptr; }; // the class when x is an object (or None)

	// ---- the class itself
	std::set<std::string> single; // classes without relatives
	for (CInfo *ci : classOrder) {
		bool kin = !ci->parents.empty() || !ci->errRoot.empty() || ci->fam;
		for (CInfo *o : classOrder) if (o != ci && std::find(o->parents.begin(), o->parents.end(), ci) != o->parents.end()) kin = true;
		if (!kin) single.insert(ci->name);
	}
	auto hooksOk = [&](const CInfo &ci) { for (FuncStmt *f : ci.methods) if (isHookName(f->name) && !plainHook(f->name)) return false; return true; };
	for (CInfo *ci : classOrder) {
		cand.insert(ci->name);
		if (!single.count(ci->name)) drop(ci->name, "has a parent or a child class");
		else if (!ci->decl || !ci->decl->ffiKey.empty()) drop(ci->name, "an extern struct");
		else if (!ci->statics.empty()) drop(ci->name, "has static fields");
		else if (trackedOwners.count(ci->name)) drop(ci->name, "a field may be missing");
		else if (!hooksOk(*ci)) drop(ci->name, "has a hook that acts on the object");
		else if (allFields(*ci).empty()) drop(ci->name, "has no fields");
		else for (LetStmt *l : allFields(*ci)) if (l->isWeak || dupField.count(l) || l->name.compare(0, 5, "self.") != 0 || !l->sty) drop(ci->name, "field " + l->name);
	}

	// ---- every type and every use in the program
	std::function<void(TypeP, int)> type = [&](TypeP t, int line) {
		if (!t) return;
		if (isStackArray(t) || isSpan(t) || isBitset(t) || isOrdered(t)) { for (TypeP a : t->args) dropAll(a, "an element of " + t->str(), line); return; }
		switch (t->k) {
		case TK::Class:
			if (t->name == "object") everything("the type object is used", line);
			for (TypeP a : t->args) dropAll(a, "part of " + t->str(), line); // tasks, channels, locks
			return;
		case TK::Union:
			if (const SType *c = classOfType(t)) { opt.insert(c->name); return; }
			for (TypeP a : t->args) dropAll(a, "a member of " + t->str(), line);
			return;
		case TK::List: case TK::Tuple: for (TypeP a : t->args) type(a, line); return;
		case TK::Dict: if (t->args.size() == 2) { dropAll(t->args[0], "a dict key", line); type(t->args[1], line); } return;
		case TK::Func: for (TypeP a : t->args) type(a, line); type(t->ret, line); return;
		case TK::ClassObj: return; // (looked at where it is used)
		case TK::Any: if (t->name != "super") return; return;
		default: for (TypeP a : t->args) dropAll(a, "part of " + t->str(), line); return;
		}
	};
	struct Ctx { std::string cls; bool ctor = false, inner = false; }; // inner: in a closure or a nested function, which runs later
	std::set<const Expr *> selfOk, clsOk; // `self` of `self.f`; the class name of `x is C`
	auto isSelfVar = [](Expr *x) { return x && x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == "self"; };
	auto hasField = [&](const std::string &c, const std::string &n) { auto it = classes.find(c); if (it != classes.end()) for (LetStmt *l : allFields(it->second)) if (l->name == "self." + n) return true; return false; };
	auto refTo = [&](Expr *e, int line) { // a reference to the place e is handed out: an object in it is not a value any more, a field may be written
		if (const SType *c = objOf(e)) drop(c->name, "a reference to an object", line);
		for (; e; e = e->type == ExprType::INDEX ? static_cast<IndexExpr *>(e)->base : static_cast<GetExpr *>(e)->object) {
			if (e->type == ExprType::GET) { if (const SType *c = objOf(static_cast<GetExpr *>(e)->object)) written.insert(c->name); }
			else if (e->type != ExprType::INDEX) break;
		}
	};
	auto store = [&](Expr *t, const Ctx &cx, int line) { // t is assigned to
		for (Expr *e = t; e; e = e->type == ExprType::INDEX ? static_cast<IndexExpr *>(e)->base : nullptr) {
			if (e->type == ExprType::GET) {
				Expr *o = static_cast<GetExpr *>(e)->object;
				const SType *c = objOf(o);
				if (!c) { if (!o->sty || o->sty->k == TK::Any) everything("a store into something without a type", line); return; }
				if (cx.ctor && !cx.inner && c->name == cx.cls && isSelfVar(o)) return; // the constructor fills its own object
				written.insert(c->name);
				return;
			}
			if (e->type != ExprType::INDEX) return;
		}
	};
	std::function<void(const std::vector<Stmt *> &, const Ctx &)> body;
	std::function<void(Expr *, const Ctx &)> tree;
	auto fn = [&](const std::vector<ParamSpec> &ps, TypeP ret, bool retRef, bool cached, const std::vector<CaptureSpec> &caps, const std::vector<Stmt *> &b, const Ctx &cx, int line) {
		for (const ParamSpec &p : ps) {
			type(p.sty, line);
			if (p.mode == CopyMode::REF && p.sty && classOfType(p.sty)) dropAll(p.sty, "a reference parameter", line);
			if (p.isVariadic || p.isKwargs || cached) dropAll(p.sty, cached ? "a parameter of a cached function" : "a collecting parameter", line);
			if (p.defaultValue) tree(p.defaultValue, cx);
		}
		type(ret, line);
		if (retRef || cached) dropAll(ret, "the result of a function that returns a reference or is cached", line);
		std::set<std::string> byRef;
		bool all = false;
		for (const CaptureSpec &c : caps) if (c.mode == CopyMode::REF) { if (c.wildcard) all = true; else byRef.insert(c.name); }
		if (all || !byRef.empty()) {
			std::function<void(Expr *)> ef = [&](Expr *x) {
				if (x->type == ExprType::VAR && (all || byRef.count(static_cast<VarExpr *>(x)->name))) if (const SType *c = objOf(x)) drop(c->name, "captured by reference", x->line);
				if (x->type == ExprType::LAMBDA) visitStmts(static_cast<LambdaExpr *>(x)->body, [](Stmt *) {}, ef);
			};
			visitStmts(b, [](Stmt *) {}, ef);
		}
		body(b, cx);
	};
	auto argVal = [](Expr *a) { return a && a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON && static_cast<BinExpr *>(a)->left ? static_cast<BinExpr *>(a)->right : a; };
	auto expr = [&](Expr *x, const Ctx &cx) {
		type(x->sty, x->line);
		const Resolved *r = x->res;
		if ((x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL) && r && r->decl) { // `f(v.x)` with a parameter `@n`: a reference without the sign
			const auto &as = x->type == ExprType::CALL ? static_cast<CallExpr *>(x)->args : static_cast<MethodCallExpr *>(x)->args;
			std::vector<const FuncStmt *> ds{r->decl}; // every method the call can reach
			if (x->type == ExprType::METHOD_CALL) for (CInfo *ci : classOrder) for (FuncStmt *f : ci->methods) if (f->name == r->decl->name) ds.push_back(f);
			bool plain = true; // argument i is parameter i
			for (Expr *a : as) if (argVal(a) != a || a->type == ExprType::SPREAD) plain = false;
			for (const FuncStmt *d : ds) for (auto &p : d->params) if (p.isVariadic || p.isKwargs) plain = false;
			for (size_t i = 0; i < as.size(); i++)
				if (std::any_of(ds.begin(), ds.end(), [&](const FuncStmt *d) { return plain ? i < d->params.size() && d->params[i].mode == CopyMode::REF : std::any_of(d->params.begin(), d->params.end(), [](const ParamSpec &p) { return p.mode == CopyMode::REF; }); })) refTo(argVal(as[i]), x->line);
		}
		switch (x->type) {
		case ExprType::VAR: {
			auto *v = static_cast<VarExpr *>(x);
			if (v->name == "self" && !cx.cls.empty()) {
				if (cx.inner) drop(cx.cls, "self in a closure", x->line);
				else if (cx.ctor && !selfOk.count(x)) drop(cx.cls, "self handed out by the constructor", x->line);
			}
			if (x->sty && x->sty->k == TK::ClassObj && !clsOk.count(x)) drop(x->sty->name.empty() ? v->name : x->sty->name, "the class as a value", x->line);
			if (v->isTy && v->isTy->k != TK::Class) dropAll(v->isTy, "a type test on a container", x->line);
			break;
		}
		case ExprType::OWNERSHIP: {
			auto *o = static_cast<OwnershipExpr *>(x);
			if (o->mode == CopyMode::REF) refTo(o->expr, x->line);
			break;
		}
		case ExprType::INC_DEC: {
			Expr *e = static_cast<IncDecExpr *>(x)->expr;
			if (const SType *c = objOf(e)) drop(c->name, "++ or --", x->line);
			store(e, Ctx(), x->line);
			break;
		}
		case ExprType::BINARY: {
			auto *b = static_cast<BinExpr *>(x);
			if (!b->left || !b->right) break;
			TypeP lt = b->left->sty, rt = b->right->sty;
			switch (b->op) {
			case TokenType::IS: case TokenType::IS_NOT:
				if (b->right->type == ExprType::VAR && (static_cast<VarExpr *>(b->right)->isSpec || (rt && rt->k == TK::ClassObj))) { clsOk.insert(b->right); break; }
				if ((lt && lt->k == TK::None) || (rt && rt->k == TK::None)) break;
				dropAll(lt, "an identity test", x->line);
				dropAll(rt, "an identity test", x->line);
				break;
			case TokenType::IS_IN: case TokenType::IS_NOT_IN: equal(lt); equal(rt); break;
			case TokenType::STRICT_EQ: case TokenType::STRICT_NEQ: {
				if ((lt && lt->k == TK::None) || (rt && rt->k == TK::None)) break;
				const std::string hook = b->op == TokenType::STRICT_EQ ? "__identical__" : "__distinct__"; // the class's own answer: identity plays no part
				auto it = lt && lt->k == TK::Class ? classes.find(lt->name) : classes.end();
				if (it != classes.end() && std::any_of(it->second.methods.begin(), it->second.methods.end(), [&](FuncStmt *f) { return f->name == hook; })) break;
				equal(lt);
				equal(rt);
				break;
			}
			default: break;
			}
			break;
		}
		case ExprType::CALL: {
			auto *c = static_cast<CallExpr *>(x);
			if (c->name == "obj" && !cx.cls.empty()) drop(cx.cls, "obj(...)", x->line);
			static const std::set<std::string> okFn = {"length", "print", "println", "eprint", "eprintln", "string", "repr", "enumerate", "zip", "reversed", "typeof", "range"};
			if (c->callee || (r && r->decl) || (r && r->kind != Resolved::Builtin && r->kind != Resolved::ModuleFunction)) break; // the program's own code
			if (!(r && r->kind == Resolved::Builtin && okFn.count(r->name)) && c->name != "__format__") for (Expr *a : c->args) if (Expr *v = argVal(a)) dropAll(v->sty, "an argument of " + c->name, x->line);
			break;
		}
		case ExprType::METHOD_CALL: {
			auto *m = static_cast<MethodCallExpr *>(x);
			if (r && r->kind == Resolved::BuiltinMethod) {
				TypeP o = m->object->sty;
				if (o && o->k == TK::Str) {
					if (strMutatingMethod(m->method)) store(m->object, cx, x->line);
					break;
				}
				const bool box = o && (o->k == TK::List || o->k == TK::Dict || o->k == TK::Tuple);
				if (box && equalMethod(m->method)) { if (o->k != TK::Dict) equal(o); }
				else if (!(box && moverMethod(m->method))) {
					dropAll(o, "." + m->method + "()", x->line);
					for (Expr *a : m->args) if (Expr *v = argVal(a)) dropAll(v->sty, "an argument of ." + m->method + "()", x->line);
				}
			} else if (!r || (!r->decl && r->kind != Resolved::FunctionValue && r->kind != Resolved::Constructor && r->kind != Resolved::SuperCall)) {
				dropAll(m->object->sty, "." + m->method + "()", x->line);
				for (Expr *a : m->args) if (Expr *v = argVal(a)) dropAll(v->sty, "an argument of ." + m->method + "()", x->line);
			} else if (r->kind == Resolved::StaticMethod || r->kind == Resolved::UnboundMethod || r->kind == Resolved::BoundMethod) dropAll(m->object->sty, "a method called through the class", x->line);
			if (m->method == "__construct__") if (const SType *c = objOf(m->object)) drop(c->name, "the constructor called on an object", x->line);
			break;
		}
		case ExprType::GET: {
			auto *g = static_cast<GetExpr *>(x);
			if (const SType *c = objOf(g->object)) {
				if (!hasField(c->name, g->name)) drop(c->name, "reads ." + g->name, x->line); // a method as a value, reflection
				if (isSelfVar(g->object)) selfOk.insert(g->object);
			}
			break;
		}
		case ExprType::SET: for (Expr *e : static_cast<SetExpr *>(x)->elements) dropAll(e->sty, "a set element", x->line); break;
		case ExprType::LAMBDA: {
			auto *l = static_cast<LambdaExpr *>(x);
			Ctx in = cx;
			in.inner = true;
			fn(l->params, l->retSty, l->returnsRef, l->isCached, l->captures, l->body, in, x->line);
			break;
		}
		default: break;
		}
	};
	tree = [&](Expr *e, const Ctx &cx) { visit(e, [&](Expr *x) { expr(x, cx); }); };
	body = [&](const std::vector<Stmt *> &b, const Ctx &cx) {
		visitStmts(b, [&](Stmt *s) {
			switch (s->type) {
			case StmtType::LET: type(static_cast<LetStmt *>(s)->sty, s->line); if (static_cast<LetStmt *>(s)->isWeak) dropAll(static_cast<LetStmt *>(s)->sty, "a weak field", s->line); break;
			case StmtType::MULTI_LET: for (TypeP t : static_cast<MultiLetStmt *>(s)->stys) type(t, s->line); break;
			case StmtType::ASSIGN: store(static_cast<AssignStmt *>(s)->target, cx, s->line); break;
			case StmtType::MULTI_ASSIGN: for (Expr *t : static_cast<MultiAssignStmt *>(s)->targets) store(t, cx, s->line); break;
			case StmtType::DELETE: { Expr *t = static_cast<DeleteStmt *>(s)->target; if (t) { dropAll(t->sty, "delete", s->line); refTo(t, s->line); } break; }
			case StmtType::THROW: if (Expr *t = static_cast<ThrowStmt *>(s)->message) dropAll(t->sty, "throw", s->line); break;
			case StmtType::SWITCH: if (Expr *t = static_cast<SwitchStmt *>(s)->target) dropAll(t->sty, "switch", s->line); break;
			case StmtType::FOR_EACH: {
				auto *f = static_cast<ForEachStmt *>(s);
				for (size_t i = 0; i < f->varStys.size(); i++) {
					type(f->varStys[i], s->line);
					if (i < f->isRef.size() && f->isRef[i] && f->varStys[i] && classOfType(f->varStys[i])) dropAll(f->varStys[i], "a loop by reference", s->line);
				}
				for (size_t i = 0; i < f->isRef.size(); i++) if (f->isRef[i]) for (Expr *c : f->collections) refTo(c, s->line);
				for (Expr *c : f->collections) if (const SType *k = objOf(c)) drop(k->name, "a loop over the object", s->line);
				break;
			}
			case StmtType::FUNC: {
				auto *f = static_cast<FuncStmt *>(s);
				Ctx in = cx;
				in.inner = true;
				fn(f->params, f->retSty, f->returnsRef, f->isCached, f->captures, f->body, in, s->line);
				break;
			}
			default: break;
			}
		}, [&](Expr *x) { expr(x, cx); });
	};
	for (Stmt *st : program) {
		if (st->type == StmtType::CLASS) {
			auto *c = static_cast<ClassStmt *>(st);
			if (!c->typeParams.empty()) continue; // (the instances are classes of their own)
			for (auto *b : {&c->publicBody, &c->privateBody, &c->protectedBody})
				for (Stmt *ms : *b) {
					Ctx cx;
					cx.cls = c->name;
					if (ms->type != StmtType::FUNC) { body({ms}, cx); continue; }
					auto *f = static_cast<FuncStmt *>(ms);
					cx.ctor = f->name == "__construct__";
					fn(f->params, f->retSty, f->returnsRef, f->isCached, f->captures, f->body, cx, f->line);
				}
		} else if (st->type == StmtType::FUNC) {
			auto *f = static_cast<FuncStmt *>(st);
			if (!f->typeParams.empty()) continue;
			if (!f->ffiKey.empty()) { for (auto &p : f->params) dropAll(p.sty, "an extern function", f->line); dropAll(f->retSty, "an extern function", f->line); }
			fn(f->params, f->retSty, f->returnsRef, f->isCached, f->captures, f->body, Ctx(), f->line);
		} else body({st}, Ctx());
	}
	for (const std::string &c : written) drop(c, "a field is written after the constructor");

	// ---- the fields: scalars, other values, handles of objects that never change either
	for (bool more = true; more;) { // what a comparison of a container or an object reaches
		more = false;
		for (const std::string &n : std::set<std::string>(eq)) {
			auto it = classes.find(n);
			if (it == classes.end()) continue;
			const size_t before = eq.size();
			for (CInfo *b : it->second.mro) for (LetStmt *l : allFields(*b)) names(l->sty, eq);
			for (auto &kv : classes) for (CInfo *b : kv.second.mro) if (b->name == n) eq.insert(kv.first);
			more = more || eq.size() != before;
		}
	}
	std::map<std::string, int> fz; // 1: being looked at (a circle of frozen objects is frozen), 2: yes, 3: no
	std::function<bool(const std::string &)> frozen = [&](const std::string &n) {
		int &s = fz[n];
		if (s) return s != 3;
		s = 1;
		auto it = classes.find(n);
		bool ok = it != classes.end() && single.count(n) && !written.count(n) && !trackedOwners.count(n) && it->second.statics.empty() && hooksOk(it->second);
		if (ok) for (LetStmt *l : allFields(it->second)) {
			const K k = kindOf(l->sty);
			if (l->isWeak || !(k == K::I || k == K::F || k == K::B || k == K::S || k == K::FX || k == K::P || (k == K::O && classOfType(l->sty) && frozen(classOfType(l->sty)->name)))) ok = false;
		}
		fz[n] = ok ? 2 : 3;
		return ok;
	};
	for (bool more = true; more;) {
		more = false;
		std::map<std::string, size_t> size;
		std::function<size_t(const std::string &, int)> bytes = [&](const std::string &n, int depth) -> size_t { // 0: too big or a circle
			if (depth > 8) return 0;
			auto known = size.find(n);
			if (known != size.end()) return known->second;
			size_t sum = 0;
			for (LetStmt *l : allFields(classes[n])) {
				const K k = kindOf(l->sty);
				size_t b = k == K::B ? 1 : k == K::P ? 16 : 8;
				if (k == K::O && cand.count(classOfType(l->sty)->name)) { b = bytes(classOfType(l->sty)->name, depth + 1); if (!b) return 0; b += opt.count(classOfType(l->sty)->name) ? 8 : 0; }
				sum += b;
			}
			return size[n] = (sum + 7) / 8 * 8;
		};
		for (const std::string &c : std::set<std::string>(cand)) {
			const size_t before = cand.size();
			for (LetStmt *l : allFields(classes[c])) {
				const K k = kindOf(l->sty);
				const std::string f = l->name.substr(5) + ": " + l->sty->str();
				if (k == K::O && classOfType(l->sty) && l->sty->k != TK::Any) {
					const std::string &d = classOfType(l->sty)->name;
					if (!cand.count(d) && !frozen(d)) drop(c, "the object in field " + f + " can change");
				} else if (!(k == K::I || k == K::F || k == K::B || k == K::FX || k == K::P) || bigT(l->sty) || (k == K::P && hasMember(l->sty, TK::Str))) drop(c, "field " + f);
				else if (eq.count(c) && !(k == K::I || k == K::B) && !(k == K::FX && !fwIsFloat(fxK(l->sty))) && !(k == K::P && !hasMember(l->sty, TK::Float) && !(optInner(l->sty) && optInner(l->sty)->k == TK::Fixed)))
					drop(c, "compared field by field, and " + f + " may be nan"); // the VM looks at the identity first: an object with a nan is equal to itself
			}
			more = more || cand.size() != before;
		}
		if (more) continue;
		std::string big; // the smallest class that is too big goes first: what holds one of its objects then holds a handle
		size_t least = 0;
		for (const std::string &c : std::set<std::string>(cand)) {
			const size_t b = bytes(c, 0);
			if (!b) { drop(c, "holds itself"); more = true; }
			else if (b > kMaxValueBytes && (big.empty() || b < least)) { big = c; least = b; }
		}
		if (!more && !big.empty()) { drop(big, std::to_string(least) + " bytes"); more = true; }
	}
	gValCls = cand;
	for (const std::string &c : opt) if (cand.count(c)) gValOpt.insert(c);
	if (log) for (CInfo *ci : classOrder) fprintf(stderr, "value class %s: %s\n", ci->name.c_str(), cand.count(ci->name) ? (gValOpt.count(ci->name) ? "yes, with a flag" : "yes") : ("no: " + why[ci->name]).c_str());
}

// A tuple that holds lists is a value of the VM (K::TL): it can be printed, compared, kept in lists. One that only travels through a channel (`work.send((i, part))`, `for const m in work`,
// `m[1]`, `let i, part = m`) needs none of that: it is the C++ tuple ys::OT (K::TO) with the lists inside, no copy into VM objects and back, and its tasks may use every core.
std::set<std::string> gMsgTuples;
bool gNoMsgTuples = false;
void Emitter::computeMessageTuples(const std::vector<Stmt *> &program) {
	gMsgTuples.clear();
	if (gNoMsgTuples || getenv("YS_NO_MSG_TUPLES")) return;
	std::set<std::string> cand;
	std::set<const Expr *> ok; // the expressions of a candidate type in a place that is known
	auto isChan = [](TypeP t) { return t && t->k == TK::Class && t->name == "channel" && t->args.size() == 1; };
	auto isMsg = [](TypeP t) { return t && t->k == TK::Tuple && kindOf(t) == K::TL && std::none_of(t->args.begin(), t->args.end(), [](TypeP a) { return a->k == TK::Dict; }); };
	auto recv = [&](Expr *x) { return x && x->type == ExprType::METHOD_CALL && static_cast<MethodCallExpr *>(x)->method == "recv" && static_cast<MethodCallExpr *>(x)->args.empty() && isChan(static_cast<MethodCallExpr *>(x)->object->sty); };
	std::function<void(TypeP)> away = [&](TypeP t) { // the type stands somewhere else: every tuple it mentions stays the VM's
		if (!t) return;
		if (isMsg(t)) cand.erase(t->str());
		if (isChan(t)) return;
		for (TypeP a : t->args) away(a);
		away(t->ret);
	};
	std::vector<std::pair<TypeP, const Expr *>> seen; // looked at once every candidate and every known place is known
	auto type = [&](TypeP t, const Expr *x = nullptr) { if (t) seen.push_back({t, x}); };
	std::function<void(const std::vector<Stmt *> &)> walk = [&](const std::vector<Stmt *> &b) {
		visitStmts(b, [&](Stmt *s) {
			if (s->type == StmtType::FUNC) { auto *f = static_cast<FuncStmt *>(s); for (auto &p : f->params) type(p.sty); type(f->retSty); walk(f->body); }
			else if (s->type == StmtType::CLASS) for (auto *c : {&static_cast<ClassStmt *>(s)->publicBody, &static_cast<ClassStmt *>(s)->privateBody, &static_cast<ClassStmt *>(s)->protectedBody}) walk(*c);
			else if (s->type == StmtType::LET) { auto *l = static_cast<LetStmt *>(s); if (l->isConst && isMsg(l->sty) && recv(l->value) && l->name.find('.') == std::string::npos) ok.insert(l->value); else type(l->sty); }
			else if (s->type == StmtType::MULTI_LET) {
				auto *l = static_cast<MultiLetStmt *>(s);
				for (TypeP t : l->stys) type(t);
				if (l->unpack && !l->values.empty() && l->values[0] && isMsg(l->values[0]->sty) && (recv(l->values[0]) || l->values[0]->type == ExprType::VAR)) ok.insert(l->values[0]);
			} else if (s->type == StmtType::FOR_EACH) {
				auto *f = static_cast<ForEachStmt *>(s);
				const bool one = f->collections.size() == 1 && f->loopVars.size() == 1 && isChan(f->collections[0]->sty) && !f->isConst.empty() && f->isConst[0];
				if (!one) for (Expr *c : f->collections) if (c && isChan(c->sty)) type(c->sty->args[0]);
				if (!one) for (TypeP t : f->varStys) type(t);
				if (f->collections.size() == 1 && f->loopVars.size() == 2 && f->collections[0] && f->collections[0]->type == ExprType::CALL && static_cast<CallExpr *>(f->collections[0])->name == "enumerate") ok.insert(f->collections[0]); // (walked by index, its pairs are never made)
			}
		}, [&](Expr *x) {
			if (x->type == ExprType::LAMBDA) { auto *l = static_cast<LambdaExpr *>(x); for (auto &p : l->params) type(p.sty); type(l->retSty); walk(l->body); return; }
			if (isChan(x->sty) && isMsg(x->sty->args[0])) cand.insert(x->sty->args[0]->str());
			if (x->type == ExprType::METHOD_CALL) { auto *m = static_cast<MethodCallExpr *>(x); if (m->method == "send" && m->args.size() == 1 && isChan(m->object->sty) && m->args[0]->type == ExprType::TUPLE) ok.insert(m->args[0]); }
			if (x->type == ExprType::INDEX) { auto *ix = static_cast<IndexExpr *>(x); if (isMsg(ix->base->sty) && ix->index->type == ExprType::NUMBER && (ix->base->type == ExprType::VAR || recv(ix->base))) ok.insert(ix->base); }
			type(x->sty, x);
		});
	};
	walk(program);
	for (auto &m : mods) walk(m.program);
	for (auto &s : seen) if (!ok.count(s.second)) away(s.first);
	gMsgTuples = std::move(cand);
}

// Does the body of a constructor give every field of `open` a value before it reads one, hands out `self` or returns?
static bool fillsAll(const std::vector<Stmt *> &body, std::set<std::string> open) {
	auto isSelf = [](const Expr *e) { return e && e->type == ExprType::VAR && static_cast<const VarExpr *>(e)->name == "self"; };
	for (Stmt *s : body) {
		if (open.empty()) return true;
		std::string field;
		const Expr *target = nullptr;
		if (s->type == StmtType::LET && static_cast<LetStmt *>(s)->name.compare(0, 5, "self.") == 0) field = static_cast<LetStmt *>(s)->name.substr(5);
		if (s->type == StmtType::ASSIGN) {
			auto *a = static_cast<AssignStmt *>(s);
			if (a->op == TokenType::ASSIGN && a->target->type == ExprType::GET && isSelf(static_cast<GetExpr *>(a->target)->object)) { target = a->target; field = static_cast<GetExpr *>(a->target)->name; }
		}
		bool ok = true;
		std::set<const Expr *> member; // `self` of `self.x`
		Emitter::visitStmt(s, [&](Stmt *x) { if (x->type == StmtType::RETURN) ok = false; }, [&](Expr *x) {
			if (x->type == ExprType::GET && isSelf(static_cast<GetExpr *>(x)->object)) {
				member.insert(static_cast<GetExpr *>(x)->object);
				if (x != target && open.count(static_cast<GetExpr *>(x)->name)) ok = false;
			} else if (x->type == ExprType::LAMBDA || (isSelf(x) && !member.count(x))) ok = false;
		});
		if (!ok) return false;
		open.erase(field);
	}
	return open.empty();
}

// May the next object of the class be built in a dead one (ys::Spare)? Its fields hold plain values: nothing with a destructor or an identity, nobody has a weak handle to it, and each
// constructor gives every field a value before anything can read one. Only a class with a list: the memory of its lists is what this saves.
bool Emitter::refills(CInfo &ci) {
	if (gValCls.count(ci.name) || ci.mro.size() != 1 || ci.skipSuper || !ci.errRoot.empty() || weakFamily.count(ci.name) || weakAnchors.count(ci.name) || trackedOwners.count(ci.name)) return false;
	for (CInfo *o : classOrder) if (o != &ci && isAncestor(&ci, o)) return false;
	for (FuncStmt *f : ci.methods) if (f->name == "__destruct__") return false;
	std::set<std::string> open;
	bool list = false;
	for (LetStmt *l : allFields(ci)) {
		const K k = kindOf(l->sty);
		const bool isL = k == K::LI || k == K::LF || k == K::LB || (k == K::G && deepScalarList(l->sty));
		if (l->isWeak || cellField(l->name.substr(5), l->sty) || !(isL || k == K::I || k == K::F || k == K::B || k == K::S)) return false;
		list = list || isL;
		open.insert(l->name.substr(5));
	}
	const std::vector<FuncStmt *> cts = effectiveCtors(&ci);
	if (!list || cts.empty()) return false;
	std::vector<Stmt *> first(ci.fields.begin(), ci.fields.end()); // the initialisers of the class run before the body
	for (FuncStmt *f : cts) {
		std::vector<Stmt *> body = first;
		body.insert(body.end(), f->body.begin(), f->body.end());
		if (!fillsAll(body, open)) return false;
	}
	return true;
}

} // namespace ysemit
