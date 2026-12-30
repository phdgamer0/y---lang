// Emitter native tasks (spawn, channels, locks) and FFI (extern blocks).
// Part of the native backend emitter for `#mode=strict` files (see strict_emit_internal.hpp for the split).
#include "strict_emit_internal.hpp"
#include "../strict_walk.hpp"
#include <algorithm>
#include <fstream>
#include <iterator>

namespace ysemit {

// ======================================================================================================= state shared between workers (D214)
bool Emitter::libSpawnsTasks(const std::string &module) { // the library file refers to concSpawn (include/ylang/conc.hpp)
	static std::map<std::string, bool> known;
	auto it = known.find(module);
	if (it != known.end()) return it->second;
	std::ifstream in(libraryFile(module), std::ios::binary);
	const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	return known[module] = bytes.find("concSpawn") != std::string::npos;
}

std::string Emitter::sharedStateOf(const std::vector<Stmt *> &program0) {
	struct Code { std::string name; const std::vector<ParamSpec> *params; const std::vector<Stmt *> *body; const LambdaExpr *lam; bool cached; bool once = false; }; // once: the body of a `spawn<<...>>`, run by one task on its own copies
	std::vector<Code> named; // functions and methods
	std::map<std::string, LetStmt *> globals, statics;
	std::set<std::string> funcNames, written, writtenFields;
	std::vector<const std::vector<Stmt *> *> tops{&program0};
	for (auto &m : mods) tops.push_back(&m.program);
	taskExit = taskFfi = taskLib = false;
	std::set<std::string> externs;
	auto addFunc = [&](FuncStmt *f) { named.push_back({f->name, &f->params, &f->body, nullptr, f->isCached}); if (!f->ffiKey.empty()) externs.insert(f->name); };
	for (auto *top : tops)
		for (Stmt *st : *top) {
			if (st->type == StmtType::FUNC) { addFunc(static_cast<FuncStmt *>(st)); funcNames.insert(static_cast<FuncStmt *>(st)->name); }
			else if (st->type == StmtType::LET) globals[static_cast<LetStmt *>(st)->name] = static_cast<LetStmt *>(st);
			else if (st->type == StmtType::MULTI_LET) for (auto &n : static_cast<MultiLetStmt *>(st)->names) globals[n] = nullptr;
		}
	for (CInfo *ci : classOrder) {
		for (FuncStmt *f : ci->methods) addFunc(f);
		for (LetStmt *l : ci->statics) statics[l->name.substr(l->name.find('.') + 1)] = l; // "obj.made"
	}
	// ---- what is written anywhere, and the code that tasks start with
	std::vector<Code> todo;
	std::set<const void *> skip;
	std::string bound; // a method of an object used as a function value outside a plain call
	auto isTaskCall = [](const std::string &n) { return n.rfind("__spawn", 0) == 0 || n == "__thread_block"; };
	auto rootName = [&](const std::string &n) { for (auto &c : named) if (c.name == n) todo.push_back(c); };
	auto asRoot = [&](Expr *e, bool once = false) {
		if (e->type == ExprType::LAMBDA) { auto *l = static_cast<LambdaExpr *>(e); todo.push_back({"", &l->params, &l->body, l, l->isCached, once}); }
		else if (e->type == ExprType::VAR && funcNames.count(static_cast<VarExpr *>(e)->name)) rootName(static_cast<VarExpr *>(e)->name);
	};
	auto fieldRoot = [&](Expr *e) { // the static fields a write goes through: `Counter.total += 1`, `obj.rows[0] = 1`
		for (; e; e = e->type == ExprType::INDEX ? static_cast<IndexExpr *>(e)->base : e->type == ExprType::GET ? static_cast<GetExpr *>(e)->object : nullptr)
			if (e->type == ExprType::GET) writtenFields.insert(static_cast<GetExpr *>(e)->name);
	};
	std::function<void(const std::vector<Stmt *> &)> scan = [&](const std::vector<Stmt *> &body) {
		for (auto &n : mutatedNames(body)) written.insert(n);
		sw::visitStmts(body, [&](Stmt *s) {
			if (s->type == StmtType::ASSIGN) fieldRoot(static_cast<AssignStmt *>(s)->target);
			else if (s->type == StmtType::DELETE) fieldRoot(static_cast<DeleteStmt *>(s)->target);
			else if (s->type == StmtType::MULTI_ASSIGN) for (auto *t : static_cast<MultiAssignStmt *>(s)->targets) fieldRoot(t);
			else if (s->type == StmtType::FUNC) { addFunc(static_cast<FuncStmt *>(s)); funcNames.insert(static_cast<FuncStmt *>(s)->name); } // a nested function
		}, [&](Expr *x) {
			if (x->type == ExprType::CALL) {
				auto *c = static_cast<CallExpr *>(x);
				if (c->callee) skip.insert(c->callee);
				if (isTaskCall(c->name)) {
					for (auto *a : c->args) {
						skip.insert(a);
						if (a->type == ExprType::CALL) rootName(static_cast<CallExpr *>(a)->name);
						else if (a->type == ExprType::METHOD_CALL) rootName(static_cast<MethodCallExpr *>(a)->method);
						else asRoot(a, true);
					}
				} else if (c->res && c->res->kind == Resolved::Builtin) for (auto *a : c->args) skip.insert(a); // sorted(xs, key): called right here
			} else if (x->type == ExprType::METHOD_CALL) {
				auto *m = static_cast<MethodCallExpr *>(x);
				fieldRoot(m->object);
				const bool lib = m->object->sty && (libClassType(m->object->sty) || m->object->sty->k == TK::Module || m->object->sty->k == TK::ClassObj);
				const bool tasks = (lib && libTasks) || (m->res && (tkName(m->res->owner) || m->res->owner == "Task" || m->res->owner == "Thread")); // server.get("/", handler)
				if (m->res && m->res->kind == Resolved::BuiltinMethod && !tasks) for (auto *a : m->args) skip.insert(a);
			} else if (x->type == ExprType::INC_DEC) fieldRoot(static_cast<IncDecExpr *>(x)->expr);
			else if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF) fieldRoot(static_cast<OwnershipExpr *>(x)->expr);
			else if (x->type == ExprType::LAMBDA) {
				if (!skip.count(x) && !lamLocal(body, static_cast<LambdaExpr *>(x))) asRoot(x);
				scan(static_cast<LambdaExpr *>(x)->body);
			} else if (!skip.count(x)) {
				asRoot(x);
				if (x->type == ExprType::GET && x->sty && x->sty->k == TK::Func && bound.empty()) bound = "the method '" + static_cast<GetExpr *>(x)->name + "' of an object is used as a function value";
			}
		});
	};
	for (auto *top : tops) scan(*top);
	for (size_t i = 0; i < named.size(); i++) scan(*named[i].body); // grows by the nested functions
	if (todo.empty()) return "";
	if (!bound.empty()) return bound;
	if (!rebound.empty()) return "the function '" + *rebound.begin() + "' is assigned another function";
	for (auto &c : named) if (c.name.size() > 4 && c.name.compare(0, 2, "__") == 0 && c.name != "__construct__") todo.push_back(c); // operators, copies and destructors run without a call by name
	// ---- a value that any number of tasks may read at once: no reference count is touched
	auto plainKind = [](K k) { return k == K::I || k == K::F || k == K::B || k == K::S || k == K::FX || k == K::LI || k == K::LF || k == K::LB || k == K::N; };
	auto sharable = [&](LetStmt *l, bool isWritten) {
		if (!l || bigT(l->sty)) return false;
		const K k = kindOf(l->sty);
		return k == K::HD || (plainKind(k) && (l->isConst || !isWritten));
	};
	std::set<std::pair<const void *, bool>> seen;
	while (!todo.empty()) {
		const Code c = todo.back();
		todo.pop_back();
		if (!seen.insert({c.body, c.once}).second) continue;
		if (c.cached) return c.name.empty() ? std::string("a cached function runs in a task") : "the cached function '" + c.name + "' runs in a task";
		if (externs.count(c.name)) taskFfi = true;
		auto foreign = [&](TypeP t) { return t && t->k == TK::Class && !classes.count(t->name) && kindOf(t) != K::HD && !(t->name.size() > 4 && t->name.find('.') == std::string::npos && t->name.compare(t->name.size() - 5, 5, "Error") == 0); }; // an object of a library, a file
		for (auto &p : *c.params) if (foreign(p.sty)) taskLib = true;
		std::set<std::string> own;
		bool wild = false;
		for (auto &p : *c.params) own.insert(p.name);
		if (c.lam) for (auto &cp : c.lam->captures) { if (cp.wildcard) wild = true; else own.insert(cp.name); }
		const std::set<std::string> here = c.lam ? mutatedNames(*c.body) : std::set<std::string>();
		std::string why;
		sw::visitStmts(*c.body, [&](Stmt *s) {
			if (s->type == StmtType::FOR_EACH) for (auto &n : static_cast<ForEachStmt *>(s)->loopVars) own.insert(n);
		}, [&](Expr *x) {
			if (!why.empty()) return;
			if (foreign(x->sty)) taskLib = true;
			if (x->type == ExprType::CALL) {
				const std::string &n = static_cast<CallExpr *>(x)->name;
				if (n == "exit") taskExit = true;
				rootName(n);
				if (classes.count(n)) for (FuncStmt *f : effectiveCtors(&classes[n])) todo.push_back({f->name, &f->params, &f->body, nullptr, false});
			} else if (x->type == ExprType::METHOD_CALL) {
				rootName(static_cast<MethodCallExpr *>(x)->method);
				if (static_cast<MethodCallExpr *>(x)->method == "Exit") taskExit = true;
			} else if (x->type == ExprType::LAMBDA) asRoot(x, c.once || !c.lam);
			else if (x->type == ExprType::GET) {
				auto *g = static_cast<GetExpr *>(x);
				auto it = statics.find(g->name);
				if (it != statics.end() && g->object->type == ExprType::VAR && (static_cast<VarExpr *>(g->object)->name == "obj" || classes.count(static_cast<VarExpr *>(g->object)->name)) && !sharable(it->second, writtenFields.count(g->name) > 0))
					why = "a task uses the static field '" + g->name + "'";
			} else if (x->type == ExprType::VAR) {
				const std::string &n = static_cast<VarExpr *>(x)->name;
				if (own.count(n)) {
					// a closure that several tasks may call at once (a handler): what it captured is one value for all of them
					if (c.lam && !c.once && std::any_of(c.lam->captures.begin(), c.lam->captures.end(), [&](const CaptureSpec &cp) { return cp.name == n; })) {
						const K k = x->sty && !bigT(x->sty) ? kindOf(x->sty) : K::X;
						if (k != K::HD && !(plainKind(k) && !here.count(n))) why = "a function value that tasks call captured '" + n + "'";
					}
					return;
				}
				auto it = globals.find(n);
				if (it == globals.end()) { if (wild && c.lam && !c.once && !funcNames.count(n) && !classes.count(n)) why = "a function value that tasks call captured '" + n + "'"; return; }
				auto sc = scopes.front().find(n);
				if (!sharable(it->second, written.count(n) > 0) || (sc != scopes.front().end() && sc->second.boxed)) why = "a task uses the global variable '" + n + "'";
			}
		});
		if (!why.empty()) return why;
	}
	return "";
}

// ======================================================================================================= native tasks
// spawn, Task / Channel / Mutex / Atomic methods, select, sleep / yield (docs/concurrency.md, "Native tasks"). The values a task holds are copied when they cross: the closure of a
// task is built from init-captures (a copy of each scalar, string and flat list), a handle (Channel, Mutex, Atomic, Task) is shared.
bool Emitter::concCallEmit(CallExpr *c, Em &out) {
	if (c->callee) return false;
	std::string n = c->name;
	std::vector<Expr *> cargsAll = c->args;
	std::string prioArg = "-1";
	const bool isThread = n == "__thread_block";
	if (n == "__spawn_at" || n == "__spawn_block_at") { // `spawn ... at high`: the level is the first argument (a number)
		if (c->args.empty() || c->args[0]->type != ExprType::NUMBER) unsup("a task level that is not written as low, normal or high", c->line, c->col);
		prioArg = std::to_string((int)static_cast<NumberExpr *>(c->args[0])->val);
		cargsAll.erase(cargsAll.begin());
		n = n.substr(0, n.size() - 3);
	}
	if (isThread) { n = "__spawn_block"; gUsesThreads = true; }
	const bool isDetached = n == "__spawn_detached" || n == "__spawn_block_detached";
	if (isDetached) n = n == "__spawn_detached" ? "__spawn" : "__spawn_block";
	bool spawnC = n == "__spawn" || n == "__spawn_block";
	bool ctor = (n == "Channel" || n == "Mutex" || n == "RwLock" || n == "Atomic") && c->sty && c->sty->k == TK::Class;
	bool glob = (n == "sleep" || n == "yield" || n == "current_task") && c->res && c->res->kind == Resolved::Builtin;
	bool sel = n == "__select_new";
	if (!spawnC && !ctor && !glob && !sel) return false;
	if (!kNativeTasks) unsup("concurrency (Task, Channel, Mutex, Atomic, spawn, select) is VM-only on this platform: native tasks need Linux or macOS", c->line, c->col);
	gUsesConc = true;
	const std::string L = loc(c);
	if (glob) {
		if (n == "yield") { out = Em{"ys::tk::yield_(" + L + ")", K::N}; return true; }
		if (n == "sleep") {
			Em a = ex(c->args.at(0));
			if (a.big || !(a.k == K::I || a.k == K::F)) unsup("sleep with this argument", c->line, c->col);
			out = Em{"ys::tk::sleep_s((double)(" + a.c + "), " + L + ")", K::N};
			return true;
		}
		if (n == "current_task" && c->sty && kindOf(c->sty) == K::HD) { out = Em{"ys::tk::current_task_handle()", K::HD, false, c->sty}; return true; }
		unsup("current_task() as a value (only `current_task().id` and `.name` are native)", c->line, c->col);
	}
	if (sel) {
		bool hasElse = !c->args.empty() && c->args[0]->type == ExprType::BOOL && static_cast<BoolExpr *>(c->args[0])->value;
		Expr *af = c->args.size() > 1 ? c->args[1] : nullptr;
		std::string after = "0", has = "false";
		if (af && af->sty && af->sty->k != TK::None) {
			Em a = ex(af);
			if (a.big || !(a.k == K::I || a.k == K::F)) unsup("select after with this argument", c->line, c->col);
			after = "(double)(" + a.c + ")";
			has = "true";
		}
		out = Em{std::string("ys::tk::Select(") + (hasElse ? "true" : "false") + ", " + has + ", " + after + ")", K::HD, false, c->sty};
		return true;
	}
	if (ctor) {
		if (kindOf(c->sty) != K::HD) unsup("a " + c->name + " of this element type (native tasks hold int, float, bool, str and flat lists of them)", c->line, c->col);
		std::vector<Expr *> args = c->args;
		if (!args.empty() && args[0]->type == ExprType::STRING && static_cast<StringExpr *>(args[0])->val.compare(0, 3, "\x01T:") == 0) args.erase(args.begin());
		TypeP et = c->sty->args[0];
		std::string T = cppT(c->sty);
		if (n == "Channel") {
			std::string cap = "0";
			if (!args.empty()) { Em a = ex(args[0]); if (a.big || a.k != K::I) unsup("a channel capacity of this type", c->line, c->col); cap = a.c; }
			out = Em{T + "(" + cap + ", " + L + ")", K::HD, false, c->sty};
		} else {
			Em a = ex(args.at(0));
			if (a.big) unsup("a " + n + " holding a big int", c->line, c->col);
			std::string v = a.c;
			if (kindOf(et) == K::F && a.k == K::I) v = "(double)(" + v + ")";
			if (kindOf(et) == K::U || kindOf(et) == K::NM) { Sink sk; sk.name = n; sk.line = c->line; sk.col = c->col; v = convE(args.at(0), kindOf(et), sk, et); } // N10: a narrowed value becomes the union
			if (xferNeeded(et)) v = "ys::xfer(" + v + ")"; // N7
			out = Em{T + "(" + v + ")", K::HD, false, c->sty};
		}
		return true;
	}
	// spawn
	TypeP tt = c->sty;
	if (isDetached) { // no handle: the checker typed it `None`, the task's own result type does not matter
		gDetachedSpawn = true;
		struct Reset { ~Reset() { gDetachedSpawn = false; } } reset_;
		const std::string tailD = ", " + prioArg;
		if (n == "__spawn_block") {
			auto *lam = static_cast<LambdaExpr *>(cargsAll.at(0));
			bool saved = spawnLam;
			spawnLam = true;
			Em f = ex(lam);
			spawnLam = saved;
			out = Em{"[&]() { ys::tk::spawn_detached(" + f.c + ", " + L + tailD + "); }()", K::N};
			return true;
		}
		return spawnNamedEmit(c->spawnInner, c->sty, "ys::tk::Unit", c->line, c->col, L, tailD, out);
	}
	if (!tt || tt->k != TK::Class || kindOf(tt) != K::HD) unsup("spawn of a task whose result type is not held natively (int, float, bool, str, flat lists of them, None)", c->line, c->col);
	std::string R = concElem(tt->args[0], true);
	const std::string spawnTail = ", " + prioArg + (isThread ? ", true" : "");
	if (n == "__spawn_block") {
		auto *lam = static_cast<LambdaExpr *>(cargsAll.at(0));
		bool retRef = false;
		visitStmts(lam->body, [&](Stmt *st) { if (st->type == StmtType::RETURN) { Expr *rv = static_cast<ReturnStmt *>(st)->value; if (rv && rv->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(rv)->mode == CopyMode::REF) retRef = true; } }, [](Expr *) {});
		if (retRef) { // a task cannot return a reference: TransferError when the task runs, raised in the joiner
			out = Em{"ys::tk::spawn<" + R + ">([]() -> " + (R == "ys::tk::Unit" ? std::string("void") : R) + " { ys::raise(\"TransferError\", " + quote("a task cannot return a reference: the variable belongs to the task and dies with it (return the value, not '@')") + ", " + L + "); }, " + L + spawnTail + ")", K::HD, false, c->sty};
			return true;
		}
		bool saved = spawnLam;
		spawnLam = true;
		Em f = ex(lam);
		spawnLam = saved;
		out = Em{"ys::tk::spawn<" + R + ">(" + f.c + ", " + L + spawnTail + ")", K::HD, false, c->sty};
		return true;
	}
	CallExpr *in = c->spawnInner;
	return spawnNamedEmit(in, c->sty, R, c->line, c->col, L, spawnTail, out);
}

// ---- N7: objects and containers across a task boundary (docs/concurrency.md). A value is copied in the sender by ys::xfer (the VM's transferOut: one memo, `__copy__` instead of the copy, no `__clone__`).
bool Emitter::xferClassOk(const std::string &name) {
	static std::map<std::string, bool> done; // per query (the root call clears it): a class is judged once, a cycle of classes is decided by its first visit
	static int depth = 0;
	auto m = done.find(name);
	if (m != done.end()) return m->second;
	auto ci = classes.find(name);
	if (ci == classes.end()) return false;
	done[name] = true;
	depth++;
	bool ok = !ci->second.fam && ci->second.parents.size() <= 1;
	for (CInfo *x : ci->second.mro) {
		if (x->fam || x->parents.size() > 1) ok = false;
		for (LetStmt *l : allFields(*x)) if (ok && !xferTypeOk(l->sty)) ok = false;
	}
	done[name] = ok;
	if (--depth == 0) done.clear();
	return ok;
}
bool Emitter::xferTypeOk(TypeP t, int depth) {
	if (!t || depth > 12) return false;
	switch (kindOf(t)) {
	case K::I: return !bigT(t);
	case K::F: case K::B: case K::S: case K::FX: case K::LI: case K::LF: case K::LB: case K::LX: return true;
	case K::HD: return concHandleOk(t);
	case K::O: case K::LO: {
		std::set<std::string> cs;
		typeClasses(t, cs);
		if (cs.empty()) return false;
		for (auto &n : cs) if (!xferClassOk(n)) return false;
		return true;
	}
	case K::M: return true; // a matrix of numbers: ys::SA<ys::SA<..>>, a plain copy
	case K::NM: return true; // int | float: ys::Num, a value (a big int box is cloned by the copy)
	case K::RG: case K::VC: case K::TL: gXferVm = true; return true; // N10: the VM's own values (bytes, vectors, Path, library objects, ...): ys::xfer_v copies them with the VM's transfer rules, a FileStream raises the VM's TransferError at run time
	case K::U: { // a union of scalars, objects, tuples and flat lists: a std::variant, copied member by member
		for (TypeP a : t->args) {
			if (a->k == TK::Class) { std::set<std::string> cs; typeClasses(a, cs); if (cs.empty()) return false; for (auto &n : cs) if (!xferClassOk(n)) return false; }
			else if (a->k == TK::BigInt) continue;
			else if (!(a->k == TK::None || a->k == TK::Int || a->k == TK::Float || a->k == TK::Bool || a->k == TK::Str || a->k == TK::Tuple || a->k == TK::List)) return false;
		}
		return true;
	}
	case K::P: return optInner(t) != nullptr && !bigT(optInner(t));
	case K::SE: return !t->args.empty() && (t->args[0]->k == TK::Int || t->args[0]->k == TK::Str) && !bigT(t->args[0]);
	case K::G: case K::TO: case K::T: case K::D:
		if (t->args.empty()) return false;
		if (isOrdered(t) && (xferNeeded(t->args[0]) || xferNeeded(t->args[1]))) return false; // ys::OM of scalars only
		for (TypeP a : t->args) if (!xferTypeOk(a, depth + 1)) return false;
		return true;
	default: return false;
	}
}
bool Emitter::xferNew(TypeP t) {
	if (!t) return false;
	switch (kindOf(t)) {
	case K::O: case K::LO: case K::G: case K::TO: case K::D: case K::P: case K::T: case K::SE: case K::M: case K::NM: case K::U: case K::RG: case K::VC: case K::TL: return xferTypeOk(t);
	default: return false;
	}
}
bool Emitter::xferNeeded(TypeP t) {
	switch (kindOf(t)) {
	case K::O: case K::LO: case K::G: case K::TO: case K::D: case K::U: case K::RG: case K::VC: case K::TL: return true;
	default: return false;
	}
}
std::string Emitter::xferCode(const std::string &c, TypeP t, bool) { return xferNeeded(t) ? "ys::xfer(" + c + ")" : c; }

// `spawn f(args)` / `Thread.start(f, args)` of a named function: the call is emitted from the checked copy, inside the task
bool Emitter::quietCrew(const FuncStmt *f) {
	if (!f) return false;
	bool loops = false, quiet = true;
	for (Stmt *st : f->body)
		if (st->type == StmtType::FOR_EACH) {
			auto *fe = static_cast<ForEachStmt *>(st);
			TypeP t = fe->collections.size() == 1 ? fe->collections[0]->sty : nullptr;
			loops = loops || (t && t->k == TK::Class && t->name == "channel");
		}
	if (!loops) return false;
	std::set<const FuncStmt *> seen;
	std::function<void(const FuncStmt *)> look = [&](const FuncStmt *g) {
		if (!quiet || !g || !seen.insert(g).second) return;
		visitStmts(g->body, [](Stmt *) {}, [&](Expr *x) {
			static const std::set<std::string> out = {"print", "println", "eprint", "eprintln", "write", "write_line"};
			if (x->type == ExprType::CALL && out.count(static_cast<CallExpr *>(x)->name)) quiet = false;
			else if (x->type == ExprType::METHOD_CALL && out.count(static_cast<MethodCallExpr *>(x)->method)) quiet = false;
			else if ((x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL) && x->res) look(x->res->decl);
		});
	};
	look(f);
	return quiet;
}

bool Emitter::spawnNamedEmit(CallExpr *in, TypeP styT, const std::string &R, int line, int col, const std::string &L, const std::string &spawnTail, Em &out) {
	if (!in) unsup("spawn of a function value (only `spawn name(args)` of a named function is native)", line, col);
	VarInfo *fv = find(in->name); // `spawn held()` where `held` is a function value: the task gets a copy of it; a closure with an `@` capture raises TransferError here, in the spawner
	if (fv && (fv->k != K::FN || !fv->ty)) unsup("spawn of a function value held in a variable of this type", line, col);
	std::vector<Em> ev;
	std::vector<Expr *> srcs;
	std::vector<BinExpr *> names; // `%name = value`: the pair, else null; the call inside the task binds the name
	for (Expr *a : in->args) {
		Expr *a0 = a;
		names.push_back(a0->type == ExprType::BINARY && static_cast<BinExpr *>(a0)->op == TokenType::COLON ? static_cast<BinExpr *>(a0) : nullptr);
		if (names.back()) {
			if (fv || static_cast<BinExpr *>(a0)->left->type != ExprType::STRING) unsup("spawn of a function value with a named argument", line, col);
			a0 = static_cast<BinExpr *>(a0)->right;
		}
		while (a0->type == ExprType::OWNERSHIP) a0 = static_cast<OwnershipExpr *>(a0)->expr;
		Sink sk;
		sk.name = "spawn";
		sk.line = line;
		sk.col = col;
		K ak = kindOf(a0->sty);
		if (a0->sty && bigT(a0->sty)) unsup("spawn with a bigint argument (a bigint is a box in the VM's heap; native tasks do not move one between workers yet: pass it as a string)", line, col);
		Em e;
		const bool xfk = a0->sty && xferNew(a0->sty); // N7: the argument is copied in the spawner with the VM's transfer rules
		if (xfk) { e = ex(a0); e.c = xferCode(e.c, a0->sty, false); }
		else if (ak == K::G) { auto *dx = new OwnershipExpr(CopyMode::DEEP, a0); dx->sty = a0->sty; dx->line = a0->line; dx->col = a0->col; e = ex(dx); } // a list of lists / strings: the task gets a deep copy
		else e = concHeldKind(ak) ? Em{convE(a0, ak, sk, a0->sty), ak, false, a0->sty} : ex(a0);
		if (e.big || !(concCopiedKind(e.k) || xfk)) unsup("spawn with an argument of type " + (a0->sty ? a0->sty->str() : std::string("?")) + " (native tasks take scalars, strings, lists, dicts, sets, tuples, objects, unions of those, bytes, vectors, VM values and handles; not closures, bigints or FileStreams)", line, col);
		ev.push_back(e);
		srcs.push_back(a0);
	}
	std::string caps;
	push();
	if (fv) {
		VarExpr fe(in->name);
		fe.sty = fv->ty;
		fe.line = line;
		fe.col = col;
		VarInfo fvc = *fv;
		fvc.cpp = "spf" + std::to_string(++uniq);
		fvc.locked = true;
		caps += fvc.cpp + " = ys::fn_xfer(" + ex(&fe).c + ", " + L + ")";
		scopes.back()[in->name] = fvc;
	}
	auto *syn = new CallExpr(*in);
	syn->args.clear();
	std::string drop;
	for (size_t i = 0; i < ev.size(); i++) {
		std::string pn = "sp" + std::to_string(++uniq);
		caps += (caps.empty() ? "" : ", ") + pn + " = " + ev[i].c;
		VarInfo v;
		v.cpp = pn;
		v.k = ev[i].k;
		v.ty = srcs[i]->sty;
		v.locked = true;
		std::string vn = "__spawn_arg" + std::to_string(i);
		scopes.back()[vn] = v;
		auto *ve = new VarExpr(vn);
		ve->sty = srcs[i]->sty;
		ve->line = srcs[i]->line;
		ve->col = srcs[i]->col;
		if (hookedT(ve->sty)) { // `__copy__` ran in the spawner; the task owns the copy alone, so the parameter takes it as it is
			const FuncStmt *d = in->res ? in->res->decl : nullptr;
			size_t pi = i;
			if (names[i]) for (pi = 0; d && pi < d->params.size() && d->params[pi].name != static_cast<StringExpr *>(names[i]->left)->val;) pi++;
			if (!d || pi >= d->params.size() || d->params[pi].mode != CopyMode::SHALLOW || d->params[pi].isVariadic || d->params[pi].isKwargs) unsup("spawn of an object with __copy__ to a parameter that is variadic, `@` or `$`", line, col);
			drop += pn + ".reset(); "; // the parameter is gone when the result is handed over
		}
		if (names[i]) {
			auto *pair = new BinExpr(*names[i]);
			pair->right = ve;
			syn->args.push_back(pair);
		} else syn->args.push_back(ve);
	}
	syn->modes.assign(syn->args.size(), CopyMode::SHALLOW);
	Em r = callExpr(syn);
	pop();
	std::string body = kindOf(in->sty) == K::N ? r.c + ";" : drop.empty() ? "return " + r.c + ";" : "auto ys_r = " + r.c + "; " + drop + "return ys_r;";
	if (gDetachedSpawn) out = Em{"[&]() { ys::tk::spawn_detached([" + caps + "]() mutable { " + body + " }, " + L + spawnTail + "); }()", K::N};
	else out = Em{"ys::tk::spawn<" + R + (quietCrew(in->res ? in->res->decl : nullptr) ? ", true" : "") + ">([" + caps + "]() mutable { " + body + " }, " + L + spawnTail + ")", K::HD, false, styT};
	return true;
}

std::string concNamed(Emitter *, MethodCallExpr *m, const char *name, Expr *&val) { // `timeout: 0.5` among the arguments
	val = nullptr;
	std::string rest;
	for (Expr *a : m->args)
		if (a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON && static_cast<BinExpr *>(a)->left->type == ExprType::STRING && static_cast<StringExpr *>(static_cast<BinExpr *>(a)->left)->val == name) val = static_cast<BinExpr *>(a)->right;
	return rest;
}

// `Task.each(items, f)`, `Task.map(items, f)`, `Task.fold(items, init, f, combine)` and `Thread.start(f, args)`: the receiver is the built-in class
bool Emitter::concStaticEmit(MethodCallExpr *m, Em &out) {
	if (!kNativeTasks) unsup("concurrency (Task, Thread) is VM-only on this platform: native tasks need Linux or macOS", m->line, m->col);
	gUsesConc = true;
	const std::string L = loc(m);
	const std::string cls = static_cast<VarExpr *>(m->object)->name;
	if (cls == "Thread") {
		gUsesThreads = true;
		TypeP tt = m->sty;
		if (!tt || tt->k != TK::Class || kindOf(tt) != K::HD || !m->spawnInner) unsup("Thread.start of a function value (only `Thread.start(name, args)` of a named function is native)", m->line, m->col);
		return spawnNamedEmit(m->spawnInner, tt, concElem(tt->args[0], true), m->line, m->col, L, ", -1, true", out);
	}
	std::vector<Expr *> a;
	for (Expr *x : m->args) if (!(x->type == ExprType::BINARY && static_cast<BinExpr *>(x)->op == TokenType::COLON)) a.push_back(x);
	const std::string &mn = m->method;
	if (a.size() != (mn == "fold" ? 4u : 2u)) unsup("Task." + mn + " with these arguments", m->line, m->col);
	TypeP it = a[0]->sty;
	K ik = it ? kindOf(it) : K::X;
	const bool flatIt = it && it->k == TK::List && (ik == K::LI || ik == K::LF || ik == K::LB);
	// N10: a list of strings, objects, tuples or lists: the plain loop over a copy (task_each_g / task_map_g / task_fold_g)
	const bool cellIt = it && it->k == TK::List && !flatIt && (ik == K::G || ik == K::LO) && xferTypeOk(it);
	if (!flatIt && !cellIt) unsup("Task." + mn + " over a collection that is not a list of int, float, bool, str, objects, tuples or lists (native tasks hold those)", m->line, m->col);
	Em items = ex(a[0]);
	if (items.big) unsup("Task." + mn + " over big ints", m->line, m->col);
	std::vector<std::string> fs;
	// every function given is a lambda whose captures (if any) are scalars (int, float, bool, str, fixed-width numbers) that it reads only: it keeps no state of its own, so the chunks of a
	// parallel run may each hold a copy (or, for `@const x`, read the caller's variable: the caller waits in the call). A list, dict, object, cell or `@x` capture keeps the plain loop.
	auto scalarCaps = [&](LambdaExpr *l) {
		std::set<std::string> names;
		bool wild = false;
		for (auto &c : l->captures) {
			if (c.mode == CopyMode::REF && !c.isConst) return false;
			if (c.wildcard) wild = true;
			else names.insert(c.name);
		}
		if (wild) { // `*`: every name the body uses that is a variable here
			std::set<std::string> declared, used;
			for (auto &p : l->params) declared.insert(p.name);
			visitStmts(l->body, [&](Stmt *st) {
				if (st->type == StmtType::LET) declared.insert(static_cast<LetStmt *>(st)->name);
				else if (st->type == StmtType::MULTI_LET) for (auto &n : static_cast<MultiLetStmt *>(st)->names) declared.insert(n);
				else if (st->type == StmtType::FOR_EACH) for (auto &n : static_cast<ForEachStmt *>(st)->loopVars) declared.insert(n);
				else if (st->type == StmtType::TRY) for (auto &ct : static_cast<TryStmt *>(st)->catches) if (!ct.binding.empty()) declared.insert(ct.binding);
			}, [&](Expr *x) { if (x->type == ExprType::VAR) used.insert(static_cast<VarExpr *>(x)->name); });
			for (auto &n : used) if (!declared.count(n) && find(n)) names.insert(n);
		}
		for (auto &n : names) {
			VarInfo *vi = find(n);
			if (!vi) return false;
			if (vi->global) continue; // a global is visible as it is (as for a capture-free lambda)
			const K k = vi->k;
			if (!(k == K::I || k == K::F || k == K::B || k == K::S || k == K::FX) || (k == K::I && bigT(vi->ty)) || vi->boxed || vi->typedBig) return false;
		}
		return true;
	};
	bool pure = true;
	for (size_t i = 1; i < a.size(); i++)
		if (!(mn == "fold" && i == 1)) {
			fs.push_back(ex(a[i]).c);
			const bool named = a[i]->type == ExprType::VAR && !find(static_cast<VarExpr *>(a[i])->name) && a[i]->sty && a[i]->sty->k == TK::Func; // a function of the program: it captures nothing
			pure = pure && (named || (a[i]->type == ExprType::LAMBDA && scalarCaps(static_cast<LambdaExpr *>(a[i]))));
		}
	const std::string pr = pure ? ", true" : "";
	const bool hooks = !dtorClasses.empty() || !copyClasses.empty();
	const std::string sp = pure && !hooks && cellIt && deepScalarList(it) ? ", true" : ""; // a list of lists or texts: every chunk copies its own elements
	if (mn == "each") { out = Em{std::string(cellIt ? "ys::tk::task_each_g(" : "ys::tk::task_each(") + items.c + ", " + fs[0] + (cellIt ? sp : pr) + ")", K::N, false, m->sty}; return true; }
	K rk = kindOf(m->sty);
	if (mn == "map") {
		if (cellIt || rk == K::G || rk == K::LO) {
			if (!(rk == K::LI || rk == K::LF || rk == K::LB || rk == K::G || rk == K::LO) || !xferTypeOk(m->sty)) unsup("Task.map giving a list of this element type", m->line, m->col);
			out = Em{"ys::tk::task_map_g<" + cppT(m->sty) + ">(" + items.c + ", " + fs[0] + sp + ")", rk, false, m->sty};
			return true;
		}
		if (!(rk == K::LI || rk == K::LF || rk == K::LB)) unsup("Task.map giving a list of this element type (native tasks hold flat lists of int, float and bool)", m->line, m->col);
		out = Em{std::string("ys::tk::task_map<") + elemCpp(rk) + ">(" + items.c + ", " + fs[0] + pr + ")", rk, false, m->sty};
		return true;
	}
	if (!(rk == K::I || rk == K::F || rk == K::B || rk == K::S) || bigT(m->sty)) unsup("Task.fold with an accumulator of this type", m->line, m->col);
	if (!a[1]->sty) a[1]->sty = m->sty; // a literal given for the generic accumulator keeps no type of its own
	Em init = ex(a[1]);
	std::string iv = init.c;
	if (rk == K::F && init.k == K::I) iv = "(double)(" + iv + ")";
	out = Em{std::string(cellIt ? "ys::tk::task_fold_g<" : "ys::tk::task_fold<") + cppT(m->sty) + ">(" + items.c + ", " + iv + ", " + fs[0] + ", " + fs[1] + pr + ")", rk, false, m->sty};
	return true;
}

bool Emitter::concMethodEmit(MethodCallExpr *m, Em &out) {
	if (m->object->type == ExprType::VAR && !m->object->sty && (static_cast<VarExpr *>(m->object)->name == "Task" || static_cast<VarExpr *>(m->object)->name == "Thread") && !find(static_cast<VarExpr *>(m->object)->name) && m->sty && (m->method == "each" || m->method == "map" || m->method == "fold" || m->method == "start"))
		return concStaticEmit(m, out);
	TypeP ot = m->object->sty;
	if (!ot || ot->k != TK::Class || !(tkName(ot->name) || ot->name == "channel" || ot->name == "mutex" || ot->name == "rwlock" || ot->name == "atomic" || ot->name == "selecth")) return false;
	if (!kNativeTasks) unsup("concurrency (Task, Channel, Mutex, Atomic, spawn, select) is VM-only on this platform: native tasks need Linux or macOS", m->line, m->col);
	if (kindOf(ot) != K::HD) unsup("a " + ot->str() + " whose element type native tasks cannot hold (int, float, bool, str and flat lists of them)", m->line, m->col);
	gUsesConc = true;
	const std::string L = loc(m), &mn = m->method;
	Expr *timeout = nullptr;
	concNamed(this, m, "timeout", timeout);
	std::vector<Expr *> pos;
	for (Expr *a : m->args)
		if (!(a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON)) pos.push_back(a);
		else if (a != nullptr && !timeout) unsup("a named argument of " + mn, m->line, m->col);
	auto valueOf = [&](Expr *a, TypeP want, bool deferXf = false) -> std::string {
		TypeP w = want ? want : a->sty;
		K wk = kindOf(w);
		const bool xfk = w && xferNew(w); // N7: an object, a nested list, a dict ...: the sender copies it (ys::xfer)
		if (!(concHeldKind(wk) || xfk) || (wk == K::I && bigT(w))) unsup("a value of type " + (a->sty ? a->sty->str() : std::string("?")) + " given to " + ot->name + "." + mn, m->line, m->col);
		Sink sk;
		sk.name = ot->name + "." + mn;
		sk.line = m->line;
		sk.col = m->col;
		const std::string cv = convE(a, wk, sk, w);
		return xfk && !deferXf ? "ys::xfer(" + cv + ")" : cv; // a select send case copies when its case is chosen (Select::send)
	};
	auto secs = [&](Expr *t) {
		Em e = ex(t);
		if (e.big || !(e.k == K::I || e.k == K::F)) unsup("a timeout of this type", m->line, m->col);
		return "(double)(" + e.c + ")";
	};
	K rk = m->sty ? kindOf(m->sty) : K::N;
	auto res = [&](const std::string &c, K k) { out = Em{c, k, false, m->sty}; return true; };
	auto elemT = [&](TypeP t) { return t->args.empty() ? std::string() : cppT(t->args[0]); };
	if (ot->name == "selecth") {
		const std::string sv = ex(m->object).c;
		if (mn == "recv" && pos.size() == 1) {
			TypeP ct = pos[0]->sty;
			if (!ct || ct->k != TK::Class || ct->name != "channel" || kindOf(ct) != K::HD) unsup("a select case on this channel", m->line, m->col);
			Em c = ex(pos[0]);
			selElems[sv].push_back(ct->args[0]);
			return res(sv + ".recv<" + elemT(ct) + ">(" + c.c + ")", K::N);
		}
		if (mn == "send" && pos.size() == 2) {
			TypeP ct = pos[0]->sty;
			if (!ct || ct->k != TK::Class || ct->name != "channel" || kindOf(ct) != K::HD) unsup("a select case on this channel", m->line, m->col);
			Em c = ex(pos[0]);
			selElems[sv].push_back(ct->args[0]);
			return res(sv + ".send<" + elemT(ct) + ">(" + c.c + ", " + valueOf(pos[1], ct->args[0], true) + ")", K::N);
		}
		if (mn == "wait" && pos.empty()) return res("(long long)" + sv + ".wait(" + L + ")", K::I);
		if (mn == "value" && pos.size() == 1 && pos[0]->type == ExprType::NUMBER) {
			size_t i = (size_t)static_cast<NumberExpr *>(pos[0])->val;
			auto it = selElems.find(sv);
			if (it == selElems.end() || i >= it->second.size()) unsup("select value", m->line, m->col);
			return res(sv + ".value<" + cppT(it->second[i]) + ">(" + std::to_string(i) + ")", kindOf(it->second[i]));
		}
		unsup("select method " + mn, m->line, m->col);
	}
	Em r = ex(m->object);
	if (tkName(ot->name)) {
		if (mn == "join" && pos.empty()) return res(r.c + ".join(" + L + ")", ot->args.empty() || ot->args[0]->k == TK::Any || ot->args[0]->k == TK::None ? K::N : rk);
		if (mn == "done" && pos.empty()) return res(r.c + ".done()", K::B);
		if (mn == "cancel" && pos.empty()) return res(r.c + ".cancel()", K::N);
		if (mn == "cancelled" && pos.empty()) return res(r.c + ".cancelled()", K::B);
		if (mn == "timed_out" && pos.empty()) return res(r.c + ".timed_out()", K::B);
		if (mn == "cancel_after" && pos.size() == 1) {
			if (pos[0]->sty && pos[0]->sty->k == TK::None) return res(r.c + ".cancel_after(0, " + L + ")", K::N);
			return res(r.c + ".cancel_after(" + secs(pos[0]) + ", " + L + ")", K::N);
		}
		unsup("Task." + mn, m->line, m->col);
	}
	if (ot->name == "channel") {
		TypeP el = ot->args[0];
		if (mn == "send" && pos.size() == 1) {
			if (timeout) return res(r.c + ".send_t(" + valueOf(pos[0], el) + ", " + secs(timeout) + ", " + L + ")", K::N);
			return res(r.c + ".send(" + valueOf(pos[0], el) + ", " + L + ")", K::N);
		}
		if (mn == "recv" && pos.empty()) {
			if (timeout) return res(r.c + ".recv_t(" + secs(timeout) + ", " + L + ")", rk);
			return res(r.c + ".recv(" + L + ")", rk);
		}
		if (mn == "try_send" && pos.size() == 1) return res(r.c + ".try_send(" + valueOf(pos[0], el) + ", " + L + ")", K::B);
		if (mn == "try_recv" && pos.empty()) {
			return res(r.c + ".try_recv(" + L + ")", rk);
		}
		if (mn == "close" && pos.empty()) return res(r.c + ".close()", K::N);
		if (mn == "is_closed" && pos.empty()) return res(r.c + ".is_closed()", K::B);
		if (mn == "len" && pos.empty()) return res(r.c + ".len()", K::I);
		if (mn == "capacity" && pos.empty()) return res(r.c + ".capacity()", K::I);
		unsup("Channel." + mn, m->line, m->col);
	}
	if (ot->name == "mutex") {
		if (mn == "lock" && pos.empty()) return res("ys::tk::lock_copy(" + r.c + ", " + L + ")", rk);
		unsup("Mutex." + mn, m->line, m->col);
	}
	if (ot->name == "rwlock") {
		if (mn == "read" && pos.empty()) return res("ys::tk::read_copy(" + r.c + ", " + L + ")", rk);
		if (mn == "write" && pos.empty()) return res("ys::tk::write_copy(" + r.c + ", " + L + ")", rk);
		unsup("RwLock." + mn + " (a result that is `T | None` is not native; use read() / write())", m->line, m->col);
	}
	// atomic
	TypeP el = ot->args[0];
	if ((mn == "load") && pos.empty()) return res(r.c + ".load()", rk);
	if ((mn == "store" || mn == "exchange" || mn == "wrapping_add" || mn == "wrapping_sub") && pos.size() == 1) return res(r.c + "." + mn + "(" + valueOf(pos[0], el) + ")", mn == "store" ? K::N : rk);
	if ((mn == "add" || mn == "sub" || mn == "fetch_add" || mn == "fetch_sub") && pos.size() == 1) return res(r.c + "." + mn + "(" + valueOf(pos[0], el) + ", " + L + ", " + quote(el->str()) + ")", rk);
	if (mn == "compare_exchange" && pos.size() == 2) return res(r.c + ".compare_exchange(" + valueOf(pos[0], el) + ", " + valueOf(pos[1], el) + ")", K::B);
	unsup("Atomic." + mn, m->line, m->col);
	return false;
}

// `t.id`, `t.name`, `current_task().name`
bool Emitter::concGetEmit(GetExpr *g, Em &out) {
	if (g->object->type == ExprType::CALL && !static_cast<CallExpr *>(g->object)->callee && static_cast<CallExpr *>(g->object)->name == "current_task" && static_cast<CallExpr *>(g->object)->res && static_cast<CallExpr *>(g->object)->res->kind == Resolved::Builtin) {
		if (!kNativeTasks) unsup("concurrency is VM-only on this platform: native tasks need Linux or macOS", g->line, g->col);
		gUsesConc = true;
		if (g->name == "name") { out = Em{"ys::tk::current_name()", K::S, false, g->sty}; return true; }
		if (g->name == "id") { out = Em{"ys::tk::current_id()", K::I, false, g->sty}; return true; }
		unsup("current_task()." + g->name, g->line, g->col);
	}
	TypeP ot = g->object->sty;
	if (!ot || ot->k != TK::Class || !tkName(ot->name)) return false;
	if (kindOf(ot) != K::HD) unsup("a Task whose result type native tasks cannot hold", g->line, g->col);
	gUsesConc = true;
	Em r = ex(g->object);
	if (g->name == "name") { out = Em{r.c + ".name()", K::S, false, g->sty}; return true; }
	if (g->name == "id") { out = Em{r.c + ".id()", K::I, false, g->sty}; return true; }
	unsup("Task." + g->name, g->line, g->col);
	return false;
}

// `let n = m.lock()`: the guard is held to the end of the scope and n is a reference to the value; `let x = __select_new(...)`: the select object
bool Emitter::concLetEmit(LetStmt *l, std::string &out, bool global) {
	if (!l->value || !l->sty) return false;
	if (l->value->type == ExprType::CALL && !static_cast<CallExpr *>(l->value)->callee && static_cast<CallExpr *>(l->value)->name == "__select_new") {
		Em e = ex(l->value);
		VarInfo &vi = declare(l->name, K::HD, true, l->line, l->col, l->sty);
		out += ind(1) + "ys::tk::Select " + vi.cpp + " = " + e.c + ";\n";
		return true;
	}
	if (l->value->type == ExprType::METHOD_CALL) {
		auto *m = static_cast<MethodCallExpr *>(l->value);
		const bool rwG = (m->method == "read" || m->method == "write") && m->args.empty() && m->object->sty && m->object->sty->k == TK::Class && m->object->sty->name == "rwlock";
		if (rwG) {
			if (!kNativeTasks) unsup("concurrency is VM-only on this platform: native tasks need Linux or macOS", l->line, l->col);
			if (global) unsup("a lock guard in a global variable", l->line, l->col);
			TypeP vt = m->object->sty->args.empty() ? nullptr : m->object->sty->args[0];
			K k = kindOf(vt);
			if (kindOf(m->object->sty) != K::HD || !(k == K::I || k == K::F || k == K::B || k == K::S || k == K::LI || k == K::LF || k == K::LB || xferNew(vt))) unsup("a lock guard of this value type", l->line, l->col);
			gUsesConc = true;
			const bool wr = m->method == "write";
			Em r = ex(m->object);
			VarInfo &vi = declare(l->name, k, false, l->line, l->col, vt);
			vi.aliasOk = true;
			vi.viaRef = true;
			vi.locked = true;
			std::string g = "g_" + vi.cpp;
			out += ind(1) + std::string("ys::tk::") + (wr ? "WriteGuard<" : "ReadGuard<") + cppT(vt) + "> " + g + "(" + r.c + ", " + loc(m) + ");\n";
			out += ind(1) + (wr && !l->isConst ? "" : "const ") + cppT(vt) + " &" + vi.cpp + " = " + g + ".ref();\n";
			return true;
		}
		if (m->method == "lock" && m->args.empty() && m->object->sty && m->object->sty->k == TK::Class && m->object->sty->name == "mutex") {
			if (!kNativeTasks) unsup("concurrency is VM-only on this platform: native tasks need Linux or macOS", l->line, l->col);
			if (global) unsup("a mutex guard in a global variable", l->line, l->col);
			TypeP vt = m->object->sty->args.empty() ? nullptr : m->object->sty->args[0];
			K k = kindOf(vt);
			if (kindOf(m->object->sty) != K::HD || !(k == K::I || k == K::F || k == K::B || k == K::S || k == K::LI || k == K::LF || k == K::LB || xferNew(vt))) unsup("a lock guard of this value type", l->line, l->col);
			gUsesConc = true;
			Em r = ex(m->object);
			VarInfo &vi = declare(l->name, k, false, l->line, l->col, vt);
			vi.aliasOk = true;
			vi.viaRef = true;
			vi.locked = true;
			std::string g = "g_" + vi.cpp;
			out += ind(1) + "ys::tk::Guard<" + cppT(vt) + "> " + g + "(" + r.c + ", " + loc(m) + ");\n";
			out += ind(1) + (l->isConst ? "const " : "") + cppT(vt) + " &" + vi.cpp + " = " + g + ".ref();\n";
			return true;
		}
	}
	return false;
}

// ---------------------------------------------------------------------------------------------- FFI (docs/ffi.md)
// An `extern` block was parsed into ordinary statements (src/parser_extern.cpp): a `let __ffib_N := __ffi_bind(H, "key")` per function and a function whose
// body is the generated `__ffi_call`. Native code does not run those: the let becomes "load the library and find the symbol, now" (the same ImportError as the VM,
// raised at the same point of the program) and the function body becomes a direct call through the resolved pointer.
std::string ffiCType(const ffi::Type &t) {
	if (t.ref) return std::string(t.k == ffi::K::Bool ? "bool" : t.k == ffi::K::Ptr ? "void *" : ffi::cTypeName(t.fw)) + " *";
	switch (t.k) {
	case ffi::K::Void: return "void";
	case ffi::K::Fixed: return ffi::cTypeName(t.fw);
	case ffi::K::Bool: return "bool";
	case ffi::K::Str: return "const char *";
	case ffi::K::OwnedStr: return "char *";
	default: return "void *"; // Ptr
	}
}

// what the native backend can call directly; anything else (structs, callbacks, buffers, lists, varargs) runs in the VM (`ymm file.ymm`)
bool ffiNative(const ffi::Sig &s, std::string &why) {
	if (!s.problems.empty()) { why = s.problems[0].msg; return false; }
	if (s.varargs) { why = "a variadic extern function"; return false; }
	auto ok = [&](const ffi::Type &t, bool res) {
		if (t.ref) return t.k == ffi::K::Fixed || t.k == ffi::K::Bool || (t.k == ffi::K::Ptr && !t.nullable);
		switch (t.k) {
		case ffi::K::Fixed: case ffi::K::Bool: return true;
		case ffi::K::Str: return true;
		case ffi::K::OwnedStr: return res;
		case ffi::K::Ptr: return !t.nullable;
		case ffi::K::Void: return res;
		default: return false;
		}
	};
	for (auto &p : s.params)
		if (!ok(p.second, false)) { why = "the parameter '" + p.first + "' of type " + p.second.text; return false; }
	if (!ok(s.ret, true)) { why = "the result type " + s.ret.text; return false; }
	return true;
}

void Emitter::ffiPrepare(const std::vector<Stmt *> &prog) {
	for (Stmt *st : prog) {
		if (!st) continue;
		if (st->type == StmtType::FUNC && !static_cast<FuncStmt *>(st)->ffiKey.empty()) static_cast<FuncStmt *>(st)->body.clear();
		if (st->type != StmtType::CLASS) continue;
		auto *c = static_cast<ClassStmt *>(st);
		if (!c->ffiKey.empty()) unsup("an extern struct (the VM passes structs through libffi; native support is not built yet)", c->line, c->col);
		for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody})
			for (Stmt *m : *body)
				if (m->type == StmtType::FUNC && !static_cast<FuncStmt *>(m)->ffiKey.empty()) static_cast<FuncStmt *>(m)->body.clear();
	}
}

// `local`: the block stands inside a function (the code goes where the block is, and the binding is recorded for ThreadAffinityError); else it is the program start
std::string Emitter::ffiBind(LetStmt *l, bool local) {
	if (l->name.compare(0, 7, "__ffis_") == 0) unsup("an extern struct (the VM passes structs through libffi; native support is not built yet)", l->line, l->col);
	auto *call = l->value && l->value->type == ExprType::CALL ? static_cast<CallExpr *>(l->value) : nullptr;
	if (!call || call->args.size() != 2 || call->args[1]->type != ExprType::STRING) unsup("an extern declaration of this shape", l->line, l->col);
	const std::string &key = static_cast<StringExpr *>(call->args[1])->val;
	ffi::Sig sig;
	ffi::parseKey(key, sig);
	std::string why;
	if (!ffiNative(sig, why)) unsup("extern " + sig.symbol + "(): " + why + " is not called directly by the native backend (the VM supports it)", l->line, l->col);
	uint64_t h = ffi::keyHash(key);
	std::string libs;
	for (auto &n : sig.libs) libs += (libs.empty() ? "" : ", ") + quote(n);
	std::string where = std::to_string(l->line) + ", " + std::to_string(l->col);
	std::string out, id = std::to_string(h);
	const std::string pad = "    ";
	if (sig.symbol.empty()) { // an empty block: the library is all it loads
		return pad + "ys::ffi_rt::resolve({" + libs + "}, \"\", " + where + ");\n";
	}
	const bool first = ffiDeclared.insert(h).second;
	if (first) {
		std::string ps;
		for (size_t i = 0; i < sig.params.size(); i++) ps += (i ? ", " : "") + ffiCType(sig.params[i].second);
		protos += "static " + ffiCType(sig.ret) + " (*ffi_fp_" + id + ")(" + (ps.empty() ? "void" : ps) + ") = nullptr;\nstatic void *ffi_fr_" + id + " = nullptr;\n";
	}
	// the pointer is written once per run of the block, always with the same value: a block inside a function can run in several threads
	const std::string store = local ? "__atomic_store_n((void **)&ffi_fp_" + id + ", (void *)ys::ffi_rt::resolve({" + libs + "}, " + quote(sig.symbol) + ", " + where + "), __ATOMIC_RELAXED);\n"
												 : "ffi_fp_" + id + " = (decltype(ffi_fp_" + id + "))ys::ffi_rt::resolve({" + libs + "}, " + quote(sig.symbol) + ", " + where + ");\n";
	out += pad + store;
	if (first && sig.ret.k == ffi::K::OwnedStr)
		out += pad + "ffi_fr_" + id + " = ys::ffi_rt::free_fn({" + libs + "}, " + quote(sig.freeName.empty() ? "free" : sig.freeName) + ", " + where + ");\n";
	out += pad + (local ? "ys::ffi_rt::opened(" : "ys::ffi_rt::opened_top(") + id + "ULL);\n";
	return out;
}
void Emitter::ffiTop(LetStmt *l) { top += ffiBind(l, false); }

std::string Emitter::ffiBody(FuncStmt *f) {
	ffi::Sig sig;
	ffi::parseKey(f->ffiKey, sig);
	std::string why;
	if (!ffiNative(sig, why)) unsup("extern " + sig.symbol + "(): " + why + " is not called directly by the native backend (the VM supports it)", f->line, f->col);
	std::string id = std::to_string(ffi::keyHash(f->ffiKey)), where = std::to_string(f->line) + ", " + std::to_string(f->col), fn = quote(sig.symbol);
	std::string args;
	for (size_t i = 0; i < sig.params.size() && i < f->params.size(); i++) {
		const ffi::Type &t = sig.params[i].second;
		std::string v = VN(f->params[i].name), a;
		if (t.ref) a = t.k == ffi::K::Ptr ? "(void **)&" + v + ".v" : "&" + v;
		else if (t.k == ffi::K::Ptr) a = "(void *)" + v + ".v";
		else if (t.k == ffi::K::Str) {
			std::string conv = "ys::ffi_rt::cstr(" + std::string(t.nullable ? "*" : "") + v + ", " + fn + ", " + quote(sig.params[i].first) + ", " + where + ")";
			a = t.nullable ? "(" + v + " ? " + conv + " : nullptr)" : conv;
		} else a = v;
		args += (i ? ", " : "") + a;
	}
	std::string call = "ffi_fp_" + id + "(" + args + ")";
	const std::string chk = "    ys::ffi_rt::check_thread(" + id + "ULL, " + fn + ", " + where + ");\n"; // ThreadAffinityError (a block that ran in a Thread.start thread); one relaxed load when no such block ran
	std::string pre = chk + (sig.errnoMark ? "    ys::ffi_rt::errno_pre();\n" : ""), post = sig.errnoMark ? "    ys::ffi_rt::errno_post();\n" : "";
	const ffi::Type &r = sig.ret;
	if (r.k == ffi::K::Void) return pre + "    " + call + ";\n" + post;
	std::string out = pre + "    auto _r = " + call + ";\n" + post;
	switch (r.k) {
	case ffi::K::Fixed: return out + "    return (" + fxCpp(r.fw) + ")_r;\n";
	case ffi::K::Bool: return out + "    return _r;\n";
	case ffi::K::Ptr: return out + "    return ys::fx::Ptr((uintptr_t)_r);\n";
	case ffi::K::Str: return out + "    return ys::ffi_rt::" + (r.nullable ? "str_opt(_r, " + fn + ", " + where + ")" : "str_result(_r, " + fn + ", " + quote(r.text) + ", " + where + ")") + ";\n";
	default: return out + "    return ys::ffi_rt::" + (r.nullable ? "owned_opt(_r, ffi_fr_" + id + ", " + fn + ", " + where + ")" : "owned_result(_r, ffi_fr_" + id + ", " + fn + ", " + quote(r.text) + ", " + where + ")") + ";\n";
	}
}

} // namespace ysemit
