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

// what a function does with its `@n: str`: 1 = the place gets a new text (`n = ...`, `n += ...`), 2 = the text itself changes (`n.upper()`, `n[0] = c`: every place that shares it sees that).
// Handed on, captured or used by a nested function: both, as far as the program changes a text in place at all
int Emitter::textRefWrites(const FuncStmt *f, const std::string &n) {
	int r = 0;
	const int any = strAnyInPlace ? 3 : 1;
	auto isN = [&](Expr *e) { return e && e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == n; };
	if (handleRebound(f->body, n)) r |= 1;
	visitStmts(f->body, [&](Stmt *s) {
		if (s->type == StmtType::FUNC) r |= any;
		else if (s->type == StmtType::ASSIGN && static_cast<AssignStmt *>(s)->target->type == ExprType::INDEX && isN(static_cast<IndexExpr *>(static_cast<AssignStmt *>(s)->target)->base)) r |= 2;
	}, [&](Expr *x) {
		if (x->type == ExprType::LAMBDA || (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF && isN(static_cast<OwnershipExpr *>(x)->expr))) r |= any;
		if (x->type != ExprType::CALL && x->type != ExprType::METHOD_CALL) return;
		const std::vector<Expr *> &args = x->type == ExprType::CALL ? static_cast<CallExpr *>(x)->args : static_cast<MethodCallExpr *>(x)->args;
		const FuncStmt *d = x->res ? x->res->decl : nullptr;
		for (size_t i = 0; i < args.size(); i++) if (isN(args[i]) && (x->res && (x->res->kind == Resolved::FunctionValue || (d && i < d->params.size() && d->params[i].mode == CopyMode::REF)))) r |= any;
		if (x->type == ExprType::METHOD_CALL && strInPlaceMethod(static_cast<MethodCallExpr *>(x)->method)) {
			Expr *o = static_cast<MethodCallExpr *>(x)->object;
			while (o->type == ExprType::METHOD_CALL) o = static_cast<MethodCallExpr *>(o)->object; // `n.trim().upper()`
			if (isN(o)) r |= 2;
		}
	});
	return r;
}

// `d[k] = k.upper()`, `{k, k.upper()}`: on the VM the key is the text that is changed in place after it; here it would be a copy made before
void Emitter::keyKeepsText(Expr *key, const std::vector<Expr *> &later) {
	if (!key || key->type != ExprType::VAR || !key->sty || kindOf(key->sty) != K::S) return;
	std::vector<Stmt *> body;
	for (Expr *x : later) if (x) body.push_back(new ExprStmt(x));
	if (mutatedNames(body).count(static_cast<VarExpr *>(key)->name)) unsup("a text key that is changed in place in the same expression", key->line, key->col);
}

// `for c in s`, `let c = s[i]`: body never changes c, so c can name the shared text of one letter (ys::letter)
bool Emitter::letterStays(const std::vector<Stmt *> &body, const std::string &n) { return !handleRebound(body, n) && !mutatedNames(body).count(n); }
bool Emitter::staysInFrame(const std::vector<Stmt *> &body) {
	bool r = true;
	visitStmts(body, [&](Stmt *s) { if (s->type == StmtType::FUNC || s->type == StmtType::CLASS) r = false; }, [&](Expr *x) {
		if (x->type == ExprType::LAMBDA) r = false;
		if (x->type == ExprType::CALL && static_cast<CallExpr *>(x)->name.compare(0, 2, "__") == 0) r = false; // __spawn..., __thread_block
	});
	return r;
}

// parameter i of f is an object handle the function only reads, whatever happens to the object
bool Emitter::objParamOwn(const FuncStmt *f, size_t i) {
	if (i >= f->params.size()) return false;
	const ParamSpec &p = f->params[i];
	if (p.mode != CopyMode::SHALLOW || p.isVariadic || p.isKwargs || !p.sty || bigT(p.sty) || kindOf(p.sty) != K::O) return false;
	if (hookMentions(p.sty)) return false; // a __copy__ hook runs at every binding, a parameter is one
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

// speed/objects 2b: `for const s in xs` (or `for s in xs` when the body never rebinds s) over a list of objects binds s to the slot of the list (`const op<T> &`, no count change per element) when nothing the body runs can
// replace, add or remove a slot of a list that holds such objects. Everything the body stores (statements, in-place methods, the calls' write sets) is looked at by the
// type of the element: one that mentions the element handle type anywhere refuses. A program with native tasks refuses (another task runs at each loop turn).
// the classes whose instances another task can reach: the types of the globals (and the modules' globals), what their fields hold, their descendants; a Mutex / Channel / Atomic
// element type is an argument of the type and is found the same way. Any other object lives in one task (it crosses a task boundary as a copy).
const std::set<std::string> &Emitter::taskShared() {
	if (tsDone) return tsShared;
	tsDone = true;
	auto globals = [&](const std::vector<Stmt *> &prog) {
		for (Stmt *st : prog) {
			if (st->type == StmtType::LET) typeClasses(static_cast<LetStmt *>(st)->sty, tsShared);
			else if (st->type == StmtType::MULTI_LET) for (const SType *t : static_cast<MultiLetStmt *>(st)->stys) typeClasses(t, tsShared);
		}
	};
	globals(*progPtr);
	for (auto &m : mods) globals(m.program);
	for (bool more = true; more;) {
		more = false;
		for (const std::string &n : std::set<std::string>(tsShared)) {
			auto ci = classes.find(n);
			if (ci == classes.end()) continue;
			for (const CInfo *b : ci->second.mro) for (LetStmt *l : allFields(*b)) { std::set<std::string> fc; typeClasses(l->sty, fc); for (auto &x : fc) if (tsShared.insert(x).second) more = true; }
			for (auto &kv : classes) for (const CInfo *b : kv.second.mro) if (b->name == n && tsShared.insert(kv.first).second) more = true;
		}
	}
	return tsShared;
}

bool Emitter::loopElemStable(ForEachStmt *f, Expr *col) {
	if (getenv("YS_NO_BORROW") || f->varStys.empty() || !f->varStys.back() || f->varStys.size() != f->loopVars.size() || f->collections.size() != 1) return false;
	const std::string &var = f->loopVars.back(); // (`for i, x in enumerate(xs)`: x)
	if (handleRebound(f->body, var)) return false; // (a loop variable that is not const is a copy of the handle too: as long as the body never rebinds it, the slot does)
	if (gSpawnTicks) { // another task runs at each loop turn: the list must be one only this task can reach
		if (col->type == ExprType::VAR) { if (!localArg(col, K::LO)) return false; }
		else if (col->type == ExprType::GET) {
			Expr *o = static_cast<GetExpr *>(col)->object;
			const SType *oc = o->sty ? classOfType(o->sty) : nullptr;
			if (!oc || taskShared().count(oc->name)) return false;
			if (o->type != ExprType::VAR || (static_cast<VarExpr *>(o)->name != "self" && !localArg(o, kindOf(o->sty)))) return false;
		} else return false;
	}
	std::string et;
	try { et = cppT(f->varStys.back()); } catch (...) { return false; }
	if (et.compare(0, 7, "ys::op<") != 0 && et.compare(0, 9, "ys::held<") != 0) return false;
	auto mentions = [&](TypeP t) { if (!t) return true; try { return cppT(t).find(et) != std::string::npos; } catch (...) { return true; } };
	static const std::set<std::string> readOnly = {"length", "contains", "index", "count", "first", "last", "get", "copy", "slice", "join", "sum", "min", "max", "find", "is_empty", "to_list"};
	bool bad = false;
	auto look = [&](Expr *x) {
		if (x->type == ExprType::LAMBDA || x->type == ExprType::OWNERSHIP || x->type == ExprType::INC_DEC) bad = true;
		else if (x->sty && hookWrites(x->sty)) bad = true; // a hook runs where the text shows no call (`t === u`, `println(t)`) and may store into the list
		else if (x->type == ExprType::METHOD_CALL && x->res && x->res->kind == Resolved::BuiltinMethod && !readOnly.count(static_cast<MethodCallExpr *>(x)->method) && mentions(static_cast<MethodCallExpr *>(x)->object->sty)) bad = true;
	};
	auto part = compParts.find(f);
	if (part != compParts.end()) for (Expr *x : part->second) if (x) visit(x, look);
	visitStmts(f->body, [&](Stmt *st) {
		if (st->type == StmtType::ASSIGN) { Expr *t = static_cast<AssignStmt *>(st)->target; if (mentions(t->sty)) bad = true; if (t->type == ExprType::INDEX && mentions(static_cast<IndexExpr *>(t)->base->sty)) bad = true; }
		else if (st->type == StmtType::MULTI_ASSIGN) { for (Expr *t : static_cast<MultiAssignStmt *>(st)->targets) if (mentions(t->sty)) bad = true; }
		else if (st->type == StmtType::DELETE || st->type == StmtType::FUNC || st->type == StmtType::CLASS || st->type == StmtType::IMPORT) bad = true;
	}, look);
	if (bad) return false;
	// the write sets of the callees, computed as if no loop turn let another task run (the list was shown above to be one only this task can reach); kept apart from the
	// ordinary ones, which count every loop and call as a place where another task may store anything
	const bool ticks = gSpawnTicks;
	if (ticks) { gSpawnTicks = false; std::swap(directW, directWQ); std::swap(totalW, totalWQ); }
	Eff e = bodyEff(f);
	if (ticks) { gSpawnTicks = true; std::swap(directW, directWQ); std::swap(totalW, totalWQ); }
	if (e.all) return false;
	for (auto *set : {&e.t, &e.ip, &e.refT}) for (const std::string &x : *set) if (x.find(et) != std::string::npos) return false;
	return !rebinds(e, col, false);
}

// `self`, or a local handle that the statements `rest` never replace, and fields that are never written after the constructor: the object at the end of the path stays alive while `rest` runs
bool Emitter::lentPath(Expr *x, const std::vector<Stmt *> &rest) {
	for (; x->type == ExprType::GET; x = static_cast<GetExpr *>(x)->object) {
		auto *g = static_cast<GetExpr *>(x);
		const SType *oc = g->object->sty ? classOfType(g->object->sty) : nullptr;
		if (!oc || !classes.count(oc->name) || kindOf(g->object->sty) != K::O || !fieldFixed(g->name) || trackedF(g->object->sty, g->name) || weakF(g->object->sty, g->name)) return false;
	}
	if (x->type != ExprType::VAR) return false;
	const std::string &n = static_cast<VarExpr *>(x)->name;
	if (n == "self") return cur->cls != nullptr && cur->f->name != "__construct__";
	VarInfo *vi = find(n);
	return vi && vi->k == K::O && !vi->global && !vi->isAlias && !vi->boxed && !vi->dyn && !vi->eref && !vi->capBoxed && !vi->viaRef && !vi->refElem && !refNames.count(n) && !handleRebound(rest, n);
}

// Is the object `name` only looked into: numbers and texts of its fields (or of objects in them) are read and methods run that do not care whether they run on a const object?
// Then nobody asks for the const mark of its handle.
bool Emitter::constUnread(const std::vector<Stmt *> &rest, const std::string &name) {
	std::set<const Expr *> fine;
	bool ok = true;
	auto root = [](Expr *x) { while (x->type == ExprType::GET) x = static_cast<GetExpr *>(x)->object; return x; };
	auto of = [&](Expr *x) { return x && x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == name; };
	visitStmts(rest, [&](Stmt *s) {
		if (s->type == StmtType::FUNC || s->type == StmtType::CLASS || s->type == StmtType::DELETE || s->type == StmtType::MULTI_ASSIGN) ok = false;
		if (s->type == StmtType::ASSIGN && of(root(static_cast<AssignStmt *>(s)->target))) ok = false;
	}, [&](Expr *x) {
		if (x->type == ExprType::LAMBDA) ok = false;
		else if (x->type == ExprType::INC_DEC) ok = ok && !of(root(static_cast<IncDecExpr *>(x)->expr));
		else if (x->type == ExprType::OWNERSHIP) ok = ok && !of(root(static_cast<OwnershipExpr *>(x)->expr));
		else if (x->type == ExprType::METHOD_CALL) {
			auto *m = static_cast<MethodCallExpr *>(x);
			Expr *o = root(m->object);
			if (!of(o)) return;
			if (x->res && x->res->kind == Resolved::Method && !constLeak.count(m->method)) fine.insert(o);
			else ok = false;
		} else if (x->type == ExprType::GET && x->sty) {
			const K k = kindOf(x->sty);
			if (k == K::I || k == K::F || k == K::B || k == K::S) fine.insert(root(x));
		} else if (of(x) && !fine.count(x)) ok = false;
	});
	return ok;
}

// `let n = xs[i]` / `let n = self.f.g`: n can name the object without counting it: nothing that the rest of the block runs takes the object out of the list (loopElemStable: the rule of
// `for const n in xs`), or the path to it never changes (lentPath), and n itself never gets another object.
bool Emitter::lentLet(const std::string &name, TypeP sty) {
	if (getenv("YS_NO_BORROW") || !cur || !cur->f || !letNow || letNow->name != name || !letNow->value || !sty || blkPos.empty() || hookMentions(sty)) return false;
	const std::vector<Stmt *> &ss = *blkPos.back().first;
	const size_t at = blkPos.back().second;
	if (at >= ss.size() || ss[at] != letNow) return false;
	const std::vector<Stmt *> rest(ss.begin() + at + 1, ss.end());
	Expr *v = letNow->value;
	try { if (!v->sty || cppT(v->sty) != cppT(sty) || cppT(sty).compare(0, 7, "ys::op<") != 0) return false; } catch (...) { return false; }
	if (handleRebound(rest, name)) return false;
	if (v->type == ExprType::GET) return lentPath(v, rest);
	if (v->type != ExprType::INDEX) return false;
	auto *ix = static_cast<IndexExpr *>(v);
	Expr *b = ix->base;
	if (!b->sty || kindOf(b->sty) != K::LO || !ix->index || ix->index->type == ExprType::RANGE || ix->index->type == ExprType::SLICE) return false;
	if (b->type == ExprType::GET) { // the object that holds the list stays as well
		Expr *o = static_cast<GetExpr *>(b)->object;
		const SType *oc = o->sty ? classOfType(o->sty) : nullptr;
		if (!oc || !classes.count(oc->name) || kindOf(o->sty) != K::O || trackedF(o->sty, static_cast<GetExpr *>(b)->name) || !lentPath(o, rest)) return false;
	} else if (!localArg(b, K::LO)) return false;
	auto *f = new ForEachStmt({name}, {b}, rest); // (kept: what is known about statements is keyed by address)
	f->varStys = {sty};
	f->line = letNow->line;
	f->col = letNow->col;
	return loopElemStable(f, b);
}

// speed/text 3: `for i, t in enumerate(xs)` over objects walks a copy of xs (the VM's list of pairs). When every statement of the body that can change xs or an element
// (loopElemStable, looked at one statement at a time) is followed on every path by a return or a throw, the loop never turns to the list again after the change: xs
// itself can be walked and the copy is not made. `refOk`: the loop variable is also not read in or after such a statement, so it can name the slot (a const reference).
// Both need that no object of the element type, or of a class derived from it, owns an object with a destructor: that object would die at the change, not at the end of the round.
bool Emitter::loopLeaves(ForEachStmt *f, Expr *col, bool &refOk) {
	refOk = false;
	if (gSpawnTicks || usesLibs || compBodies.count(f) || compParts.count(f) || f->varStys.empty() || !f->varStys.back() || f->varStys.size() != f->loopVars.size()) return false;
	const std::string &var = f->loopVars.back();
	if (handleRebound(f->body, var)) return false;
	const SType *ec = classOfType(f->varStys.back());
	if (!ec || !classes.count(ec->name)) return false;
	if (!holderClasses.empty()) {
		if (holderClasses.count(ec->name)) return false;
		for (CInfo *c : classOrder) if (isAncestor(&classes[ec->name], c) && holderClasses.count(c->name)) return false;
	}
	bool plain = true; // no closure, nested function or try: nothing that can run later than its place in the text says, no jump to the next round
	visitStmts(f->body, [&](Stmt *st) {
		switch (st->type) {
		case StmtType::FUNC: case StmtType::CLASS: case StmtType::IMPORT: case StmtType::TRY: case StmtType::BREAK: case StmtType::CONTINUE: case StmtType::SKIP: plain = false; break;
		default: break;
		}
	}, [&](Expr *x) { if (x->type == ExprType::LAMBDA) plain = false; });
	if (!plain) return false;
	auto uses = [&](const std::vector<Stmt *> &ss) {
		bool u = false;
		visitStmts(ss, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == var) u = true; });
		return u;
	};
	auto quiet = [&](const std::vector<Stmt *> &ss) {
		std::vector<Stmt *> own(ss);
		own.swap(f->body);
		const bool ok = loopElemStable(f, col);
		own.swap(f->body);
		return ok;
	};
	auto quietExpr = [&](Expr *x) {
		ExprStmt es(x);
		return quiet({&es});
	};
	// every path of ss ends in a return or a throw (a jump to the next round was excluded above)
	std::function<bool(const std::vector<Stmt *> &)> ends = [&](const std::vector<Stmt *> &ss) {
		for (Stmt *st : ss) {
			if (st->type == StmtType::RETURN || st->type == StmtType::THROW) return true;
			if (st->type != StmtType::IF) continue;
			auto *i = static_cast<IfStmt *>(st);
			if (i->elseBody.empty() || !ends(i->body) || !ends(i->elseBody)) continue;
			bool all = true;
			for (auto &e : i->elifs) if (!ends(e.second)) all = false;
			if (all) return true;
		}
		return false;
	};
	bool ref = true;
	std::function<bool(const std::vector<Stmt *> &)> walk = [&](const std::vector<Stmt *> &ss) {
		for (size_t k = 0; k < ss.size(); k++) {
			Stmt *st = ss[k];
			if (st->type == StmtType::RETURN || st->type == StmtType::THROW) { if (!quiet({st}) && uses({st})) ref = false; return true; }
			if (quiet({st})) continue;
			if (st->type == StmtType::IF) {
				auto *i = static_cast<IfStmt *>(st);
				if (!quietExpr(i->condition) || !walk(i->body) || !walk(i->elseBody)) return false;
				for (auto &e : i->elifs) if (!quietExpr(e.first) || !walk(e.second)) return false;
				continue;
			}
			const std::vector<Stmt *> rest(ss.begin() + k, ss.end());
			if (uses(rest)) ref = false;
			return ends(std::vector<Stmt *>(ss.begin() + k + 1, ss.end()));
		}
		return true;
	};
	if (!walk(f->body)) return false;
	refOk = ref;
	return true;
}

// speed/text 5: a function or method that gives back a text, with nothing that can run after its value is built (no try, no closure, no destructor), has a twin
// `<name>__to(ys::Wr &, ...)` that puts the text where a join of a comprehension builds its own text. The body is the same: only a return differs.
bool Emitter::toEligible(const FnInfo &fi) {
	FuncStmt *f = fi.f;
	if (!f || fi.ret != K::S || !fi.retTy || fi.retTy->k != TK::Str || fi.isCtor || fi.isVirtual || fi.wide || fi.cellTwin || fi.refTwin || fi.retRef || fi.retGlob || fi.retFld || fi.retFldElem || fi.retElem >= 0) return false;
	if (f->isCached || !f->ffiKey.empty() || f->hasCaptures || !f->captures.empty() || !f->defaultRetArgs.empty() || f->returnsRef || !dtorClasses.empty() || usesLibs || getenv("YS_NO_TWIN")) return false;
	if (fi.cls && (gValCls.count(fi.cls->name) || fi.cls->fam)) return false;
	bool plain = true;
	visitStmts(f->body, [&](Stmt *st) { if (st->type == StmtType::TRY || st->type == StmtType::FUNC || st->type == StmtType::CLASS) plain = false; }, [&](Expr *x) { if (x->type == ExprType::LAMBDA) plain = false; });
	return plain;
}

// `x` is a call of a function that has such a twin: the text of the call with the twin's name and the writer `w` in front of the arguments, else ""
std::string Emitter::wrTwin(Expr *x, const std::string &text, const std::string &w) {
	if ((x->type != ExprType::CALL && x->type != ExprType::METHOD_CALL) || !x->res || !x->res->decl || (x->res->kind != Resolved::Method && x->res->kind != Resolved::UserFunction && x->res->kind != Resolved::ImportedFunction)) return "";
	auto it = fns.find(x->res->decl);
	if (it == fns.end() || !toEligible(it->second) || text.empty() || text.back() != ')') return "";
	FnInfo &fi = it->second;
	size_t q = std::string::npos;
	int depth = 0;
	for (size_t i = text.size(); i-- > 0;) {
		if (text[i] == ')') depth++;
		else if (text[i] == '(' && --depth == 0) { q = i; break; }
	}
	if (q == std::string::npos || q < fi.cpp.size() || text.compare(q - fi.cpp.size(), fi.cpp.size(), fi.cpp) != 0) return "";
	const std::string head = text.substr(0, q - fi.cpp.size());
	if (fi.cls ? !(head.size() > 1 && (head.compare(head.size() - 2, 2, "->") == 0 || head.back() == '.')) : !head.empty()) return "";
	if (toSeen.insert(&fi).second) toWanted.push_back(&fi);
	return head + fi.cpp + "__to(" + w + (text[q + 1] == ')' ? "" : ", ") + text.substr(q + 1);
}

} // namespace ysemit
