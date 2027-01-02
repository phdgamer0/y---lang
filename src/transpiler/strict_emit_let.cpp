// Emitter: type conversion, `let` statements and the alias forms (`@`, `$`, `as`), multi-let.
// Part of the native backend emitter for `#mode=strict` files (see strict_emit_internal.hpp for the split).
#include "strict_emit_internal.hpp"
#include <regex>
#include "../strict_walk.hpp"

namespace ysemit {

// N5 (D202): `let x: T` without a value holds NoType in the VM until the first assignment. When every path assigns x before anything mentions it, the variable is an
// ordinary one with a default value; a read before the assignment (the VM prints NoType) stays refused.
static bool mentionsName(Stmt *s, const std::string &n) {
	bool hit = false;
	sw::visitStmt(s, [&](Stmt *st) {
		if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->name == n) hit = true;
		if (st->type == StmtType::MULTI_LET || st->type == StmtType::MULTI_ASSIGN || st->type == StmtType::DELETE || st->type == StmtType::CLASS) hit = true;
		if (st->type == StmtType::FOR_EACH) for (auto &v : static_cast<ForEachStmt *>(st)->loopVars) if (v == n) hit = true;
		if (st->type == StmtType::FUNC) {
			auto *f = static_cast<FuncStmt *>(st);
			if (f->name == n || f->hasCaptures) hit = true; // a nested function may see the variable: be careful
		}
	}, [&](Expr *e) {
		if (e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == n) hit = true;
		if (e->type == ExprType::LAMBDA) {
			auto *l = static_cast<LambdaExpr *>(e);
			if (!l->hasCaptures) hit = true;
			for (auto &c : l->captures) if (c.wildcard || c.name == n) hit = true;
		}
	});
	return hit;
}
static bool mentionsExpr(Expr *e, const std::string &n) {
	bool hit = false;
	sw::visit(e, [&](Expr *x) {
		if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == n) hit = true;
		if (x->type == ExprType::LAMBDA) hit = true;
	});
	return hit;
}
// false: some path mentions n before assigning it. assigned: every path that gets to the end of the block has assigned n (a path that returns, throws, breaks or continues counts)
static bool assignFlow(const std::vector<Stmt *> &b, size_t from, const std::string &n, bool &assigned) {
	assigned = false;
	for (size_t i = from; i < b.size(); i++) {
		Stmt *s = b[i];
		if (!s) continue;
		switch (s->type) {
		case StmtType::ASSIGN: {
			auto *a = static_cast<AssignStmt *>(s);
			if (a->target && a->target->type == ExprType::VAR && static_cast<VarExpr *>(a->target)->name == n && a->op == TokenType::ASSIGN) {
				if (mentionsExpr(a->value, n)) return false;
				assigned = true;
				return true;
			}
			if (mentionsName(s, n)) return false;
			break;
		}
		case StmtType::RETURN: case StmtType::THROW:
			if (mentionsName(s, n)) return false;
			assigned = true;
			return true;
		case StmtType::BREAK: case StmtType::CONTINUE:
			assigned = true;
			return true;
		case StmtType::IF: {
			auto *f = static_cast<IfStmt *>(s);
			if (mentionsExpr(f->condition, n)) return false;
			bool all = true, as = false;
			if (!assignFlow(f->body, 0, n, as)) return false;
			all = all && as;
			for (auto &el : f->elifs) {
				if (mentionsExpr(el.first, n)) return false;
				if (!assignFlow(el.second, 0, n, as)) return false;
				all = all && as;
			}
			if (f->elseBody.empty()) all = false;
			else { if (!assignFlow(f->elseBody, 0, n, as)) return false; all = all && as; }
			if (all) { assigned = true; return true; }
			break;
		}
		default:
			if (mentionsName(s, n)) return false;
			break;
		}
	}
	return true;
}
static bool findBlockOf(const std::vector<Stmt *> &b, Stmt *target, const std::vector<Stmt *> *&blk, size_t &idx) {
	for (size_t i = 0; i < b.size(); i++) {
		Stmt *s = b[i];
		if (!s) continue;
		if (s == target) { blk = &b; idx = i; return true; }
		switch (s->type) {
		case StmtType::IF: {
			auto *f = static_cast<IfStmt *>(s);
			if (findBlockOf(f->body, target, blk, idx)) return true;
			for (auto &el : f->elifs) if (findBlockOf(el.second, target, blk, idx)) return true;
			if (findBlockOf(f->elseBody, target, blk, idx)) return true;
			break;
		}
		case StmtType::WHILE: if (findBlockOf(static_cast<WhileStmt *>(s)->body, target, blk, idx)) return true; break;
		case StmtType::DO_WHILE: if (findBlockOf(static_cast<DoWhileStmt *>(s)->body, target, blk, idx)) return true; break;
		case StmtType::FOR: if (findBlockOf(static_cast<ForStmt *>(s)->body, target, blk, idx)) return true; break;
		case StmtType::FOR_EACH: if (findBlockOf(static_cast<ForEachStmt *>(s)->body, target, blk, idx)) return true; break;
		case StmtType::TRY: {
			auto *t = static_cast<TryStmt *>(s);
			if (findBlockOf(t->tryBlock, target, blk, idx)) return true;
			for (auto &c : t->catches) if (findBlockOf(c.body, target, blk, idx)) return true;
			if (findBlockOf(t->elseBlock, target, blk, idx) || findBlockOf(t->finallyBlock, target, blk, idx)) return true;
			break;
		}
		case StmtType::SWITCH: {
			auto *w = static_cast<SwitchStmt *>(s);
			for (auto &c : w->cases) if (findBlockOf(c.body, target, blk, idx)) return true;
			if (findBlockOf(w->defaultBody, target, blk, idx)) return true;
			break;
		}
		default: break;
		}
	}
	return false;
}

void Emitter::emitFunc0(FnInfo &fi) {
		FuncStmt *f = fi.f;
		BoxScope boxScope(*this, f); // D221
		stackListLocals(f);
		computePure();
		borrowSet = borrowNames(f, fi);
		stackSet = stackObjects(f);
		chSet = chDictLocals(f);
		iSet = idictLocals(f);
		intRangeVars.clear();
		std::string prologue;
		tryCatches.clear();
		refNames.clear();
		computeFacts(f);
		intAccumulators(f);
		markGuardedDivs(f);
		capBox = capBoxScan(f->body);
		for (auto &n : capRefNames(f->body, true)) refNames.insert(n);
		visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) {
			auto name = [&](Expr *e) {
				if (e && e->type == ExprType::OWNERSHIP) e = static_cast<OwnershipExpr *>(e)->expr;
				if (e && e->type == ExprType::VAR) refNames.insert(static_cast<VarExpr *>(e)->name);
			};
			if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF) name(x);
			const std::vector<Expr *> *args = nullptr;
			if (x->type == ExprType::CALL && x->res && x->res->decl) args = &static_cast<CallExpr *>(x)->args;
			else if (x->type == ExprType::METHOD_CALL && x->res && x->res->decl) args = &static_cast<MethodCallExpr *>(x)->args;
			if (args)
				for (size_t i = 0; i < args->size() && i < x->res->decl->params.size(); i++)
					if (x->res->decl->params[i].mode == CopyMode::REF) name((*args)[i]);
		});
		push();
		for (size_t i = 0; i < f->params.size(); i++) {
			const ParamSpec &p = f->params[i];
			VarInfo v;
			v.cpp = VN(p.name);
			v.k = kindOf(p.sty);
			v.ty = p.sty;
			if (p.isVariadic) {
				TypeP lt = variadicList(p);
				if (!lt) unsup("variadic parameter", f->line, f->col);
				variadicGuard(f, p.name, lt);
				v.ty = lt;
				v.k = kindOf(lt);
			}
			if (p.isKwargs) {
				TypeP dt = kwargsDict(p);
				if (!dt) unsup("keyword-collecting parameter", f->line, f->col);
				v.ty = dt;
				v.k = kindOf(dt);
			}
			v.aliasOk = !p.isVariadic && !p.isKwargs && !bigT(p.sty);
			v.viaRef = p.mode == CopyMode::REF;
			v.constRef = constRefP.count(&p);
			v.lockedDecl = p.mode != CopyMode::REF && v.k == K::I && !bigT(p.sty); // a by-value parameter is locked to its type in the VM: a store of a bigint says "locked variable"
			v.locked = p.mode == CopyMode::REF; // a reference parameter is the caller's variable: the VM words a failed store as for a locked variable
			v.boxed = isCellKind(v.k) && boxedNames.count(p.name) && p.mode != CopyMode::REF;
			if (cellP.count(&p)) { // the element's own cell, as in `let r = @rows[i]`
				v.boxed = v.isAlias = true;
				v.aliasOk = false;
				scopes.back()[p.name] = v;
				continue;
			}
			if (bigT(p.sty) && p.mode == CopyMode::REF) { v.dyn = v.typedBig = v.isAlias = true; }
			else if (bigT(p.sty)) { v.dyn = true; v.typedBig = true; prologue += "    ys::IOwn " + VN(p.name) + (p.sty->k == TK::BigInt ? "(ys::to_bg(" + PN(p.name) + "))" : "(" + PN(p.name) + ")") + ";\n"; } // (`int | bigint` keeps a small int as it is)
			if (fi.copyIn[i] && !v.boxed && !capBoxParam(p)) prologue += "    " + cppK(v.k, v.ty) + " " + VN(p.name) + " = " + PN(p.name) + ";\n";
			if (p.mode == CopyMode::DEEP && v.k == K::G && deepScalarList(p.sty) && !frozenStrs(p.sty) && !v.boxed && !capBoxParam(p) && mutatedNames(f->body).count(p.name)) prologue += "    " + VN(p.name) + " = ys::deep(" + VN(p.name) + ");\n"; // `$p`: the callee's own cells
			if (p.isConst && p.mode != CopyMode::REF && v.k == K::RG && libObjT(p.sty)) prologue += "    ys::set_const(" + (capBoxParam(p) ? PN(p.name) : VN(p.name)) + ");\n";
			if (v.boxed) prologue += "    auto " + VN(p.name) + " = ys::mkc<" + cppK(v.k, p.sty) + ">(std::move(" + PN(p.name) + "));\n";
			else if (capBoxParam(p)) {
				std::string T = cppK(v.k, p.sty);
				v.box = "bx_" + VN(p.name);
				v.capBoxed = true;
				prologue += "    auto " + v.box + " = std::make_shared<" + T + ">(std::move(" + PN(p.name) + "));\n    " + T + " &" + VN(p.name) + " = *" + v.box + ";\n";
			}
			scopes.back()[p.name] = v;
		}
		std::string sig;
		// GCC treats a function that only `main` calls as run-once and then optimises its loops for size (a constant `%` stays an idiv: 2.5x on a matrix product)
		const char *hotAttr = "__attribute__((hot)) ";
		if (toMode) { // the writer comes first; the same prologue, the same checks, the same body: only a return puts its text into the writer instead of giving it back
			const std::string ps = "ys::Wr &ys_wr_" + (csParams(fi, false).empty() ? std::string() : ", " + csParams(fi, false));
			if (fi.cls) sig = std::string(hotAttr) + "void " + CN(fi.cls->name) + "::" + fi.cpp + "__to(" + ps + ")";
			else { sig = std::string("static ") + hotAttr + "void " + fi.cpp + "__to(" + (fi.params.empty() ? "ys::Wr &ys_wr_" : "ys::Wr &ys_wr_, " + fi.params) + ")"; protos += sig + ";\n"; }
		}
		else if (fi.cls && cellMode) sig = std::string(hotAttr) + "ys::Cp<" + cppK(fi.ret, fi.retTy) + "> " + CN(fi.cls->name) + "::" + fi.cpp + "__cell(" + csParams(fi, false) + ")"; // generics v5.1: the cell twin of a method
		else if (fi.cls && refMode) sig = std::string(hotAttr) + cppK(fi.ret, fi.retTy) + " & " + CN(fi.cls->name) + "::" + fi.cpp + "__ref(" + csParams(fi, false) + ")"; // generics v5.1: the reference twin of a method
		else if (fi.cls) sig = std::string(hotAttr) + (fi.isCtor ? std::string("void") : fi.wide ? std::string("ys::Num") : cppK(fi.ret, fi.retTy) + (fi.retFld ? " &" : "")) + " " + CN(fi.cls->name) + "::" + fi.cpp + "(" + csParams(fi, false) + ")";
		else {
			sig = slotMode ? std::string("static ") + hotAttr + "size_t " + fi.cpp + "__slot(" + fi.params + ")" : cellMode ? std::string("static ") + hotAttr + "ys::Cp<" + cppK(fi.ret, fi.retTy) + "> " + fi.cpp + "__cell(" + fi.params + ")" : std::string("static ") + hotAttr + cppK(fi.ret, fi.retTy) + (fi.retRef ? " &" : "") + " " + fi.cpp + (exactMode ? "__x(" : "(") + fi.params + ")";
			protos += sig + ";\n";
		}
		cur = &fi;
		enterFnConsts(f);
		zeroSign = 0;
		std::string body;
		if (!f->ffiKey.empty()) body = ffiBody(f);
		else block(f->body, body, 1);
		pop();
		std::string inner;
		inner += std::string(pendOn ? "    ys::PendGuard _pg;\n" : "") + (exactMode ? std::string() : countCall(fi.leaf, f->line, "    "));
		if (fi.isCtor) inner += "    ys_init_" + fi.cls->name + "();\n";
		else if (fi.cls && !gValCls.count(fi.cls->name) && needsKeep(f)) inner += "    ys::op<ys::Obj> _keep(this);\n";
		inner += prologue + body;
		if (fi.ret == K::P) inner += "    return std::nullopt;\n";
		else if (fi.ret != K::N) inner += fallOff(f, fi, "    ");
		auto rit = recInfo.find(f);
		bool plainParams = true;
		for (auto &p : f->params) { K pk = kindOf(p.sty); if (!((pk == K::I && !bigT(p.sty)) || pk == K::F || pk == K::B) || p.mode == CopyMode::REF || p.isVariadic || p.isKwargs) plainParams = false; }
		if (proofsOn && rit != recInfo.end() && plainParams && !f->isCached && !fi.cls && !fi.leaf && !pendOn && prologue.empty() && !slotMode && !cellMode && !toMode && !fi.retRef && fi.retElem < 0 && fi.ret != K::P) {
			// B4 (docs/longtail.md "Native speed 3b proofs"): the depth below this call is at most p0 - lo + 1 frames, so one test at the entry decides:
			// room enough: the clone without a frame runs the whole recursion, else the checked version raises at the VM's depth
			std::string un = fi.cpp + "_u", ub = body;
			for (size_t at = 0; (at = ub.find(fi.cpp + "(", at)) != std::string::npos;) {
				bool word = at > 0 && (std::isalnum((unsigned char)ub[at - 1]) || ub[at - 1] == '_');
				if (!word) { ub.insert(at + fi.cpp.size(), "_u"); at += fi.cpp.size() + 2; } else at += fi.cpp.size();
			}
			std::string tail;
			if (fi.ret != K::N) tail = fallOff(f, fi, "    ");
			std::string usig = sig;
			usig.replace(usig.find(" " + fi.cpp + "(") + 1, fi.cpp.size(), un);
			protos += usig + ";\n";
			std::string args;
			for (size_t i = 0; i < f->params.size(); i++) args += (i ? ", " : "") + VN(f->params[i].name);
			defs += usig + " {\n" + ub + tail + "}\n";
			inner = "    if (ys::rec_ok(" + VN(f->params[rit->second.first].name) + ", " + std::to_string(rit->second.second) + "LL)) return " + un + "(" + args + ");\n" + inner;
		}
		if (guardMode) { guardInner = inner; cur = nullptr; fnConsts = nullptr; capBox.clear(); return; } // the copy that runs after the entry test: its text goes to the caller
		if (deoptMode) { deoptInner = inner; cur = nullptr; fnConsts = nullptr; capBox.clear(); return; } // sp13: the fast copy of the function being emitted: its text goes to the caller, nothing is defined
		if (proofsOn && !f->isCached && prologue.empty() && !slotMode && !cellMode && !refMode && !toMode && !pendOn && !fi.isCtor && !fi.wide && !fi.retFld && !fi.retRef && fi.retElem < 0 && rit == recInfo.end() && !getenv("YS_NO_DEOPT") &&
			(fi.ret == K::I || fi.ret == K::F || fi.ret == K::B || fi.ret == K::N) && !bigT(f->retSty) && deoptPure(f)) {
			const size_t nProtos = protos.size(), nDefs = defs.size(), nScopes = scopes.size(), nLoops = loops.size(), nBlk = blkPos.size(), nSm = smStack.size();
			FnInfo *keep = cur;
			deoptMode = true;
			deoptHit = false;
			deoptInner.clear();
			bool built = true;
			try { emitFunc0(fi); } catch (const Unsup &) { built = false; scopes.resize(nScopes); loops.resize(nLoops); blkPos.resize(nBlk); smStack.resize(nSm); }
			deoptMode = false;
			protos.resize(nProtos);
			defs.resize(nDefs);
			cur = keep;
			if (built && deoptHit) {
				const std::string R = fi.ret == K::N ? std::string("void") : cppK(fi.ret, fi.retTy);
				inner = "    static std::atomic<int> ys_deopts{0};\n    if (__builtin_expect(ys_deopts.load(std::memory_order_relaxed) < 4, 1)) {\n        try {\n            return [&]() -> " + R + " {\n" + deoptInner + "            }();\n        } catch (const ys::Deopt &) { ys_deopts.fetch_add(1, std::memory_order_relaxed); }\n    }\n" + inner; // (an exception costs about a microsecond, and a recursive function would run twice at every level: a function that needs BigInts stops trying)
			}
			deoptInner.clear();
		}
		if (proofsOn && !deoptMode && !f->isCached && prologue.empty() && !slotMode && !cellMode && !refMode && !toMode && !pendOn && !fi.isCtor && !fi.wide && !fi.retFld && !fi.retRef && fi.retElem < 0 && rit == recInfo.end() && !getenv("YS_NO_DEOPT") && !bigT(f->retSty)) {
			rng::Facts g;
			const std::string cond = entryGuard(f, fi, g);
			if (!cond.empty()) {
				const size_t nProtos = protos.size(), nDefs = defs.size(), nScopes = scopes.size(), nLoops = loops.size(), nBlk = blkPos.size(), nSm = smStack.size();
				FnInfo *keep = cur;
				guardMode = true;
				gf = std::move(g);
				guardInner.clear();
				bool built = true;
				try { emitFunc0(fi); } catch (const Unsup &) { built = false; scopes.resize(nScopes); loops.resize(nLoops); blkPos.resize(nBlk); smStack.resize(nSm); }
				guardMode = false;
				protos.resize(nProtos);
				defs.resize(nDefs);
				cur = keep;
				if (built) inner = "    if (" + cond + ") {\n        return [&]() -> " + (fi.ret == K::N ? std::string("void") : cppK(fi.ret, fi.retTy)) + " {\n" + guardInner + "        }();\n    }\n" + inner;
				guardInner.clear();
			}
		}
		if (fi.cls && !fi.isCtor && gValCls.count(fi.cls->name)) { // an object held in place: code this method runs can give its place another object or move it (a list that grows), so the body works on a copy
			const Writes &w = writesOf(f, true);
			if (w.all || w.obj) inner = "    return [&, *this]() mutable -> " + sig.substr(std::strlen(hotAttr), sig.find(" " + CN(fi.cls->name) + "::") - std::strlen(hotAttr)) + " {\n" + inner + "    }();\n";
		}
		if (f->isCached && !cachedIsPure(f)) {
			bool fast = (fi.ret == K::I || fi.ret == K::F || fi.ret == K::B) && !bigT(fi.retTy) && !f->params.empty(); // see ys::FastMemo: the body goes into a function of its own
			std::string types = cppK(fi.ret, fi.retTy), args;
			for (auto &p : f->params) {
				const K k = kindOf(p.sty);
				if ((k != K::I && k != K::B) || bigT(p.sty)) fast = false;
				types += ", " + cppK(k, p.sty);
				args += (args.empty() ? "" : ", ") + VN(p.name);
			}
			if (fast) {
				const std::string memo = fi.cpp + "_memo", first = fi.cpp + "_new";
				std::string fsig = sig;
				fsig.replace(fsig.find(" " + fi.cpp + "(") + 1, fi.cpp.size(), first);
				protos += fsig + ";\n";
				defs += "static ys::FastMemo<" + types + "> " + memo + ";\n" + fsig + " {\n" + inner + "}\n";
				defs += sig + " {\n" + depthCheck(inner) + "    return " + memo + "(" + first + ", " + args + ");\n}\n";
			} else defs += sig + " {\n" + depthCheck(inner) + memoWrap(f->params, fi.ret, fi.retTy, inner, "    ", false) + "}\n";
		}
		else if (!slotMode && !cellMode && !refMode && !toMode && !exactMode && (hasTwin(fi) || asksOnce(fi))) defs += depthTwins(fi, sig, inner, fi.cls ? csParams(fi, false) : fi.params);
		else defs += sig + " {\n" + inner + "}\n";
		cur = nullptr;
		fnConsts = nullptr;
		capBox.clear();
	}

std::string Emitter::typeWord(K k, TypeP t) {
		switch (k) {
		case K::I: return bigT(t) ? "bigint()" : "int()";
		case K::F: return "float()";
		case K::B: return "bool()";
		case K::S: return "string()";
		case K::FX: return std::string(t ? fwName(fxK(t)) : "int8") + "()";
		default: return "list()";
		}
	}

void Emitter::block(const std::vector<Stmt *> &ss, std::string &out, int depth) {
		ixFacts.clear();
		struct Facts { Emitter &em; ~Facts() { em.ixFacts.clear(); } } facts{*this};
		const size_t smBase = smStack.size();
		bool smDone = false, smTry = false;
		for (size_t i = 0; i < ss.size(); i++) {
			if (gSpawnTicks && !smDone && ss[i]->type == StmtType::LET && taskHandleType(static_cast<LetStmt *>(ss[i])->sty)) {
				smDone = true;
				smStack.push_back({"_sm" + std::to_string(++uniq), loops.size()});
				out += ind(depth) + "ys::tk::ScopeMark " + smStack.back().name + ";\n" + ind(depth) + "try {\n"; // N7: the handler merges task failures into the error that unwinds the block
				smTry = true;
			}
			blkPos.push_back({&ss, i}); stmt(ss[i], out, depth); blkPos.pop_back();
		}
		if (smTry) out += ind(depth) + "} catch (...) { " + smStack[smBase].name + ".unwind(); }\n";
		smStack.resize(smBase);
	}

	// a reference to an element of a list held in a field stays a C++ reference into the vector: it is sound while nothing can resize or replace that vector, so from the
	// statement after the binding to the last one that mentions the alias there may be no user code, no resizing method, no store into a list place
bool Emitter::elemRefSafe(const std::string &alias) {
		if (blkPos.empty()) return false;
		const std::vector<Stmt *> &ss = *blkPos.back().first;
		size_t from = blkPos.back().second + 1, last = from;
		auto mentions = [&](Stmt *st) {
			bool m = false;
			std::vector<Stmt *> one{st};
			visitStmts(one, [&](Stmt *x) {
				if (x->type == StmtType::LET && static_cast<LetStmt *>(x)->name == alias) m = true;
				if (x->type == StmtType::FOR_EACH) for (auto &n : static_cast<ForEachStmt *>(x)->loopVars) if (n == alias) m = true;
			}, [&](Expr *x) { if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == alias) m = true; });
			return m;
		};
		bool any = false;
		for (size_t j = from; j < ss.size(); j++) if (mentions(ss[j])) { last = j + 1; any = true; }
		if (!any) return true;
		static const std::set<std::string> keeps = {"length", "contains", "index", "count", "sum", "min", "max", "copy", "join", "sort", "reverse", "first", "last", "get", "find", "any", "all", "sorted"};
		bool safe = true;
		for (size_t j = from; j < last && safe; j++) {
			std::vector<Stmt *> one{ss[j]};
			visitStmts(one, [&](Stmt *x) {
				if (x->type == StmtType::FUNC || x->type == StmtType::DELETE || x->type == StmtType::MULTI_ASSIGN || x->type == StmtType::MULTI_LET) safe = false;
				if (x->type == StmtType::ASSIGN) { Expr *t = static_cast<AssignStmt *>(x)->target; K tk = t->sty ? kindOf(t->sty) : K::X; if (!(tk == K::I || tk == K::F || tk == K::B)) safe = false; }
			}, [&](Expr *x) {
				if (x->type == ExprType::LAMBDA) safe = false;
				if (x->type == ExprType::CALL && !(x->res && x->res->kind == Resolved::Builtin)) safe = false;
				if (x->type == ExprType::BINARY && x->res) safe = false;
				if (x->type == ExprType::METHOD_CALL) {
					auto *m = static_cast<MethodCallExpr *>(x);
					bool getter = false; // a method that only hands back a member: it cannot resize anything
					if (m->res && m->res->kind == Resolved::Method && m->res->decl) { auto fit = fns.find(m->res->decl); getter = fit != fns.end() && fit->second.retFld && m->res->decl->body.size() == 1; }
					if (getter) {}
					else if (!m->res || m->res->kind != Resolved::BuiltinMethod) safe = false;
					else if (m->object->sty && !keeps.count(m->method)) { K ok = kindOf(m->object->sty); if (ok != K::I && ok != K::F && ok != K::B && ok != K::S && ok != K::D) safe = false; }
				}
			});
		}
		return safe;
	}

	// the value of e converted for a store into a variable of kind `want`
std::string Emitter::conv(Em e, K want, const Sink &sk, int line, int col, TypeP wty) {
		if (want == K::RG && wty && (libValT(wty) || libClassType(wty) || fileUnionT(wty))) { // N3: a file / Path / Permission place (or a union of those with None / scalars) holds the VM's value
			if (e.k == K::RG) return e.c;
			if (e.k == K::NL) return "((void)(" + e.c + "), ys::V::none())";
			if (e.k == K::I || e.k == K::F || e.k == K::B || e.k == K::S) return vOf(e, line, col);
		}
		if (want == K::P) { // `T | None`: None, an optional of the same type, or a T
			if (!wty || !optInner(wty)) unsup("optional store without its type", line, col);
			if (e.k == K::NL) return cppT(wty) + "()";
			if (e.k == K::P) return e.c;
			if (e.k == K::N && e.ty && e.ty->k == TK::None) return "(" + e.c + ", " + cppT(wty) + "())"; // the value of a call that returns nothing is None
			Sink osk = sk; // the VM words a failed store into `int | None` differently from one into `int`
			std::string kd = sk.kind;
			osk.kind = kd == "ys::S_TYPED" ? "ys::S_OTYPED" : kd == "ys::S_PARAM" ? "ys::S_OPARAM" : kd == "ys::S_RETURN" ? "ys::S_ORETURN" : kd == "ys::S_FIELD" ? "ys::S_OFIELD" : sk.kind;
			if (kd == "ys::S_LOCKED" || kd == "ys::S_ELEM") unsup("optional store through this sink", line, col);
			return cppT(wty) + "(" + conv(e, kindOf(optInner(wty)), osk, line, col, optInner(wty)) + ")";
		}
		if (want == K::RG && wty && wty->k == TK::Any) return vOf(e, line, col); // the parameter of `length` as a value: any sized argument, handed to the VM as it is
		if (want == K::I && bigT(wty)) { // a declared bigint place takes an int or a BigInt as it is (the coercion to a BigInt happens at parameter entry and result: to_bg)
			if (e.k == K::B) return "ys::mk((long long)(" + e.c + "))";
			if (e.k != K::I) unsup("conversion to bigint", line, col);
			return e.big ? e.c : "ys::mk(" + e.c + ")";
		}
		if (want == K::I && e.k == K::RG && (!e.ty || e.ty->k == TK::Invalid)) e = Em{"ys::as_I(" + e.c + ")", K::I, true, tInt()}; // a property the library does not list (`any`): the VM's value, taken as an int where an int is declared
		if (want == K::I) {
			if (e.k == K::B) return "(long long)(" + e.c + ")";
			if (e.k == K::FX && e.ty && fxK(e.ty) != FW_NONE && !fwIsFloat(fxK(e.ty)) && fxK(e.ty) != FW_U64) return "(long long)(" + e.c + ")"; // a range bound of a fixed-width kind (the checker allows no other store of one into an int)
			if (e.k == K::F && std::string(sk.kind) == "ys::S_ELEM" && !e.c.empty() && e.c[0] != '\001') // a float put into a list[int] (append, insert, extend): the VM raises at run time (probed)
				return "((void)(" + e.c + "), ys::raise(\"TypeError\", \"Cannot put float() into list()[int()]\", " + std::to_string(line) + ", " + std::to_string(col) + "), 0LL)";
			if (e.k == K::P && e.ty && optInner(e.ty) && optInner(e.ty)->k == TK::Float && std::string(sk.kind) == "ys::S_ELEM" && !e.c.empty() && e.c[0] != '\001') // `float | None` appended to a list[int]: the VM names the kind of the value (probed)
				return "[&]() -> long long { auto o_ = " + e.c + "; ys::raise(\"TypeError\", o_ ? \"Cannot put float() into list()[int()]\" : \"Cannot put None() into list()[int()]\", " + std::to_string(line) + ", " + std::to_string(col) + "); }()";
			if (e.k != K::I) unsup("conversion to int (from kind " + std::to_string((int)e.k) + " " + (e.ty ? e.ty->str() : std::string("?")) + ")", line, col);
			if (ftOk(e)) return ftSink(e, sk);
			return e.big ? "ys::to_int(" + e.c + ", " + sk.args() + ")" : e.c;
		}
		if (want == K::F) {
			if (e.k == K::F) return e.c;
			if (e.k == K::I) return e.big ? "ys::tof(" + e.c + ")" : "(double)(" + e.c + ")";
			if (e.k == K::B) return "(double)(" + e.c + ")";
			if (e.k == K::NM) return "ys::num_tof(" + e.c + ")";
			unsup("conversion to float", line, col);
		}
		if (want == K::LX) { // a list of fixed-width numbers goes into a place of exactly its own type
			if (e.k != K::LX || (e.ty && wty && cppT(e.ty) != cppT(wty))) unsup("list of fixed-width numbers stored into a place of another type", line, col);
			return e.c;
		}
		if (want == K::FX) { // the checker has fixed the kind of every fixed-width store: it is the same C++ type
			if (e.k != K::FX || (e.ty && wty && cppT(e.ty) != cppT(wty))) unsup("conversion to a fixed-width number", line, col);
			return e.c;
		}
		if (want == K::NM) {
			// every store of a BigInt into an `int | float` place turns it into a float (probed: let, parameter, return, list element, append, assignment)
			if (e.k == K::NM) return "ys::num_store(" + e.c + ")";
			if (e.k == K::F) return "ys::Num(" + e.c + ")";
			if (e.k == K::I) return e.big ? "ys::num_store(" + e.c + ")" : "ys::Num((long long)(" + e.c + "))";
			if (e.k == K::B) return "ys::Num((long long)(" + e.c + "))";
			unsup("conversion to int | float", line, col);
		}
		if (want == K::U) {
			// a scalar goes in as the member kind it is (the checker allows no other conversion except int to float); a BigInt stays refused (the VM's wording per store place was not probed)
			if (!wty) unsup("union store without its type", line, col);
			std::string T = cppT(wty);
			if (e.k == K::U) return e.ty && cppT(e.ty) == T ? e.c : "ys::to_un<" + T + ">(" + (cellIn(e.c).empty() ? e.c : "ys::dr(" + cellIn(e.c) + ")") + ")"; // widening: every alternative of the source is one of the target
			if (e.k == K::NL) {
				if (!hasMember(wty, TK::None)) unsup("None into a union without None", line, col);
				return "ys::to_un_none<" + T + ">()";
			}
			if (e.k == K::P) return "ys::to_un<" + T + ">(" + e.c + ")";
			if (e.k == K::O && (isClassUnion(wty) || isGenUnion(wty))) {
				const SType *sc = classOfType(e.ty);
				if (!sc) unsup("object of this type into a union", line, col);
				TypeP mem = nullptr;
				for (auto *m : wty->args) if (m->k == TK::Class && classRelated(m->name, sc->name)) mem = m;
				if (!mem) unsup("object of another class into a union", line, col);
				std::string P = altCpp(mem);
				if (e.ty->k == TK::Union) { if (!hasMember(wty, TK::None)) unsup("a nullable object into a union without None", line, col); return "ys::to_un_obj<" + T + ", " + P + ">(" + e.c + ")"; }
				return T + "(std::in_place_type<" + P + ">, " + e.c + ")";
			}
			if (e.k == K::T && e.ty) { for (auto *m : wty->args) if (tupleAlt(m) && cppT(m) == cppT(e.ty)) return T + "(std::in_place_type<" + altCpp(m) + ">, " + e.c + ")"; }
			if (isList(e.k) || e.k == K::D || e.k == K::SE || e.k == K::G || e.k == K::LO || e.k == K::LX) { for (auto *m : wty->args) if (flatListT(m) && kindOf(m) == e.k && cppT(m) == cppT(e.ty)) return T + "(std::in_place_type<" + altCpp(m) + ">, ys::mkc<" + cppT(m) + ">(" + e.c + "))"; } // LT8B: a list into a union with a list member: a new cell with a copy (the VM copies on let, parameter, result)
			if (e.k == K::NM && hasMember(wty, TK::Float) && !hasMember(wty, TK::BigInt)) return "ys::to_un_num<" + T + ">(ys::num_store(" + e.c + "))"; // an `int | float` stored into a union: a BigInt becomes a float, as in every store
			if (e.big && e.k == K::I && hasMember(wty, TK::Float) && !hasMember(wty, TK::BigInt)) return "ys::to_un_num<" + T + ">(ys::num_store(" + e.c + "))"; // a BigInt stored into a union with a float member becomes that float (probed)
			if (e.k == K::I && hasMember(wty, TK::BigInt)) return "ys::to_un_int<" + T + ">(" + (e.big ? e.c : "ys::mk(" + e.c + ")") + ")"; // 8L
			if (e.big) unsup("bigint into a union of scalars", line, col);
			if (e.ty) for (auto *m : wty->args) if (genAlt(m) && kindOf(m) == e.k && cppT(m) == cppT(e.ty)) return T + "(std::in_place_type<" + altCpp(m) + ">, " + e.c + ")"; // S2: a fixed-width number, bytes, function or task handle: the member's own C++ type
			auto in = [&](const char *ct, const std::string &v) { return T + "(std::in_place_type<" + ct + ">, " + v + ")"; };
			if (e.k == K::I && hasMember(wty, TK::Int)) return in("long long", "(long long)(" + e.c + ")");
			if (e.k == K::I && hasMember(wty, TK::Float)) return in("double", "(double)(" + e.c + ")");
			if (e.k == K::F && hasMember(wty, TK::Float)) return in("double", "(double)(" + e.c + ")");
			if (e.k == K::B && hasMember(wty, TK::Bool)) return in("bool", "(bool)(" + e.c + ")");
			if (e.k == K::S && hasMember(wty, TK::Str)) return in("std::string", e.c);
			unsup("conversion to a union of scalars", line, col);
		}
		if (want == K::N && e.k == K::NL) return "nullptr"; // LT2: the argument of a None parameter
		if (want == K::O) {
			if (e.k == K::O) return e.c;
			if (e.k == K::NL) return "nullptr";
		}
		if (want == K::VC) { // LT3: a vector goes into a place of exactly its own type
			if (e.k != K::VC || !wty || !e.ty || e.ty->str() != wty->str()) unsup("vector stored into a place of another type", line, col);
			return e.c;
		}
		if (want == K::RG && jsonT(wty)) return e.k == K::RG ? e.c : vOf(e, line, col); // a store into json: the VM's value of any JSON-shaped native value
		if (want == K::RG && wty && isFxUnion(wty)) { // a store into `uint8 | uint16`: the VM's enforceType on the value (the first member it fits)
			bool ok = (e.k == K::RG && e.ty && e.ty->str() == wty->str()) || e.k == K::FX || (e.k == K::I && !e.big) || e.k == K::F || e.k == K::NL;
			if (!ok) unsup("conversion to a union of fixed-width types", line, col);
			std::string spec;
			std::vector<int> ks;
			bool none = false;
			for (auto *a : wty->args) { if (a->k == TK::Fixed) ks.push_back((int)fxK(a)); else none = true; }
			std::stable_sort(ks.begin(), ks.end(), [](int x, int y) { bool fx = fwIsFloat((uint8_t)x), fy = fwIsFloat((uint8_t)y); return fx != fy ? !fx : x < y; }); // the written order is not kept by the checker: integers first, then floats
			for (int k : ks) spec += (spec.empty() ? "" : " | ") + std::string(fwName((uint8_t)k));
			if (none) spec += " | None";
			return "ys::enforce_spec(" + vOf(e, line, col) + ", " + quote(spec) + ", " + std::to_string(line) + ", " + std::to_string(col) + ")";
		}
		if (want == K::RG && wty && isWideUnion(wty)) { // a store into `T | bigint`: the VM's enforceType on the value
			bool ok = (e.k == K::RG && (!e.ty || isWideUnion(e.ty))) || (e.k == K::FX && e.ty && !fwIsFloat(fxK(e.ty))) || (e.k == K::I && e.big) || (e.k == K::NL && wty->hasNone());
			if (!ok) unsup("conversion to a widening union", line, col);
			// the checker expanded the declared members to their widening families: the declared ones are those with no narrower member of the same signedness (their written order is not kept: by kind)
			std::vector<int> ks;
			for (auto *a : wty->args) {
				if (a->k != TK::Fixed) continue;
				int k = (int)fxK(a);
				bool succ = false;
				for (auto *b : wty->args) if (b->k == TK::Fixed && (int)fxK(b) < k && fwIsSigned(fxK(b)) == fwIsSigned(fxK(a))) succ = true;
				if (!succ) ks.push_back(k);
			}
			std::sort(ks.begin(), ks.end());
			std::string alts;
			for (int k : ks) alts += std::to_string(k) + ", ";
			alts += "-1";
			return "ys::wide_store(" + vOf(e, line, col) + ", {" + alts + "})";
		}
		if (want != e.k) unsup("value of another type in a store", line, col);
		if ((want == K::D || want == K::T || want == K::SE || want == K::FN) && (!wty || !e.ty || cppT(wty) != cppT(e.ty))) unsup("dict stored into a dict of another type", line, col);
		return e.c;
	}

std::string Emitter::convO(Expr *x, const Sink &sk) { return ctagIf(x, convE(x, K::O, sk)); }

std::string Emitter::convE(Expr *x, K want, const Sink &sk, TypeP wty) {
		bool negLit = x->type == ExprType::BINARY && static_cast<BinExpr *>(x)->unary && static_cast<BinExpr *>(x)->op == TokenType::MINUS && static_cast<BinExpr *>(x)->right->type == ExprType::NUMBER; // `-3`
		NumberExpr *litN = x->type == ExprType::NUMBER ? static_cast<NumberExpr *>(x) : negLit ? static_cast<NumberExpr *>(static_cast<BinExpr *>(x)->right) : nullptr;
		if (wty && (isFxUnion(wty) || (want == K::U && wty->k == TK::Union && isGenUnion(wty) && litN && std::fabs(litN->val) < 9e15 && [&] { for (auto *m : wty->args) if (m->k == TK::Fixed) return true; return false; }())) && litN && !litN->fw) { // the VM stores a plain number: its enforceType picks the member (the checker typed the literal as one of them)
			auto *n = litN;
			double nval = negLit ? -n->val : n->val;
			char buf[40];
			snprintf(buf, sizeof buf, "%.17g", nval);
			std::string d = buf;
			if (d.find_first_of(".eEn") == std::string::npos) d += ".0";
			return conv(n->isFloat ? Em{d, K::F} : Em{intLit((long long)nval), K::I}, want, sk, x->line, x->col, wty);
		}
		return conv(ex(x), want, sk, x->line, x->col, wty);
	}

	// one tag test per member that passes: `v is int` on `int | str` is one std::holds_alternative
	// a json value read by name or by index of one (`d["o"]`, `l[0]`): reading it twice (the test, then the `as` binding) changes nothing; the index and the element can only raise
bool Emitter::jsonPure(Expr *x) {
		if (!x || !x->sty || x->sty->k != TK::Json) return false;
		if (x->type == ExprType::VAR) return true;
		if (x->type != ExprType::INDEX) return false;
		auto *ix = static_cast<IndexExpr *>(x);
		return jsonPure(ix->base) || (ix->base && ix->base->sty && jsonT(ix->base->sty) && ix->base->sty->k != TK::Json && ix->base->type == ExprType::VAR && (ix->index->type == ExprType::STRING || ix->index->type == ExprType::NUMBER || ix->index->type == ExprType::VAR));
	}

// generics 6: `x is list[int]`. The VM checks the elements; here the type of the value is known, so the test is the alternative that holds it (an element type that is exactly
// the tested one) and the rule "an empty collection fails": a member whose elements are wider than the tested type (`list[int | str]` for `list[int]`) is refused
Em Emitter::elemTest(BinExpr *b) {
		bool neg = b->op == TokenType::IS_NOT;
		TypeP tt = static_cast<VarExpr *>(b->right)->isTy, st = b->left->sty;
		if (!tt || !st) unsup("an element type test without types", b->line, b->col);
		if (effectful(b->left)) unsup("an element type test of a value with effects", b->line, b->col);
		Em L = ex(b->left);
		std::string c;
		auto member = [&](TypeP a) -> std::string { // the test for one member type: "" never, "1" always (a tuple has its length in its type), else a C++ condition on the cell `v`
			if (a->k != tt->k || !strictTestOverlap(a, tt)) return "";
			if (!strictTestInside(a, tt)) unsup("an element test on a " + a->str() + " (its elements are wider than " + tt->str() + ")", b->line, b->col);
			if (tupleAlt(a)) return "1";
			if (flatListT(a)) return "!v->empty()";
			unsup("an element test on a " + a->str(), b->line, b->col);
			return "";
		};
		if (st->k != TK::Union && (st->k != tt->k || !strictTestOverlap(st, tt)))
			c = "((void)(" + L.c + "), false)"; // another kind of value (an instance of a generic where T is not a collection): the test is false
		else if (L.k == K::U) {
			TypeP ut = L.ty ? L.ty : st;
			if (ut->k != TK::Union) unsup("an element test on this union", b->line, b->col);
			for (TypeP a : ut->args) {
				std::string m = member(a);
				if (m.empty()) continue;
				std::string alt = altCpp(a), has = "std::holds_alternative<" + alt + ">(" + L.c + ")";
				std::string t = m == "1" ? has : "(" + has + " && [&](const auto &v) { return " + m + "; }(std::get<" + alt + ">(" + L.c + ")))";
				c += (c.empty() ? "" : " || ") + t;
			}
			if (c.empty()) c = "false";
		} else if (L.k == K::LI || L.k == K::LF || L.k == K::LB || L.k == K::G || L.k == K::D) {
			std::string m = member(st);
			c = m.empty() ? "((void)(" + L.c + "), false)" : "!(" + L.c + ").empty()";
		} else if (L.k == K::T) {
			std::string m = member(st);
			c = m.empty() ? "((void)(" + L.c + "), false)" : "((void)(" + L.c + "), true)";
		} else
			unsup("an element type test on this type", b->line, b->col);
		return Em{std::string(neg ? "(!(" : "(") + c + (neg ? "))" : ")"), K::B};
	}

// `args[0]`, `row[i]` of a list variable holding variants: it raises the same IndexError however often it is read, and changes nothing
bool Emitter::plainUnionIdx(Expr *x) {
	if (!x || x->type != ExprType::INDEX) return false;
	auto *ix = static_cast<IndexExpr *>(x);
	return ix->base->type == ExprType::VAR && ix->base->sty && ix->base->sty->k == TK::List && kindOf(ix->base->sty) == K::G && kindOf(x->sty) == K::U && (ix->index->type == ExprType::NUMBER || ix->index->type == ExprType::VAR) && !verFast.count(x);
}

Em Emitter::tagTest(const StrictTest &t, int line, int col) {
		TypeP st = t.src->sty;
		if (!st) unsup("type test without a type", line, col);
		Em L = ex(t.src);
		std::string once; // `f() is None`: the value is made once, then tested
		if (L.k != K::N && effectful(t.src) && !jsonPure(t.src) && !plainUnionIdx(t.src)) { // (one of type None is read once below)
			if (L.k == K::NL) unsup("type test of a value with effects", line, col);
			const std::string v = tmp();
			once = "\001 auto " + v + " = " + L.c + "; (void)" + v + "; ";
			L.c = v;
		}
		auto yes = [&](TypeP a) { return t.pick(a) != t.neg; };
		std::string c;
		if (L.k == K::U) {
			TypeP ut = L.ty ? L.ty : st;
			if (ut->k != TK::Union) unsup("type test on this union", line, col);
			std::string orr;
			for (TypeP a : ut->args) {
				if (a->k == TK::BigInt && altCpp(a) == "ys::Num" && t.pick(tInt())) { // `is int`, `typeof(x) === "integer"`: true for every whole number, small or not
					if (!t.neg) orr += (orr.empty() ? "" : " || ") + std::string("std::holds_alternative<ys::Num>(") + L.c + ")";
					continue;
				}
				if (a->k == TK::BigInt && altCpp(a) == "ys::Num") { // a small value in the bigint member is an int (the VM: `is bigint` asks for a value beyond 64 bits)
					if (!t.neg && t.pick(a)) orr += (orr.empty() ? "" : " || ") + std::string("(std::holds_alternative<ys::Num>(") + L.c + ") && ys::is_big(ys::num_I(std::get<ys::Num>(" + L.c + "))))";
					else if (t.neg && t.pick(a)) orr += (orr.empty() ? "" : " || ") + std::string("(std::holds_alternative<ys::Num>(") + L.c + ") && !ys::is_big(ys::num_I(std::get<ys::Num>(" + L.c + "))))";
					else if (t.neg) orr += (orr.empty() ? "" : " || ") + std::string("std::holds_alternative<ys::Num>(") + L.c + ")";
					continue;
				}
				if (yes(a)) orr += (orr.empty() ? "" : " || ") + std::string("std::holds_alternative<") + altCpp(a) + ">(" + L.c + ")";
			}
			c = orr.empty() ? "false" : orr;
		} else if (L.k == K::P) {
			TypeP inner = st->k == TK::Union ? optInner(st) : nullptr;
			if (!inner) unsup("type test on this optional", line, col);
			bool yi = yes(inner), yn = yes(tNone());
			c = yi && yn ? "true" : yi ? "(" + L.c + ").has_value()" : yn ? "!(" + L.c + ").has_value()" : "false";
		} else if (L.k == K::O && (st->k == TK::Class || st->k == TK::Union)) { // a nullable handle (`A | None`, or a union narrowed to it): the class test is the null test
			bool yc = false, yn = false;
			for (TypeP a : st->k == TK::Union ? st->args : std::vector<TypeP>{st}) { if (a->k == TK::None) yn = yn || yes(a); else yc = yc || yes(a); }
			c = yc && yn ? "((void)(" + L.c + "), true)" : yc ? "((" + L.c + ") != nullptr)" : yn ? "((" + L.c + ") == nullptr)" : "((void)(" + L.c + "), false)";
		} else if (L.k == K::NM) {
			bool yi = false, yf = false; // (after `if a is int: return` the static type is `float` alone)
			for (TypeP a : st->k == TK::Union ? st->args : std::vector<TypeP>{st}) { if (a->k == TK::Int || a->k == TK::BigInt) yi = yi || yes(a); if (a->k == TK::Float) yf = yf || yes(a); }
			c = yi && yf ? "true" : yi ? "!(" + L.c + ").isF" : yf ? "(" + L.c + ").isF" : "false";
		} else if (L.k == K::I || L.k == K::F || L.k == K::B || L.k == K::S || L.k == K::NL || (L.k == K::RG && libClassType(st))) { // (an optional narrowed to its library object)
			c = yes(st) ? "true" : "false";
		} else if (L.k == K::N && st && st->k == TK::None && !L.c.empty()) { // a field of type None: read it (it may raise), then the answer is static
			c = "((void)(" + L.c + "), " + (yes(st) ? "true" : "false") + ")";
		} else if (L.k == K::RG && fileUnionT(st)) { // N3: `file | None`, `file | bool`...: the VM's value, tested by ys::V::tag (0 None, 1 int, 3 float, 4 bool, 5 str, -1 the file)
			std::string orr;
			int nlib = 0, plib = 0;
			for (TypeP a : st->args) if (libValT(a) || libClassType(a)) { nlib++; if (yes(a)) plib++; }
			if (nlib > 1 && plib > 0) unsup("a type test between library objects of different types", line, col); // ys::V::tag cannot tell a file from a Path
			for (TypeP a : st->args) {
				if (!yes(a)) continue;
				int code = a->k == TK::None ? 0 : a->k == TK::Int ? 1 : a->k == TK::Float ? 3 : a->k == TK::Bool ? 4 : a->k == TK::Str ? 5 : -1;
				orr += (orr.empty() ? "" : " || ") + std::string("ys::V::tag(") + L.c + ") == " + std::to_string(code);
				if (code == 1) orr += " || ys::V::tag(" + L.c + ") == 2";
			}
			c = orr.empty() ? "false" : orr;
		} else if (L.k == K::RG && (isFxUnion(st) || isWideUnion(st) || fxOrNone(st))) { // `uint8 | int32`, `int16 | bigint`: the VM's own value, its kind asked of it
			std::string orr;
			for (TypeP a : st->args) {
				if (!yes(a)) continue;
				const std::string t1 = a->k == TK::None ? "ys::V::tag(" + L.c + ") == 0" : a->k == TK::BigInt ? "ys::V::tag(" + L.c + ") == 2" : "ys::v_fwk(" + L.c + ") == " + std::to_string((int)fxK(a));
				orr += (orr.empty() ? "" : " || ") + t1;
			}
			c = orr.empty() ? "false" : orr;
		} else if (L.k == K::RG && st->k == TK::Json) { // json: one kind test per member the test lets through (ys::json_kind: 0 None, 1 bool, 2 int, 3 bigint, 4 float, 5 str, 6 list, 7 dict)
			std::string orr;
			int code = 0;
			for (TypeP a : {tNone(), tBool(), tInt(), tBigInt(), tFloat(), tStr(), tList(tJson()), tDict(tStr(), tJson())}) {
				if (yes(a)) orr += (orr.empty() ? "" : " || ") + std::string("ys::json_kind(") + L.c + ") == " + std::to_string(code);
				code++;
			}
			c = orr.empty() ? "false" : orr;
		} else unsup("type test on this type", line, col);
		return Em{once.empty() ? "(" + c + ")" : once + c + "; })", K::B};
	}

	// the first statement of the block of an if / while may be `as n`: decide whether a string copy can be a reference
void Emitter::prepAs(const std::vector<Stmt *> &body) {
		if (body.empty() || body[0]->type != StmtType::LET || !static_cast<LetStmt *>(body[0])->asNarrow) return;
		auto *l = static_cast<LetStmt *>(body[0]);
		if (l->value->type == ExprType::OWNERSHIP || !(kindOf(l->sty) == K::S || (kindOf(l->sty) == K::O && l->sty->k == TK::Class)) || boxedNames.count(l->name)) return;
		Expr *src = l->value;
		if (src->type != ExprType::VAR) return;
		const std::string &v = static_cast<VarExpr *>(src)->name;
		VarInfo *vi = find(v);
		if (!vi || vi->global || vi->boxed || vi->isAlias || vi->dyn || !cur || !cur->f) return;
		bool bad = false;
		auto refTo = [&](Expr *x, const std::string &n) { // a reference to n: explicit, or an argument bound to an `@` parameter
			auto isV = [&](Expr *e) { if (e && e->type == ExprType::OWNERSHIP) e = static_cast<OwnershipExpr *>(e)->expr; return e && e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == n; };
			if (x->type == ExprType::OWNERSHIP && isV(x)) bad = true;
			const std::vector<Expr *> *args = nullptr;
			if (x->type == ExprType::CALL) args = &static_cast<CallExpr *>(x)->args;
			else if (x->type == ExprType::METHOD_CALL) args = &static_cast<MethodCallExpr *>(x)->args;
			if (args) for (size_t i = 0; i < args->size(); i++) if (isV((*args)[i]) && (!x->res || (x->res->decl && i < x->res->decl->params.size() && x->res->decl->params[i].mode == CopyMode::REF))) bad = true;
		};
		auto caps = [&](const std::vector<CaptureSpec> &cs) { for (auto &c : cs) if (c.wildcard || c.name == v) bad = true; };
		visitStmts(cur->f->body, [&](Stmt *st) { if (st->type == StmtType::FUNC) caps(static_cast<FuncStmt *>(st)->captures); }, [&](Expr *x) { refTo(x, v); if (x->type == ExprType::LAMBDA) caps(static_cast<LambdaExpr *>(x)->captures); }); // one anywhere in the function can change v behind the block
		if (bad) return;
		std::vector<Stmt *> rest(body.begin() + 1, body.end());
		auto root = [](Expr *t) { while (t && (t->type == ExprType::INDEX || t->type == ExprType::GET)) t = t->type == ExprType::INDEX ? static_cast<IndexExpr *>(t)->base : static_cast<GetExpr *>(t)->object; return t && t->type == ExprType::VAR ? static_cast<VarExpr *>(t)->name : std::string(); };
		visitStmts(rest, [&](Stmt *st) {
			if (st->type == StmtType::ASSIGN) { std::string r = root(static_cast<AssignStmt *>(st)->target); if (r == v || r == l->name) bad = true; }
			else if (st->type == StmtType::MULTI_ASSIGN) { for (auto *t : static_cast<MultiAssignStmt *>(st)->targets) { std::string r = root(t); if (r == v || r == l->name) bad = true; } }
			else if (st->type == StmtType::LET && (static_cast<LetStmt *>(st)->name == v || static_cast<LetStmt *>(st)->name == l->name)) bad = true;
			else if (st->type == StmtType::MULTI_LET) { for (auto &n : static_cast<MultiLetStmt *>(st)->names) if (n == v || n == l->name) bad = true; }
			else if (st->type == StmtType::FOR_EACH) { for (auto &n : static_cast<ForEachStmt *>(st)->loopVars) if (n == v || n == l->name) bad = true; }
			else if (st->type == StmtType::DELETE) bad = true;
		}, [&](Expr *x) { if (x->type == ExprType::INC_DEC || x->type == ExprType::OWNERSHIP || x->type == ExprType::LAMBDA) bad = true; refTo(x, l->name); if (x->type == ExprType::METHOD_CALL) { auto *m = static_cast<MethodCallExpr *>(x); if (aliasMutKind(m) && (root(m->object) == v || root(m->object) == l->name)) bad = true; } });
		if (!bad) asElide.insert(l);
	}

void Emitter::asLet(LetStmt *l, std::string &out, bool global) {
		if (global || !cur || !cur->f) unsup("`as` binding at the top level", l->line, l->col);
		Expr *val = l->value;
		bool isRef = val->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(val)->mode == CopyMode::REF;
		Expr *src = val->type == ExprType::OWNERSHIP ? static_cast<OwnershipExpr *>(val)->expr : val;
		if (src->type == ExprType::CALL && l->asNarrow && static_cast<CallExpr *>(src)->args.size() == 1 && fwFromName(static_cast<CallExpr *>(src)->name) != FW_NONE) { // `v is uint8 as n` reads `uint8(v)` (the parser); a union of the general variant holds the uint8 itself
			Expr *in = static_cast<CallExpr *>(src)->args[0];
			if (in->type == ExprType::VAR) if (VarInfo *iv = find(static_cast<VarExpr *>(in)->name)) if (iv->k == K::U) src = in;
		}
		TypeP st = src->sty, nt = l->sty;
		if (!st || !nt) unsup("`as` binding without types", l->line, l->col);
		K nk = kindOf(nt);
		if (st->k == TK::Json) { // `v is dict as d`: the value read out of the VM's by the narrowed type (a scalar by value, a list / dict stays the VM's own)
			if (val->type == ExprType::OWNERSHIP) unsup("`as @n` / `as $n` of a json value", l->line, l->col);
			if (nk == K::N || nk == K::X || (nk == K::RG && !jsonT(nt))) unsup("`as` binding of a json value to " + nt->str(), l->line, l->col);
			if (effectful(src) && !jsonPure(src)) unsup("`as` binding of a value with effects", l->line, l->col);
			Em L = ex(src);
			if (L.k != K::RG) unsup("`as` binding of this json value", l->line, l->col);
			finishLet(l->name, nk, false, fromV(L.c, nt, l->line, l->col).c, l->line, l->col, out, false, bigT(nt), nt);
			return;
		}
		const bool genNarrow = genAlt(nt) || flatListT(nt);
		if (!(nk == K::I || nk == K::F || nk == K::B || nk == K::S || nk == K::U || nk == K::O || (nk == K::T && tupleAlt(nt)) || genNarrow)) unsup("`as` binding of type " + nt->str(), l->line, l->col);
		if (val->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(val)->mode == CopyMode::DEEP && (nk == K::O || nk == K::U)) unsup("`as $n` of an object", l->line, l->col);
		if (bigT(nt)) unsup("`as` binding of a bigint", l->line, l->col);
		if (isRef && src->type != ExprType::VAR) unsup("`as @n` of a field or an element", l->line, l->col);
		if (effectful(src) && src->type != ExprType::GET && !plainUnionIdx(src)) unsup("`as` binding of a value with effects", l->line, l->col);
		Em L = ex(src);
		bool raw = false;
		if (src->type == ExprType::VAR) { // the variable itself, not the checker's narrowed view of it (a temporary): a reference must bind to the variable
			VarInfo *rv = find(static_cast<VarExpr *>(src)->name);
			if (rv && !rv->boxed && !rv->dyn && (rv->k == K::U || rv->k == K::P)) { L = Em{rv->cpp, rv->k, false, rv->k == K::U ? rv->ty : nullptr}; raw = true; }
		}
		std::string get;
		bool lval = true;
		if (L.k == K::U) {
			if (nk == K::U) { if (isRef) unsup("`as @n` of a part of a union", l->line, l->col); get = "ys::un_narrow<" + cppT(nt) + ">(" + L.c + ")"; lval = false; }
			else if (nt->k == TK::Class && nk == K::O && st->k == TK::Union && gUserClasses.count(nt->name) && [&] { for (auto *m : st->args) if (m->k == TK::Class && m->name == nt->name) return false; return true; }()) { // `v is Arr as a` with `v: Obj | int | ...`: the member that holds an Arr is the Obj handle
				TypeP base = nullptr;
				auto ci = classes.find(nt->name);
				if (ci != classes.end()) for (auto *m : st->args) if (m->k == TK::Class && !base) for (const CInfo *x : ci->second.mro) if (x->name == m->name) { base = m; break; }
				if (!base || isRef) unsup("`as` binding of a class that is not a member of the union", l->line, l->col);
				get = "ys::downcast<" + CN(nt->name) + ">(std::get<" + altCpp(base) + ">(" + L.c + "))";
				lval = false;
			}
			else if (flatListT(nt)) { // a list, dict or set member: the cell's container; a plain `as n` is a copy, `as @n` the very container (the VM)
				get = "(*std::get<" + altCpp(nt) + ">(" + L.c + "))";
				if (!isRef && (nk == K::G || nk == K::D || nk == K::SE)) { get = "ys::deep(" + get + ")"; lval = false; }
			}
			else if (nt->k == TK::Class || nk != K::U) get = "std::get<" + altCpp(nt) + ">(" + L.c + ")";
			else unsup("`as` binding of this union", l->line, l->col);
		} else if (L.k == K::P) {
			if (nk == K::U || (!raw && kindOf(st) != K::P)) unsup("`as` binding of this optional", l->line, l->col);
			get = "(*" + L.c + ")";
			if (nk == K::O && nt->k == TK::Class && gUserClasses.count(nt->name) && cppT(nt) != cppT(st->k == TK::Union ? optInner(st) : st)) { // `s is Circle as c` with s a `Shape | None`: the subclass handle
				if (isRef) unsup("`as @n` to a subclass", l->line, l->col);
				get = "ys::downcast<" + CN(nt->name) + ">(" + get + ")";
				lval = false;
			}
		} else if (const SType *sc = L.k == K::O ? classOfType(st) : nullptr; nk == K::O && sc && sc->k == TK::Class && nt->k == TK::Class && sc->name != nt->name && gUserClasses.count(nt->name) && sc->name != "object") { // `s is Circle as c` with s a Shape or a `Shape | None`: the subclass handle
			if (isRef) unsup("`as @n` to a subclass", l->line, l->col);
			get = "ys::downcast<" + CN(nt->name) + ">(" + L.c + ")";
			lval = false;
		} else if (L.k == K::NM) {
			if (nk != K::F || isRef) unsup("`as` binding of an `int | float`", l->line, l->col);
			get = "ys::num_f(" + L.c + ")";
			lval = false;
		} else if (L.k == K::O && nk == K::O && st->k == TK::Class && st->name == "object" && nt->k == TK::Class && gUserClasses.count(nt->name)) { // `o is C as v` on an `object()`: the handle of the class
			if (isRef) unsup("`as @n` of an `object()`", l->line, l->col);
			get = "ys::downcast<" + CN(nt->name) + ">(" + L.c + ")";
			lval = false;
		} else if (L.k == nk && nk != K::U) {
			get = L.c;
			lval = src->type == ExprType::VAR;
		} else unsup("`as` binding of this kind of value", l->line, l->col);
		bool tagged = false;
		if (constTags && nk == K::O && !isRef) { // the object is as const as where it was read: a const name, a part of a const object
			const std::string marked = ctagIf(src, get);
			tagged = marked != get;
			get = marked;
		}
		if (narrowConst.count(l) && nk == K::O && !isRef) { get = "ys::ctag(" + get + ")"; tagged = true; } // what is narrowed out of a const name stays const: a write through it raises the ConstError of the VM
		bool constRef = l->isConst;
		if (isRef) {
			if (!lval || L.k == K::NM) unsup("`as @n` of this value", l->line, l->col);
			VarInfo &vi = declare(l->name, nk, false, l->line, l->col, nt);
			vi.isAlias = true;
			vi.aliasOk = false;
			out += ind(1) + (constRef ? "const " : "") + cppK(nk, nt) + " &" + vi.cpp + " = " + get + ";\n";
			return;
		}
		if ((nk == K::S || nk == K::O) && lval && !tagged && asElide.count(l) && !boxedNames.count(l->name)) {
			VarInfo &vi = declare(l->name, nk, false, l->line, l->col, nt);
			vi.aliasOk = false;
			vi.isAlias = true;
			out += ind(1) + "const " + cppK(nk, nt) + " &" + vi.cpp + " = " + get + ";\n";
			return;
		}
		finishLet(l->name, nk, false, get, l->line, l->col, out, false, false, nt);
	}

	// escape analysis 1: `let c := C(args)` of a stack candidate: the object is a local of the C++ function, `c` a raw pointer to it. The count starts far above anything the
	// handles made to `this` inside methods can bring to 0, so the object is never deleted
void Emitter::stackLet(LetStmt *l, std::string &out) {
		auto *c = static_cast<CallExpr *>(l->value);
		CInfo &ci = classes[c->res->owner];
		FuncStmt *d = const_cast<FuncStmt *>(c->res->decl);
		VarInfo &vi = declare(l->name, K::O, l->isLocked, l->line, l->col, l->sty);
		vi.aliasOk = true;
		vi.borrowed = true;
		const std::string obj = "so_" + vi.cpp, C = CN(ci.name);
		out += ind(1) + C + " " + obj + ";\n" + ind(1) + obj + ".rc = 1ull << 40;\n" + (d ? "" : ind(1) + obj + ".ys_init_" + ci.name + "();\n"); // like the factory: the initialisers run here only when there is no constructor
		out += ind(1) + C + " *" + vi.cpp + " = &" + obj + ";\n";
		if (d) {
			Em e = bindCall(fns[d], c->args, c->line, c->col, vi.cpp, fns[d].cpp, K::N);
			out += ind(1) + "(void)" + e.c + ";\n";
		} else if (!c->args.empty()) unsup("arguments to a class without a constructor", l->line, l->col);
	}

std::string Emitter::rootName(Expr *x) {
	while (x && (x->type == ExprType::INDEX || x->type == ExprType::GET)) x = x->type == ExprType::INDEX ? static_cast<IndexExpr *>(x)->base : static_cast<GetExpr *>(x)->object;
	return x && x->type == ExprType::VAR ? static_cast<VarExpr *>(x)->name : "";
}

// a value whose parts (inner lists, dicts, objects) are shared when it is copied
bool Emitter::sharesInner(TypeP t) {
	if (!t || isStackArray(t)) return false; // (a stack_array and its rows are values: a copy copies them all)
	auto inner = [](TypeP e) { return e && (e->k == TK::List || e->k == TK::Dict || e->k == TK::Set || e->k == TK::Class); };
	if (t->k == TK::List || t->k == TK::Vector) return !t->args.empty() && inner(t->args[0]);
	if (t->k == TK::Dict) return t->args.size() > 1 && inner(t->args[1]);
	return false;
}

// does the body write INTO a part of `name` (`name[i][j] = v`, `name[i].append(v)`, `name[i].f = v`, `for @r in name`)? A write to `name` itself is no such write
bool Emitter::writesInner(const std::vector<Stmt *> &body, const std::string &name) {
	bool w = false;
	auto deep = [&](Expr *e) { int n = 0; for (; e && (e->type == ExprType::INDEX || e->type == ExprType::GET); e = e->type == ExprType::INDEX ? static_cast<IndexExpr *>(e)->base : static_cast<GetExpr *>(e)->object) n++; return n > 0 && e && e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == name; };
	visitStmts(body, [&](Stmt *s) {
		if (s->type == StmtType::ASSIGN) w = w || deep(static_cast<AssignStmt *>(s)->target);
		else if (s->type == StmtType::DELETE) w = w || deep(static_cast<DeleteStmt *>(s)->target);
		else if (s->type == StmtType::MULTI_ASSIGN) for (Expr *t : static_cast<MultiAssignStmt *>(s)->targets) w = w || deep(t);
		else if (s->type == StmtType::FOR_EACH) { auto *f = static_cast<ForEachStmt *>(s); for (size_t i = 0; i < f->collections.size(); i++) if (i < f->isRef.size() && f->isRef[i] && rootName(f->collections[i]) == name) w = true; }
	}, [&](Expr *x) {
		if (x->type == ExprType::INC_DEC) w = w || deep(static_cast<IncDecExpr *>(x)->expr);
		else if (x->type == ExprType::OWNERSHIP) w = w || (static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF && deep(static_cast<OwnershipExpr *>(x)->expr));
		else if (x->type == ExprType::METHOD_CALL && x->res && x->res->kind == Resolved::BuiltinMethod && !x->res->sig.empty() && x->res->sig[0] == '!') w = w || deep(static_cast<MethodCallExpr *>(x)->object);
	});
	return w;
}

void Emitter::letStmt(LetStmt *l, std::string &out, bool global) {
		struct AccMark { Emitter &e; LetStmt *l; ~AccMark() { if (!e.accLets.count(l)) return; auto it = e.scopes.back().find(l->name); if (it != e.scopes.back().end()) it->second.acc = true; } } accMark{*this, l};
		letNow = l;
		if (l->value && l->value->type == ExprType::BINARY && (static_cast<BinExpr *>(l->value)->op == TokenType::AND || static_cast<BinExpr *>(l->value)->op == TokenType::OR)) andOrCopy.insert(l->value);
		if (concLetEmit(l, out, global)) return;
		if (l->sty && l->sty->k == TK::Module) return; // `let const d := @f`: another name of the namespace `f`; calls through it resolve by the type
		if (kindOf(l->sty) == K::RG) { if (l->isConst && l->value && intRangeExpr(l->value)) intRangeVars.insert(l->name); else intRangeVars.erase(l->name); }
		if (l->asNarrow) { asLet(l, out, global); return; }
		if (l->name.compare(0, 5, "self.") == 0) { // a field created by the constructor
			if (!cur || !cur->isCtor || !cur->cls) unsup("let self.x outside a constructor", l->line, l->col);
			K fk = kindOf(l->sty);
			bool listOfVariadic = false; // 8L: `list(songs)` of the constructor's own `*songs`: the argument tuple is fresh, nothing else holds its strings
			if (l->value->type == ExprType::CALL && !static_cast<CallExpr *>(l->value)->callee && static_cast<CallExpr *>(l->value)->name == "list" && static_cast<CallExpr *>(l->value)->args.size() == 1 && static_cast<CallExpr *>(l->value)->args[0]->type == ExprType::VAR && cur->f)
				for (auto &p : cur->f->params) if (p.isVariadic && p.name == static_cast<VarExpr *>(static_cast<CallExpr *>(l->value)->args[0])->name) listOfVariadic = true;
			if (fk == K::G && !listOfVariadic && !gFieldInitOk(l)) unsup("list-of-strings field initialised from a non-literal (element sharing not probed)", l->line, l->col);
			Sink sk{"ys::S_FIELD", l->name.substr(5), l->line, l->col};
			TupSink sinkHere(*this, l->value, "Type mismatch for '" + l->name.substr(5) + "': ", "", l->line, l->col);
			bool ofConstParam = false; // its elements carry the marks the caller gave them (argMarks)
			if (l->value->type == ExprType::VAR)
				for (auto &p : cur->f->params) if (p.isConst && p.mode == CopyMode::SHALLOW && p.name == static_cast<VarExpr *>(l->value)->name) ofConstParam = true;
			std::string v = convE(l->value, fk, sk, l->sty);
			if (fk == K::O || fk == K::U) v = ctagIf(l->value, v); // an object out of a const source, a const parameter included, keeps its mark in the field
			else if (ofConstParam) markDone.insert(l->value);
			else v = ctagCont(l->value, v);
			const std::string field = "this->" + FLD(l->name.substr(5));
			if (refilled.count(cur->cls->name)) { // the field may hold the lists of a dead object
				const bool list = fk == K::LI || fk == K::LF || fk == K::LB || fk == K::G;
				if (list && l->value->type == ExprType::LIST && static_cast<ListExpr *>(l->value)->elements.empty()) { out += ind(1) + field + ".clear();\n"; return; }
				if (list && l->value->type == ExprType::OWNERSHIP && v.compare(0, 10, "(ys::deep(") == 0 && v.find('(', 10) == v.npos) { out += ind(1) + "ys::refill(" + field + ", " + v.substr(10, v.size() - 11) + ";\n"; return; } // `$xs`
			}
			out += ind(1) + field + " = " + (bigT(l->sty) ? "ys::Num(" + v + ")" : v) + ";\n";
			return;
		}
		K k = kindOf(l->sty);
		if (rxLet(l, out) || nthLet(l, out)) return;
		if (k == K::N && l->sty && l->sty->k == TK::None && l->value && !global && cur && cur->f) { // `let x: None = e`: e runs for its effects; every read of x is the literal None (a nullptr_t that the C++ never reads)
			Em e = ex(l->value);
			if (e.k != K::NL && e.k != K::N) unsup("None variable initialised with a value", l->line, l->col);
			out += ind(1) + "(void)(" + e.c + ");\n";
			VarInfo &vi = declare(l->name, K::N, l->spec == nullptr, l->line, l->col, l->sty);
			out += ind(1) + "[[maybe_unused]] std::nullptr_t " + vi.cpp + " = nullptr;\n";
			return;
		}
		if (k == K::X || k == K::N) unsup("variable type " + (l->sty ? l->sty->str() : std::string("?")), l->line, l->col);
		if (objKeyed(l->sty) && (global || !l->value || l->isConst || (l->value->type != ExprType::SET && l->value->type != ExprType::DICT))) unsup("set of objects or dict keyed by objects in a global or const variable", l->line, l->col);
		if (k == K::TO && (global || !l->value || (l->value->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(l->value)->mode == CopyMode::REF))) unsup("tuple of objects in a global variable or a reference to one", l->line, l->col);
		if (k == K::VC && (global || l->isConst)) {
			bool safe = !global && cur && cur->f; // 8H: a const vector that the function only reads (the VM would raise ConstError on a change; the native vector has no const flag)
			if (safe) {
				auto rootIs = [&](Expr *e) { while (e && e->type == ExprType::INDEX) e = static_cast<IndexExpr *>(e)->base; return e && e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == l->name; };
				visitStmts(cur->f->body, [&](Stmt *st) {
					if (st->type == StmtType::ASSIGN && rootIs(static_cast<AssignStmt *>(st)->target)) safe = false;
					else if (st->type == StmtType::DELETE || st->type == StmtType::MULTI_ASSIGN) safe = false;
					else if (st->type == StmtType::FOR_EACH) for (auto *c : static_cast<ForEachStmt *>(st)->collections) if (rootIs(c)) for (bool r : static_cast<ForEachStmt *>(st)->isRef) if (r) safe = false;
				}, [&](Expr *x) {
					if (x->type == ExprType::METHOD_CALL && rootIs(static_cast<MethodCallExpr *>(x)->object)) { const std::string &mn = static_cast<MethodCallExpr *>(x)->method; if (mn == "vector_reversal" || mn == "expand" || mn == "shrink") safe = false; }
					else if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF && rootIs(static_cast<OwnershipExpr *>(x)->expr)) safe = false;
					else if (x->type == ExprType::INC_DEC && rootIs(static_cast<IncDecExpr *>(x)->expr)) safe = false;
					else if (x->type == ExprType::CALL && x->res && x->res->decl) { auto *c = static_cast<CallExpr *>(x); for (size_t i = 0; i < c->args.size() && i < c->res->decl->params.size(); i++) if (c->res->decl->params[i].mode == CopyMode::REF && rootIs(c->args[i])) safe = false; }
				});
			}
			if (!safe) unsup(global ? "vector in a global variable" : "const vector", l->line, l->col);
		}
		if (k == K::VC && l->value && l->value->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(l->value)->mode == CopyMode::REF && (global || static_cast<OwnershipExpr *>(l->value)->expr->type != ExprType::VAR)) unsup("reference to a vector", l->line, l->col); // (a local name of a vector variable is a C++ reference to it)
		if (l->value && l->value->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(l->value)->mode == CopyMode::REF) { // LT3: `let r := @t[i]` of a tuple that holds lists: the VM refuses (probed)
			Expr *in = static_cast<OwnershipExpr *>(l->value)->expr;
			if (in->type == ExprType::INDEX && static_cast<IndexExpr *>(in)->base->type == ExprType::VAR && static_cast<IndexExpr *>(in)->base->sty && kindOf(static_cast<IndexExpr *>(in)->base->sty) == K::TL && !global) {
				out += ind(1) + "ys::raise(\"OwnershipError\", \"Cannot take reference of this type (tuple() elements cannot be referenced)\", " + std::to_string(l->value->line) + ", " + std::to_string(l->value->col) + ");\n";
				finishLet(l->name, k, l->spec == nullptr, cppT(l->sty) + "{}", l->line, l->col, out, false, false, l->sty);
				return;
			}
		}
		bool tlCopy = false; // LT3: `let u := t` makes a new tuple (its elements are const again)
		if (k == K::TL) {
			if (global || l->isConst || !l->value) unsup("list-holding tuple in a global or const variable", l->line, l->col);
			Expr *iv = l->value;
			if (iv->type == ExprType::TUPLE) { tlLetOk = true; tlLetName = l->name; tlPend.clear(); }
			else if (iv->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(iv)->mode == CopyMode::DEEP) {}
			else if (iv->type == ExprType::VAR && find(static_cast<VarExpr *>(iv)->name) && find(static_cast<VarExpr *>(iv)->name)->k == K::TL) tlCopy = true;
			else if ((iv->type == ExprType::CALL || iv->type == ExprType::METHOD_CALL) && iv->res && (iv->res->kind == Resolved::UserFunction || iv->res->kind == Resolved::Method)) {}
			else unsup("tuple that holds lists from this expression", l->line, l->col);
		}
		if (!l->value) {
			const std::vector<Stmt *> *blk = nullptr;
			size_t at = 0;
			bool as = false;
			if (!global && cur && cur->f && !l->isConst && (k == K::I || k == K::F || k == K::B || k == K::S || isList(k) || k == K::G || k == K::LO) && !bigT(l->sty) && l->sty && l->sty->k != TK::Union && findBlockOf(cur->f->body, l, blk, at) && assignFlow(*blk, at + 1, l->name, as)) {
				finishLet(l->name, k, l->spec == nullptr, k == K::I ? "0LL" : cppK(k, l->sty) + "{}", l->line, l->col, out, false, false, l->sty); // assigned on every path before it is read (N5)
				return;
			}
			unsup("declaration without a value", l->line, l->col);
		}
		if (!global && cur && stackSet.count(l->name) && l->value->type == ExprType::CALL) { stackLet(l, out); return; }
		if (k == K::VC && l->isLocked && !l->spec && l->value->type == ExprType::VAR && !global && cur && cur->f) { // `let u := v`: the VM shares the vector; the native copy is the same while neither name is changed in place (`u += w` makes a new vector: probed)
			const std::string vn = static_cast<VarExpr *>(l->value)->name;
			bool safe = !isConstName(l->name);
			auto rootIs = [&](Expr *e) { while (e && e->type == ExprType::INDEX) e = static_cast<IndexExpr *>(e)->base; return e && e->type == ExprType::VAR && (static_cast<VarExpr *>(e)->name == l->name || static_cast<VarExpr *>(e)->name == vn); };
			visitStmts(cur->f->body, [&](Stmt *st) {
				if (st->type == StmtType::ASSIGN && rootIs(static_cast<AssignStmt *>(st)->target) && static_cast<AssignStmt *>(st)->target->type != ExprType::VAR) safe = false;
				else if (st->type == StmtType::DELETE || st->type == StmtType::MULTI_ASSIGN) safe = false;
				else if (st->type == StmtType::FOR_EACH) for (auto *c : static_cast<ForEachStmt *>(st)->collections) if (rootIs(c)) for (bool r : static_cast<ForEachStmt *>(st)->isRef) if (r) safe = false;
			}, [&](Expr *x) {
				if (x->type == ExprType::METHOD_CALL && rootIs(static_cast<MethodCallExpr *>(x)->object)) { const std::string &mn = static_cast<MethodCallExpr *>(x)->method; if (mn == "vector_reversal" || mn == "expand" || mn == "shrink") safe = false; }
				else if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF && rootIs(static_cast<OwnershipExpr *>(x)->expr)) safe = false;
				else if (x->type == ExprType::INC_DEC && rootIs(static_cast<IncDecExpr *>(x)->expr)) safe = false;
				else if (x->type == ExprType::CALL && x->res && x->res->decl) { auto *c = static_cast<CallExpr *>(x); for (size_t i = 0; i < c->args.size() && i < c->res->decl->params.size(); i++) if (c->res->decl->params[i].mode == CopyMode::REF && rootIs(c->args[i])) safe = false; }
				else if (x->type == ExprType::LAMBDA) safe = false;
			});
			if (!safe) unsup("`:=` of a vector variable that is changed in place (the VM shares the vector since ruling 11 of 2026-12-14; the native backend copies it)", l->line, l->col);
		} else if (k == K::VC && l->isLocked && !l->spec && l->value->type == ExprType::VAR) unsup("`:=` of a vector variable (the VM shares the vector since ruling 11 of 2026-12-14; the native backend copies it)", l->line, l->col);
		if (l->value->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(l->value)->mode == CopyMode::DEEP) { // `$@x` copies the value of x
			auto *dv = static_cast<OwnershipExpr *>(l->value);
			if (dv->expr->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(dv->expr)->mode == CopyMode::REF && static_cast<OwnershipExpr *>(dv->expr)->expr->type == ExprType::VAR) dv->expr = static_cast<OwnershipExpr *>(dv->expr)->expr;
		}
		if (l->value->type == ExprType::TUPLE && (k == K::T) && !global) { // S23: the VM refuses a reference into a tuple when the tuple is built
			auto &els = static_cast<TupleExpr *>(l->value)->elements;
			bool hasRef = false, simple = true;
			for (Expr *e : els) {
				if (e->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(e)->mode == CopyMode::REF) { hasRef = true; break; }
				if (!(e->type == ExprType::NUMBER || e->type == ExprType::STRING || e->type == ExprType::BOOL || e->type == ExprType::VAR)) simple = false;
			}
			if (hasRef) {
				if (!simple) unsup("reference expression", l->line, l->col);
				out += ind(1) + "ys::raise(\"OwnershipError\", \"Cannot take a reference into a tuple (tuple elements cannot be referenced)\", " + std::to_string(l->line) + ", " + std::to_string(l->col) + ");\n";
				finishLet(l->name, k, l->spec == nullptr, cppT(l->sty) + "{}", l->line, l->col, out, false, false, l->sty);
				return;
			}
		}
		if (l->value->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(l->value)->mode == CopyMode::REF) { aliasLet(l, out, global); return; }
		if (!global && cur && cur->f && l->value && sharesInner(l->sty) && ((selfCs() && selfPlace(l->value)) || fieldHeld(l->value) || sharedLocals.count({cur->f, rootName(l->value)}))) { // `let g := self.l` shares the inner lists and objects: they are const when self is, or when the field holds a const value
			if (writesInner(cur->f->body, l->name)) unsup("a write to a list, dict or object that a local shares with a field of a const object (the VM raises ConstError)", l->line, l->col);
			sharedLocals.insert({cur->f, l->name});
		}
		if (l->value->type == ExprType::CALL && !global && cur && cur->f) { // S23: `let r = f(@x)` of a function that returns its reference parameter: r is that variable
			auto *c = static_cast<CallExpr *>(l->value);
			if (c->res && c->res->kind == Resolved::UserFunction && c->res->decl) {
				auto it = fns.find(c->res->decl);
				if (it != fns.end() && it->second.retElem >= 0) { // S24: r is a checked reference into the caller's list (the callee gives the slot)
					FnInfo &cf = it->second;
					Expr *ae = refArgVar(c, cf.retElem);
					VarInfo *lv = nullptr;
					std::string ln;
					if (ae) { ln = static_cast<VarExpr *>(ae)->name; lv = find(ln); }
					if (!lv || lv->gcnt.empty() || lv->global || lv->boxed || lv->isAlias || lv->dyn || lv->k == K::D || elemOf(lv->k) != k) unsup("function returning a reference into a list that the caller can resize (the list has no generation counter)", l->line, l->col);
					if (k == K::I && bigT(l->sty)) unsup("reference of this type", l->line, l->col);
					if ((l->sty && l->sty->k == TK::Union) || cppK(k, l->sty) != cppK(cf.ret, cf.retTy) || isConstName(l->name) || isConstName(ln) || global) unsup("reference of this type", l->line, l->col);
					erefCheck(l, ln, lv);
					Em e = ex(c);
					std::string pre = cf.cpp + "(";
					if (e.c.compare(0, pre.size(), pre) != 0 || e.big) unsup("function returning a reference called with computed arguments", l->line, l->col);
					VarInfo &vi = declare(l->name, k, l->spec == nullptr, l->line, l->col, nullptr);
					vi.viaRef = l->spec == nullptr; vi.eref = true; vi.aliasOk = false;
					out += ind(1) + "ys::ERef<std::decay_t<decltype(" + lv->cpp + ")>> " + vi.cpp + "{" + lv->gcnt + ", " + cf.cpp + "__slot(" + e.c.substr(pre.size()) + ", " + lv->gcnt + "->g};\n";
					return;
				}
				if (it != fns.end() && it->second.retRef) {
					Em e = ex(c);
					if (e.c.compare(0, 1, "\001") == 0 || e.big || e.k != k || cppK(k, l->sty) != cppK(e.k, e.ty ? e.ty : l->sty)) unsup("function returning a reference called with computed arguments or into another type", l->line, l->col);
					redeclNames.insert(l->name);
					VarInfo &vi = declare(l->name, k, l->spec == nullptr, l->line, l->col, l->sty);
					vi.isAlias = true; vi.aliasOk = true; vi.viaRef = l->spec == nullptr; vi.locked = vi.viaRef;
					out += ind(1) + cppK(k, l->sty) + " &" + vi.cpp + " = " + e.c + ";\n";
					return;
				}
			}
		}
		if (l->value->type == ExprType::METHOD_CALL && !global && cur && cur->f) { // a method that returns a member of its object: r is that member (a C++ reference); the object is kept alive for it
			auto *mc = static_cast<MethodCallExpr *>(l->value);
			if (mc->res && mc->res->kind == Resolved::Method && mc->res->decl) {
				auto it = fns.find(mc->res->decl);
				if (it != fns.end() && it->second.retFld) {
					FnInfo &cf = it->second;
					Em ro = ex(mc->object);
					bool simple = ro.k == K::O && !ro.c.empty() && ro.c.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_$>-.") == std::string::npos;
					Em e = ex(mc);
					std::string pre = "(" + ro.c + ")->";
					if (!simple || e.c.compare(0, pre.size(), pre) != 0 || e.big || e.k != k || cppK(k, l->sty) != cppK(e.k, e.ty ? e.ty : l->sty) || (k == K::I && bigT(l->sty)) || (l->sty && l->sty->k == TK::Union) || isConstName(l->name))
						unsup("function returning a reference called with computed arguments or into another type", l->line, l->col);
					if (cf.retFldElem && !elemRefSafe(l->name)) unsup("reference to a list element of a field that the code after the binding can resize", l->line, l->col);
					redeclNames.insert(l->name);
					VarInfo &vi = declare(l->name, k, l->spec == nullptr, l->line, l->col, l->sty);
					vi.isAlias = true; vi.aliasOk = true; vi.viaRef = l->spec == nullptr; vi.locked = vi.viaRef;
					std::string ko = "_ko" + std::to_string(++uniq);
					out += ind(1) + cppT(mc->object->sty) + " " + ko + " = " + ro.c + ";\n";
					out += ind(1) + cppK(k, l->sty) + " &" + vi.cpp + " = " + ko + "->" + e.c.substr(pre.size()) + ";\n";
					return;
				}
			}
		}
		{ // a result that is a reference to a member or a global, bound where the code above did not make an alias (a top-level let): the binding would take a copy
			const Resolved *rs = l->value->type == ExprType::CALL || l->value->type == ExprType::METHOD_CALL ? l->value->res : nullptr;
			if (rs && rs->decl) { auto fit = fns.find(rs->decl); if (fit != fns.end() && (fit->second.retFld || fit->second.retGlob)) unsup("function returning a reference bound outside a function", l->line, l->col); }
		}
		bool locked = l->spec == nullptr; // `:=`
		if (locked && k == K::I) {
			Em e = ex(l->value);
			if (e.big && !safeInt(l->value) && deoptMode && !global) { // sp13: in the fast copy the variable is an int64; a BigInt here sends the call to the ordinary copy
				deoptHit = true;
				Sink skd{"ys::S_DEOPT", l->name, l->line, l->col};
				finishLet(l->name, k, locked, "ys::to_int(" + e.c + ", " + skd.args() + ")", l->line, l->col, out, global);
				return;
			}
			if (e.big && !safeInt(l->value)) {
				// the VM keeps a BigInt in the variable (it stays an integer): hold a ys::I
				finishLet(l->name, k, locked, e.c, l->line, l->col, out, global, true);
				return;
			}
			Sink sk0{"ys::S_LOCKED", l->name, l->line, l->col};
			finishLet(l->name, k, locked, conv(e, K::I, sk0, l->line, l->col), l->line, l->col, out, global);
			return;
		}
		Sink sk{"ys::S_TYPED", l->name, l->line, l->col};
		if (locked) sk.kind = "ys::S_LOCKED";
		if (locked && k == K::P) unsup("inferred optional variable (the VM locks it to the type of its first value)", l->line, l->col);
		// (an inferred list of ints is checked like a declared one)
		if (l->value->type == ExprType::COMPREHENSION || l->value->type == ExprType::LIST) { compSinkExpr = l->value; compSinkPre = "Type mismatch for '" + l->name + "': "; compSinkLine = l->line; compSinkCol = l->col; compSinkPrint = false; }
		if (!locked && l->value->type == ExprType::TUPLE) { tupSinkExpr = l->value; tupSinkInto.clear(); tupSinkPre = "Type mismatch for '" + l->name + "': "; tupSinkLine = l->line; tupSinkCol = l->col; }
		if (k == K::VC && l->spec) vecTarget = l->sty;
		std::string v;
		if (k == K::RG && constTags && srcCont(l->value)) { // a json value is built afresh from the container: no cell of it carries a mark; a const variable cannot be written, a plain one could be
			if (!l->isConst) unsup("a const container converted into a json variable that is not const", l->line, l->col);
			markDone.insert(l->value);
			v = convE(l->value, k, sk, l->sty);
		} else v = (k == K::O || k == K::U) ? ctagIf(l->value, convE(l->value, k, sk, l->sty)) : ctagCont(l->value, convE(l->value, k, sk, l->sty));
		vecTarget = nullptr;
		tlLetOk = false;
		if (tlCopy) v = "ys::tl_copy(" + v + ")";
		if (l->isConst && k == K::RG && libObjT(l->sty)) v = "ys::const_of(" + v + ")"; // whoever gets the object from this variable gets it const
		bool vmx = k == K::VC && isMixed(l->value); // after the value is emitted: a literal records there that its kinds are mixed
		tupSinkExpr = nullptr;
		compSinkExpr = nullptr;
		std::vector<std::pair<size_t, std::string>> tlInherit;
		if (tlCopy) tlInherit = find(static_cast<VarExpr *>(l->value)->name)->tlSyncs;
		finishLet(l->name, k, locked, v, l->line, l->col, out, global, bigT(l->sty) && !locked, l->sty);
		if (vmx) find(l->name)->vmixed = true;
		if (l->isConst && !global && !tlCopy && l->value && plainConstLit(l->value) && (k == K::LI || k == K::LF || k == K::LB || k == K::G) && !getenv("YS_NO_PROOFS")) { VarInfo *cv = find(l->name); if (!cv->boxed && !cv->capBoxed && !cv->dyn && !cv->isAlias) cv->constLit = v; }
		if (k == K::TL) { find(l->name)->tlSyncs = tlCopy ? tlInherit : tlPend; tlPend.clear(); }

		if (l->isLocked && !locked && !bigT(l->sty)) scopes.back()[l->name].lockedDecl = true;
	}

Emitter::VRefInfo &Emitter::vrefInfo(FuncStmt *f) {
		auto it = vrefCache.find(f);
		if (it != vrefCache.end()) return it->second;
		VRefInfo &r = vrefCache[f];
		std::set<std::string> bad;
		bool lam = false;
		auto isRef = [](Expr *v) { return v && v->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(v)->mode == CopyMode::REF; };
		std::set<Expr *> srcOk;
		std::set<std::string> aliasLets; // `let q = @x`: a C++ reference, handled by the older rebinding rule
		std::vector<std::pair<std::string, std::string>> pairs;
		visitStmts(f->body, [&](Stmt *st) {
			if (st->type == StmtType::FUNC) lam = true;
			if (st->type == StmtType::LET && isRef(static_cast<LetStmt *>(st)->value)) aliasLets.insert(static_cast<LetStmt *>(st)->name);
			if (st->type == StmtType::ASSIGN) {
				auto *a = static_cast<AssignStmt *>(st);
				if (a->target->type != ExprType::VAR) return;
				const std::string &tn = static_cast<VarExpr *>(a->target)->name;
				if (a->op != TokenType::ASSIGN) { bad.insert(tn); return; }
				if (!isRef(a->value)) return;
				Expr *in = static_cast<OwnershipExpr *>(a->value)->expr;
				if (in->type == ExprType::VAR && static_cast<VarExpr *>(in)->name != tn && static_cast<VarExpr *>(in)->name != "self") { r.targets.insert(tn); r.srcs.insert(static_cast<VarExpr *>(in)->name); pairs.push_back({tn, static_cast<VarExpr *>(in)->name}); srcOk.insert(a->value); }
				else if (in->type == ExprType::GET && static_cast<GetExpr *>(in)->object->type == ExprType::VAR) { r.targets.insert(tn); srcOk.insert(a->value); }
			} else if (st->type == StmtType::MULTI_ASSIGN) { for (auto *t : static_cast<MultiAssignStmt *>(st)->targets) if (t->type == ExprType::VAR) bad.insert(static_cast<VarExpr *>(t)->name); }
			else if (st->type == StmtType::FOR_EACH) { for (auto &n : static_cast<ForEachStmt *>(st)->loopVars) bad.insert(n); }
			else if (st->type == StmtType::MULTI_LET) { for (auto &n : static_cast<MultiLetStmt *>(st)->names) bad.insert(n); }
		}, [&](Expr *x) {
			if (x->type == ExprType::LAMBDA) lam = true;
			if (x->type == ExprType::INC_DEC) visit(x, [&](Expr *y) { if (y->type == ExprType::VAR) bad.insert(static_cast<VarExpr *>(y)->name); });
		});
		visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) {
			if (x->type == ExprType::OWNERSHIP && !srcOk.count(x)) visit(static_cast<OwnershipExpr *>(x)->expr, [&](Expr *y) { if (y->type == ExprType::VAR) bad.insert(static_cast<VarExpr *>(y)->name); });
		});
		for (auto &p : f->params) bad.insert(p.name);
		if (lam) { r.targets.clear(); r.srcs.clear(); return r; }
		for (auto &pr : pairs) if (aliasLets.count(pr.second) || aliasLets.count(pr.first)) bad.insert(pr.first);
		for (auto i2 = r.targets.begin(); i2 != r.targets.end();) { if (bad.count(*i2)) i2 = r.targets.erase(i2); else ++i2; }
		return r;
	}

	// S24: the variable that is argument i of a call and bound by reference (`@x`, or a plain `x` for a reference parameter): the VarExpr, else null
Expr *Emitter::refArgVar(CallExpr *c, int i) {
		if (i < 0 || (size_t)i >= c->args.size()) return nullptr;
		Expr *a = c->args[i];
		if (a->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(a)->mode == CopyMode::REF) a = static_cast<OwnershipExpr *>(a)->expr;
		else if (a->type == ExprType::OWNERSHIP) return nullptr;
		return a->type == ExprType::VAR ? a : nullptr;
	}

void Emitter::listBumps(VarInfo &vi, const std::string &ln, std::string &out) {
		if (!cur || !cur->f || !letNow || letNow->name != ln || !letNow->value) return;
		ExprType it = letNow->value->type;
		const bool isDict = vi.k == K::D;
		if (!(it == ExprType::LIST || it == ExprType::DICT || it == ExprType::CALL || it == ExprType::METHOD_CALL || it == ExprType::COMPREHENSION)) return;
		bool hasRef = false, bad = false, touch = false;
		std::set<Expr *> okU, bumpU;
		std::vector<Stmt *> rebinds;
		std::vector<Stmt *> simple;
		// `let w = @l` (a reference to the variable): w is another name of l, so every mention of w counts as a mention of l (a name declared twice is refused)
		std::set<std::string> aliasN{ln};
		{
			int declsA = 0;
			visitStmts(cur->f->body, [&](Stmt *st) {
				if (st->type != StmtType::LET) return;
				auto *ls = static_cast<LetStmt *>(st);
				if (ls->name == ln) declsA++;
				Expr *v = ls->value;
				if (v && v->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(v)->mode == CopyMode::REF && static_cast<OwnershipExpr *>(v)->expr->type == ExprType::VAR && static_cast<VarExpr *>(static_cast<OwnershipExpr *>(v)->expr)->name == ln && !isDict) { aliasN.insert(ls->name); okU.insert(static_cast<OwnershipExpr *>(v)->expr); }
			}, [](Expr *) {});
			for (auto &n : aliasN) if (n != ln) {
				int d = 0;
				visitStmts(cur->f->body, [&](Stmt *st) {
					if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->name == n) d++;
					else if (st->type == StmtType::MULTI_LET) { for (auto &m : static_cast<MultiLetStmt *>(st)->names) if (m == n) d++; }
					else if (st->type == StmtType::FOR_EACH) { for (auto &m : static_cast<ForEachStmt *>(st)->loopVars) if (m == n) d++; }
				}, [](Expr *) {});
				for (auto &p : cur->f->params) if (p.name == n) d++;
				if (d != 1) bad = true;
			}
			if (declsA != 1) aliasN = {ln};
		}
		auto isL = [&](Expr *b) { return b && b->type == ExprType::VAR && aliasN.count(static_cast<VarExpr *>(b)->name); };
		visitStmts(cur->f->body, [&](Stmt *st) {
			if (st->type == StmtType::FUNC) bad = true;
			if (st->type == StmtType::FOR_EACH) { // S24: `for @v in l` whose body can kill the elements of l: the loop's references are ERefs of l's counter
				auto *fe = static_cast<ForEachStmt *>(st);
				if (fe->collections.size() == 1 && fe->loopVars.size() == 1 && !fe->isRef.empty() && fe->isRef[0] && isL(fe->collections[0]) && !isDict && !growSafeBody(fe->body, ln, fe->loopVars[0], cur->f->body) && !(aliasN.size() == 1 && [&] { std::set<Stmt *> rs; return rebindOnlyBody(fe->body, ln, rs); }())) { hasRef = true; okU.insert(fe->collections[0]); }
			}
			if (st->type == StmtType::EXPR || st->type == StmtType::LET || st->type == StmtType::ASSIGN || st->type == StmtType::DELETE) simple.push_back(st);
			if (st->type == StmtType::ASSIGN) {
				auto *a = static_cast<AssignStmt *>(st);
				if (isL(a->target)) {
					if (a->op == TokenType::PLUS_EQ || a->op == TokenType::ASSIGN) { okU.insert(a->target); touch = true; rebinds.push_back(st); } // `l += x` makes a new list too (the VM's reference stays on the old one)
				}
				else if (a->target->type == ExprType::INDEX && isL(static_cast<IndexExpr *>(a->target)->base) && static_cast<IndexExpr *>(a->target)->index->type == ExprType::SLICE) bumpU.insert(static_cast<IndexExpr *>(a->target)->base);
			} else if (st->type == StmtType::DELETE) {
				Expr *t = static_cast<DeleteStmt *>(st)->target;
				if (t->type == ExprType::INDEX && isL(static_cast<IndexExpr *>(t)->base)) bumpU.insert(static_cast<IndexExpr *>(t)->base);
			}
		}, [&](Expr *x) {
			if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF) {
				Expr *t = static_cast<OwnershipExpr *>(x)->expr;
				if (t->type == ExprType::INDEX && isL(static_cast<IndexExpr *>(t)->base)) hasRef = true;
			}
			if (x->type == ExprType::LAMBDA) bad = true;
			if (x->type == ExprType::CALL) { // S24: the argument of a function that returns a reference into that list
				auto *c = static_cast<CallExpr *>(x);
				if (c->res && c->res->kind == Resolved::UserFunction && c->res->decl) {
					auto fit = fns.find(c->res->decl);
					if (fit != fns.end() && fit->second.retElem >= 0 && (size_t)fit->second.retElem < c->args.size()) {
						Expr *ae = refArgVar(c, fit->second.retElem);
						if (ae && isL(ae)) { hasRef = true; touch = true; okU.insert(ae); }
					}
				}
			}
			if (x->type == ExprType::BINARY && (static_cast<BinExpr *>(x)->op == TokenType::PLUS || static_cast<BinExpr *>(x)->op == TokenType::STAR)) { // a new list
				if (isL(static_cast<BinExpr *>(x)->left)) okU.insert(static_cast<BinExpr *>(x)->left);
				if (isL(static_cast<BinExpr *>(x)->right)) okU.insert(static_cast<BinExpr *>(x)->right);
			}
			if (x->type == ExprType::INDEX && isL(static_cast<IndexExpr *>(x)->base) && !bumpU.count(static_cast<IndexExpr *>(x)->base)) okU.insert(static_cast<IndexExpr *>(x)->base);
			else if (x->type == ExprType::BINARY && (static_cast<BinExpr *>(x)->op == TokenType::IS || static_cast<BinExpr *>(x)->op == TokenType::IS_NOT || static_cast<BinExpr *>(x)->op == TokenType::STRICT_EQ || static_cast<BinExpr *>(x)->op == TokenType::STRICT_NEQ || static_cast<BinExpr *>(x)->op == TokenType::EQ || static_cast<BinExpr *>(x)->op == TokenType::NEQ) && static_cast<BinExpr *>(x)->left) { // `a is b`, `a === b`, `a == b` only read both lists
				okU.insert(static_cast<BinExpr *>(x)->left);
				okU.insert(static_cast<BinExpr *>(x)->right);
			} else if (x->type == ExprType::CALL) {
				auto *c = static_cast<CallExpr *>(x);
				if (!c->callee && (isPrintFn(c->name) || c->name == "length")) for (auto *a : c->args) okU.insert(a);
			} else if (x->type == ExprType::METHOD_CALL) {
				auto *m = static_cast<MethodCallExpr *>(x);
				if (isL(m->object) && m->res && m->res->kind == Resolved::BuiltinMethod && !m->res->sig.empty()) {
					if (m->res->sig[0] != '!' || m->method == "append" || m->method == "extend" || m->method == "fill" || m->method == "update" || m->method == "merge" || m->method == "get_or_insert") { okU.insert(m->object); if (m->res->sig[0] == '!') touch = true; }
					else bumpU.insert(m->object);
				}
			}
		});
		if (!hasRef || bad) return;
		// a copy of the list (`let t = l`, `let t = $l`) is a new list
		visitStmts(cur->f->body, [&](Stmt *st) {
			if (st->type != StmtType::LET) return;
			Expr *v = static_cast<LetStmt *>(st)->value;
			if (v && v->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(v)->mode == CopyMode::DEEP) v = static_cast<OwnershipExpr *>(v)->expr;
			if (isL(v)) { okU.insert(v); touch = true; }
		}, [](Expr *) {});
		std::set<Expr *> pending = bumpU;
		std::vector<Stmt *> sts;
		for (Stmt *st : simple) {
			bool has = false;
			auto E = [&](Expr *e) { visit(e, [&](Expr *x) { if (pending.erase(x)) has = true; }); };
			switch (st->type) {
			case StmtType::EXPR: E(static_cast<ExprStmt *>(st)->expr); break;
			case StmtType::LET: E(static_cast<LetStmt *>(st)->value); break;
			case StmtType::ASSIGN: E(static_cast<AssignStmt *>(st)->target); E(static_cast<AssignStmt *>(st)->value); break;
			case StmtType::DELETE: E(static_cast<DeleteStmt *>(st)->target); break;
			default: break;
			}
			if (has) sts.push_back(st);
		}
		if (!pending.empty() || (sts.empty() && !touch && !isDict) || (vi.k == K::LO && sts.empty())) return; // 8F: a list of objects gets a counter only for a statement that really kills its references
		bool other = false;
		visitStmts(cur->f->body, [](Stmt *) {}, [&](Expr *x) { if (isL(x) && !okU.count(x) && !bumpU.count(x)) other = true; });
		if (other) return;
		vi.gcnt = vi.cpp + "_g";
		std::string V = "std::decay_t<decltype(" + vi.cpp + ")>";
		out += ind(1) + "ys::LG<" + V + "> " + vi.gcnt + " = std::make_shared<ys::LCore<" + V + ">>(&" + vi.cpp + ");\n";
		bumpStmts[vi.gcnt] = sts;
		for (Stmt *st : sts) bumpAfter[st].push_back(vi.gcnt);
		for (Stmt *st : rebinds) rebindList[st] = {vi.gcnt, vi.cpp};
	}

	// the reference `q` of a list with a generation counter: q may be mentioned only as an argument of println / print / typeof, or as the target of `q = v`,
	// and no statement that bumps the counter mentions q (the VM's order of the kill and the read inside one statement is not matched)
void Emitter::erefCheck(LetStmt *l, const std::string &ln, VarInfo *lv) {
		const std::string &qn = l->name;
		int decls = 0;
		for (auto &p : cur->f->params) if (p.name == qn || p.name == ln) decls++;
		bool bad = false;
		std::set<Expr *> okQ;
		visitStmts(cur->f->body, [&](Stmt *st) {
			if (st->type == StmtType::LET && (static_cast<LetStmt *>(st)->name == qn || static_cast<LetStmt *>(st)->name == ln)) decls++;
			else if (st->type == StmtType::MULTI_LET) { for (auto &n : static_cast<MultiLetStmt *>(st)->names) if (n == qn || n == ln) decls++; }
			else if (st->type == StmtType::FOR_EACH) { for (auto &n : static_cast<ForEachStmt *>(st)->loopVars) if (n == qn || n == ln) decls++; }
			else if (st->type == StmtType::MULTI_ASSIGN) { for (auto *t : static_cast<MultiAssignStmt *>(st)->targets) if (t->type == ExprType::VAR && (static_cast<VarExpr *>(t)->name == qn || static_cast<VarExpr *>(t)->name == ln)) bad = true; }
			else if (st->type == StmtType::ASSIGN) {
				auto *a = static_cast<AssignStmt *>(st);
				if (a->target->type == ExprType::VAR && static_cast<VarExpr *>(a->target)->name == qn) { if (a->op == TokenType::ASSIGN && a->value->type != ExprType::OWNERSHIP) okQ.insert(a->target); else bad = true; }
				if (a->target->type == ExprType::VAR && static_cast<VarExpr *>(a->target)->name == ln && a->op != TokenType::PLUS_EQ && a->op != TokenType::ASSIGN) bad = true;
			}
		}, [&](Expr *x) {
			if (x->type == ExprType::CALL) {
				auto *c = static_cast<CallExpr *>(x);
				if (!c->callee && c->res && c->res->kind == Resolved::Builtin && (isPrintFn(c->name) || c->name == "typeof")) for (auto *a : c->args) okQ.insert(a);
			}
		});
		// any plain read of q is fine (ExprType::VAR emits q.val(): ReferenceError when dead); not inside `@q` / `$q` or a lambda (a reference to the reference, a capture)
		visitStmts(cur->f->body, [](Stmt *) {}, [&](Expr *x) {
			if (x->type == ExprType::OWNERSHIP || x->type == ExprType::LAMBDA) visit(x, [&](Expr *y) { if (y->type == ExprType::VAR && static_cast<VarExpr *>(y)->name == qn) bad = true; });
		});
		for (Stmt *st : bumpStmts[lv->gcnt]) { // a bumping statement may not mention q
			auto E = [&](Expr *e) { visit(e, [&](Expr *x) { if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == qn) bad = true; }); };
			if (st->type == StmtType::EXPR) E(static_cast<ExprStmt *>(st)->expr);
			else if (st->type == StmtType::LET) E(static_cast<LetStmt *>(st)->value);
			else if (st->type == StmtType::ASSIGN) { E(static_cast<AssignStmt *>(st)->target); E(static_cast<AssignStmt *>(st)->value); }
			else if (st->type == StmtType::DELETE) E(static_cast<DeleteStmt *>(st)->target);
		}
		if (bad || decls > 2) unsup("reference into a list that the function changes, passes on or reassigns", l->line, l->col);
	}

void Emitter::elemERef(LetStmt *l, IndexExpr *ix, VarInfo *lv, std::string &out) {
		const bool isDict = lv->k == K::D;
		K ek = isDict ? kindOf(lv->ty->args[1]) : lv->k == K::LO ? K::O : elemOf(lv->k);
		if (isDict && !(ek == K::I || ek == K::F || ek == K::B || ek == K::LI || ek == K::LF || ek == K::LB)) unsup("reference to a dict entry of this type", l->line, l->col);
		if (isDict && bigT(lv->ty->args[1])) unsup("reference to a dict entry of this type", l->line, l->col);
		const std::string &ln = static_cast<VarExpr *>(ix->base)->name;
		if (kindOf(l->sty) != ek || (l->sty && l->sty->k == TK::Union) || isConstName(l->name) || isConstName(ln)) unsup("reference of this type", l->line, l->col);
		if (ek == K::O && !(lv->k == K::LO && lv->ty && lv->ty->args.size() == 1 && l->sty && cppT(l->sty) == cppT(lv->ty->args[0]) && classOfType(l->sty) && !refHookOf(classOfType(l->sty)->name) && !copyClasses.count(classOfType(l->sty)->name))) unsup("reference of this type", l->line, l->col);
		const std::string &qn = l->name;
		erefCheck(l, ln, lv);
		Em idx = ex(ix->index);
		if (!isDict && (idx.k != K::I || idx.big)) unsup("reference index of this type", l->line, l->col);
		if (isDict && (idx.k != kindOf(lv->ty->args[0]) || idx.big)) unsup("dict key of this kind", l->line, l->col);
		std::string keyC = isDict ? conv(idx, idx.k, Sink{"ys::S_TYPED", "", ix->line, ix->col}, l->line, l->col, lv->ty->args[0]) : std::string();
		VarInfo &vi = declare(qn, ek, l->spec == nullptr, l->line, l->col, ek == K::O || isList(ek) ? l->sty : nullptr);
		vi.viaRef = l->spec == nullptr;
		vi.eref = true;
		vi.aliasOk = false;
		if (isDict) {
			out += ind(1) + "ys::DRef<std::decay_t<decltype(" + lv->cpp + ")>> " + vi.cpp + " = ys::dref_new(" + lv->gcnt + ", " + keyC + ", " + loc(l->value) + ");\n";
			return;
		}
		std::string T = ek == K::B ? "ys::B8" : cppOf(ek);
		(void)T;
		out += ind(1) + "ys::ERef<std::decay_t<decltype(" + lv->cpp + ")>> " + vi.cpp + "{" + lv->gcnt + ", ys::at_idx(" + idx.c + ", " + lv->cpp + ".size(), " + loc(l->value) + "), " + lv->gcnt + "->g};\n";
	}

	// S23: a body that cannot resize or reassign any list: no user call, no lambda, no in-place method (a row of a reference loop may be a cell that other lists share)
bool Emitter::quietBody(const std::vector<Stmt *> &body) {
		bool quiet = true;
		visitStmts(body, [&](Stmt *st) { if (st->type == StmtType::DELETE || st->type == StmtType::FUNC) quiet = false; }, [&](Expr *x) {
			if (x->type == ExprType::LAMBDA) quiet = false;
			if (x->type == ExprType::METHOD_CALL) { auto *m = static_cast<MethodCallExpr *>(x); if (!m->res || m->res->sig.empty() || m->res->sig[0] == '!') quiet = false; }
			if (x->res && (x->res->kind == Resolved::Method || x->res->kind == Resolved::SuperCall || x->res->kind == Resolved::UserFunction || x->res->kind == Resolved::ImportedFunction || x->res->kind == Resolved::Constructor || x->res->kind == Resolved::Magic || x->res->kind == Resolved::MagicReverse)) quiet = false;
		});
		return quiet;
	}

	// S24: a body whose uses of the list `ln` cannot kill an element reference of a loop over it: index reads and stores, length / println / print, append / extend / fill and
	// non-mutating built-in methods. Nothing else: no delete, no other in-place method, no call that gets the list, no lambda, no nested function, no redeclared name.
bool Emitter::growSafeBody(const std::vector<Stmt *> &body, const std::string &ln, const std::string &vn, const std::vector<Stmt *> &fbody) {
		bool ok = true;
		std::set<Expr *> good;
		auto chk = [&](Stmt *st) {
			if (st->type == StmtType::FUNC || st->type == StmtType::DELETE || st->type == StmtType::MULTI_ASSIGN || st->type == StmtType::MULTI_LET) ok = false;
			if (st->type == StmtType::LET && (static_cast<LetStmt *>(st)->name == ln || static_cast<LetStmt *>(st)->name == vn)) ok = false;
			if (st->type == StmtType::FOR_EACH) for (auto &n : static_cast<ForEachStmt *>(st)->loopVars) if (n == ln || n == vn) ok = false;
		};
		visitStmts(fbody, [&](Stmt *st) { if (st->type == StmtType::FUNC) ok = false; }, [&](Expr *x) { if (x->type == ExprType::LAMBDA) ok = false; });
		visitStmts(body, chk, [&](Expr *x) {
			if (x->type == ExprType::INDEX) {
				auto *ix = static_cast<IndexExpr *>(x);
				if (ix->index->type == ExprType::RANGE || ix->index->type == ExprType::SLICE) { if (ix->base->type == ExprType::VAR && static_cast<VarExpr *>(ix->base)->name == ln) ok = false; }
				else if (ix->base->type == ExprType::VAR) good.insert(ix->base);
			} else if (x->type == ExprType::CALL) {
				auto *c = static_cast<CallExpr *>(x);
				if (!c->callee && c->res && c->res->kind == Resolved::Builtin && (isPrintFn(c->name) || c->name == "length")) for (auto *a : c->args) good.insert(a);
			} else if (x->type == ExprType::METHOD_CALL) {
				auto *m = static_cast<MethodCallExpr *>(x);
				if (m->res && m->res->kind == Resolved::BuiltinMethod && !m->res->sig.empty() && (m->res->sig[0] != '!' || m->method == "append" || m->method == "extend" || m->method == "fill")) good.insert(m->object);
			}
		});
		visitStmts(body, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == ln && !good.count(x)) ok = false; });
		return ok;
	}

	// S24: the loop variable of `for @v in l` that can die: mentioned only as an argument of println / print / typeof or as the target of `v = x`, and by no statement that bumps l's counter
bool Emitter::erefLoopOk(ForEachStmt *f) {
		const std::string &qn = f->loopVars[0];
		const std::string &ln = static_cast<VarExpr *>(f->collections[0])->name;
		VarInfo *lv = find(ln);
		if (!lv || lv->gcnt.empty() || lv->k == K::D || kindOf(f->varStys[0]) != elemOf(lv->k) || (f->varStys[0] && f->varStys[0]->k == TK::Union) || isConstName(qn) || isConstName(ln)) return false;
		bool bad = false;
		std::set<Expr *> okQ;
		visitStmts(f->body, [&](Stmt *st) {
			if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->name == qn) bad = true;
			else if (st->type == StmtType::MULTI_LET) { for (auto &n : static_cast<MultiLetStmt *>(st)->names) if (n == qn) bad = true; }
			else if (st->type == StmtType::FOR_EACH) { for (auto &n : static_cast<ForEachStmt *>(st)->loopVars) if (n == qn) bad = true; }
			else if (st->type == StmtType::MULTI_ASSIGN) { for (auto *t : static_cast<MultiAssignStmt *>(st)->targets) if (t->type == ExprType::VAR && static_cast<VarExpr *>(t)->name == qn) bad = true; }
			else if (st->type == StmtType::ASSIGN) {
				auto *a = static_cast<AssignStmt *>(st);
				if (a->target->type == ExprType::VAR && static_cast<VarExpr *>(a->target)->name == qn) { if (a->op == TokenType::ASSIGN && a->value->type != ExprType::OWNERSHIP) okQ.insert(a->target); else bad = true; }
			}
		}, [&](Expr *x) {
			if (x->type == ExprType::CALL) {
				auto *c = static_cast<CallExpr *>(x);
				if (!c->callee && c->res && c->res->kind == Resolved::Builtin && (isPrintFn(c->name) || c->name == "typeof")) for (auto *a : c->args) okQ.insert(a);
			} else if (x->type == ExprType::BINARY) { // a read in an operator (`v === 1`): ERef::val(); a statement that bumps the counter may not mention v (checked below)
				auto *b = static_cast<BinExpr *>(x);
				if (b->left) okQ.insert(b->left);
				if (b->right) okQ.insert(b->right);
			}
		});
		visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == qn && !okQ.count(x)) bad = true; });
		for (Stmt *st : bumpStmts[lv->gcnt]) {
			auto E = [&](Expr *e) { visit(e, [&](Expr *x) { if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == qn) bad = true; }); };
			if (st->type == StmtType::EXPR) E(static_cast<ExprStmt *>(st)->expr);
			else if (st->type == StmtType::LET) E(static_cast<LetStmt *>(st)->value);
			else if (st->type == StmtType::ASSIGN) { E(static_cast<AssignStmt *>(st)->target); E(static_cast<AssignStmt *>(st)->value); }
			else if (st->type == StmtType::DELETE) E(static_cast<DeleteStmt *>(st)->target);
		}
		return !bad;
	}

	// 8D: the body of `for @v in l` mentions l only as the target of `l = <expr not mentioning l>` and inside println / print / length: the loop then runs on the core the
	// list had when it began (the VM detaches it at the first reassignment); `out` gets the assignments
bool Emitter::rebindOnlyBody(const std::vector<Stmt *> &body, const std::string &ln, std::set<Stmt *> &out) {
		bool ok = true;
		std::set<Expr *> good;
		auto mentions = [&](Expr *e) { bool m = false; visit(e, [&](Expr *x) { if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == ln) m = true; }); return m; };
		visitStmts(body, [&](Stmt *st) {
			if (st->type == StmtType::ASSIGN) {
				auto *a = static_cast<AssignStmt *>(st);
				if (a->target->type == ExprType::VAR && static_cast<VarExpr *>(a->target)->name == ln) {
					if (a->op != TokenType::ASSIGN || !a->value || mentions(a->value)) ok = false;
					else { out.insert(st); good.insert(a->target); }
				}
			} else if (st->type == StmtType::FUNC || st->type == StmtType::MULTI_ASSIGN || st->type == StmtType::MULTI_LET || st->type == StmtType::DELETE) ok = false;
			else if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->name == ln) ok = false;
			else if (st->type == StmtType::FOR_EACH) for (auto &n : static_cast<ForEachStmt *>(st)->loopVars) if (n == ln) ok = false;
		}, [&](Expr *x) {
			if (x->type == ExprType::LAMBDA) ok = false;
			if (x->type == ExprType::CALL) {
				auto *c = static_cast<CallExpr *>(x);
				if (!c->callee && c->res && c->res->kind == Resolved::Builtin && (isPrintFn(c->name) || c->name == "length")) for (auto *a : c->args) good.insert(a);
			}
		});
		visitStmts(body, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == ln && !good.count(x)) ok = false; });
		return ok && !out.empty();
	}

	// S24: `@l[a..b]` and `@l[true]` / `@l[1.5]` / `@l["a"]` of a list: the VM raises TypeError "List index must be an integer" when the reference is taken
bool Emitter::badRefIndex(Expr *e) {
		if (!e || e->type != ExprType::OWNERSHIP || static_cast<OwnershipExpr *>(e)->mode != CopyMode::REF) return false;
		Expr *x = static_cast<OwnershipExpr *>(e)->expr;
		if (x->type != ExprType::INDEX) return false;
		auto *ix = static_cast<IndexExpr *>(x);
		if (ix->base->type != ExprType::VAR || !ix->base->sty || ix->base->sty->k != TK::List) return false;
		bool bad = ix->index->type == ExprType::RANGE || ix->index->type == ExprType::SLICE || (ix->index->sty && (ix->index->sty->k == TK::Bool || ix->index->sty->k == TK::Float || ix->index->sty->k == TK::Str));
		if (!bad) return false;
		bool eff = false;
		visit(ix->index, [&](Expr *y) { if (y->type == ExprType::CALL || y->type == ExprType::METHOD_CALL || y->type == ExprType::LAMBDA || y->type == ExprType::COMPREHENSION) eff = true; });
		return !eff;
	}

	// 8D: "l[3]" for `@l[3]` (a variable list, an int literal index), else empty
std::string Emitter::elemKeyOf(Expr *e) {
		if (!e || e->type != ExprType::OWNERSHIP || static_cast<OwnershipExpr *>(e)->mode != CopyMode::REF) return "";
		Expr *x = static_cast<OwnershipExpr *>(e)->expr;
		if (x->type != ExprType::INDEX) return "";
		auto *ix = static_cast<IndexExpr *>(x);
		if (ix->base->type != ExprType::VAR || ix->index->type != ExprType::NUMBER || static_cast<NumberExpr *>(ix->index)->isFloat) return "";
		return static_cast<VarExpr *>(ix->base)->name + "[" + static_cast<NumberExpr *>(ix->index)->raw + "]";
	}

	// 8F: `let r = @l[i][j]` of a local list of lists (a29): the NRef of the runtime. l is built from list literals and used only as `l[i][j]` (read, store, reference), `l[i] = <list>`,
	// println / print / length; r is read anywhere and written by `r = v`. Then the only thing that kills r is a store into the slot l[i] it was taken from.
void Emitter::nestedAlias(LetStmt *l, OwnershipExpr *o, std::string &out) {
		auto *ix2 = static_cast<IndexExpr *>(o->expr);
		auto *ix1 = static_cast<IndexExpr *>(ix2->base);
		if (ix1->base->type != ExprType::VAR || ix1->index->type == ExprType::RANGE || ix1->index->type == ExprType::SLICE || ix2->index->type == ExprType::RANGE || ix2->index->type == ExprType::SLICE || !cur || !cur->f) unsup("reference expression", l->line, l->col);
		const std::string &ln = static_cast<VarExpr *>(ix1->base)->name, &qn = l->name;
		VarInfo *lv = ln == "self" ? nullptr : find(ln);
		if (!lv || lv->global || lv->boxed || lv->isAlias || lv->dyn || lv->eref || lv->capBoxed || lv->k != K::G || !lv->ty || lv->ty->k != TK::List || lv->ty->args.size() != 1 || isConstName(ln) || isConstName(qn) || ln == qn) unsup("reference into this list", l->line, l->col);
		TypeP rowT = lv->ty->args[0];
		K rk = kindOf(rowT);
		if (!(rk == K::LI || rk == K::LF || rk == K::LB) || rowT->args.size() != 1 || bigT(rowT->args[0])) unsup("reference into this list", l->line, l->col);
		K ek = elemOf(rk);
		if (kindOf(l->sty) != ek || (l->sty && l->sty->k == TK::Union) || bigT(l->sty)) unsup("reference of this type", l->line, l->col);
		bool bad = false;
		int declL = 0, declQ = 0;
		for (auto &p : cur->f->params) if (p.name == ln || p.name == qn) bad = true;
		std::set<Expr *> ok;
		auto freshRows = [](Expr *v) { if (!v || v->type != ExprType::LIST) return false; for (Expr *e : static_cast<ListExpr *>(v)->elements) if (e->type != ExprType::LIST) return false; return true; };
		visitStmts(cur->f->body, [&](Stmt *st) {
			if (st->type == StmtType::FUNC || st->type == StmtType::MULTI_ASSIGN) bad = true;
			else if (st->type == StmtType::LET) {
				auto *ls = static_cast<LetStmt *>(st);
				if (ls->name == ln) { declL++; if (!freshRows(ls->value)) bad = true; }
				if (ls->name == qn) declQ++;
			} else if (st->type == StmtType::MULTI_LET) { for (auto &n : static_cast<MultiLetStmt *>(st)->names) if (n == ln || n == qn) bad = true; }
			else if (st->type == StmtType::FOR_EACH) { for (auto &n : static_cast<ForEachStmt *>(st)->loopVars) if (n == ln || n == qn) bad = true; }
			else if (st->type == StmtType::DELETE) { visit(static_cast<DeleteStmt *>(st)->target, [&](Expr *x) { if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == ln) bad = true; }); }
			else if (st->type == StmtType::ASSIGN) {
				auto *a = static_cast<AssignStmt *>(st);
				if (a->target->type == ExprType::VAR && static_cast<VarExpr *>(a->target)->name == ln) bad = true;
				if (a->target->type == ExprType::VAR && static_cast<VarExpr *>(a->target)->name == qn && (a->op != TokenType::ASSIGN || (a->value && a->value->type == ExprType::OWNERSHIP))) bad = true;
				if (a->target->type == ExprType::INDEX && static_cast<IndexExpr *>(a->target)->base->type == ExprType::VAR && static_cast<VarExpr *>(static_cast<IndexExpr *>(a->target)->base)->name == ln) { // `l[i] = <list>`
					if (a->op != TokenType::ASSIGN || static_cast<IndexExpr *>(a->target)->index->type == ExprType::RANGE || static_cast<IndexExpr *>(a->target)->index->type == ExprType::SLICE) bad = true;
					else ok.insert(static_cast<IndexExpr *>(a->target)->base);
				}
			}
		}, [&](Expr *x) {
			if (x->type == ExprType::LAMBDA) bad = true;
			if (x->type == ExprType::INDEX) {
				auto *i2 = static_cast<IndexExpr *>(x);
				if (i2->base->type == ExprType::INDEX && static_cast<IndexExpr *>(i2->base)->base->type == ExprType::VAR && static_cast<VarExpr *>(static_cast<IndexExpr *>(i2->base)->base)->name == ln) {
					if (i2->index->type == ExprType::RANGE || i2->index->type == ExprType::SLICE || static_cast<IndexExpr *>(i2->base)->index->type == ExprType::RANGE || static_cast<IndexExpr *>(i2->base)->index->type == ExprType::SLICE) bad = true;
					else ok.insert(static_cast<IndexExpr *>(i2->base)->base);
				}
			}
			if (x->type == ExprType::CALL) { auto *c = static_cast<CallExpr *>(x); if (!c->callee && c->res && c->res->kind == Resolved::Builtin && (isPrintFn(c->name) || c->name == "length")) for (auto *a : c->args) ok.insert(a); }
			if (x->type == ExprType::METHOD_CALL) { auto *m = static_cast<MethodCallExpr *>(x); if (m->object->type == ExprType::VAR && static_cast<VarExpr *>(m->object)->name == ln && m->method == "append" && m->args.size() == 1 && m->args[0]->type == ExprType::LIST) ok.insert(m->object); } // a new row at the end moves nothing
			if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->expr->type == ExprType::VAR && static_cast<VarExpr *>(static_cast<OwnershipExpr *>(x)->expr)->name == qn) bad = true;
		});
		visitStmts(cur->f->body, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == ln && !ok.count(x)) bad = true; });
		if (bad || declL != 1 || declQ != 1) unsup("reference into a list of lists that the function changes, passes on or reassigns", l->line, l->col);
		Em i1 = ex(ix1->index), i2e = ex(ix2->index);
		if (i1.k != K::I || i1.big || i2e.k != K::I || i2e.big) unsup("reference index of this type", l->line, l->col);
		VarInfo &vi = declare(qn, ek, l->spec == nullptr, l->line, l->col, nullptr);
		vi.viaRef = l->spec == nullptr;
		vi.eref = true;
		vi.aliasOk = false;
		out += ind(1) + "auto " + vi.cpp + " = ys::nref_new(" + lv->cpp + ", " + i1.c + ", " + i2e.c + ", " + loc(ix1) + ", " + loc(o) + ");\n";
	}

void Emitter::elemAlias(LetStmt *l, OwnershipExpr *o, std::string &out) {
		if (o->expr->type == ExprType::INDEX && static_cast<IndexExpr *>(o->expr)->base->type == ExprType::INDEX) { nestedAlias(l, o, out); return; }
		if (badRefIndex(o)) {
			K dk = kindOf(l->sty);
			if (!l->sty || !(dk == K::I || dk == K::F || dk == K::B || dk == K::S || dk == K::LI || dk == K::LF || dk == K::LB) || bigT(l->sty)) unsup("reference of this type", l->line, l->col);
			out += ind(1) + refIndexRaise(o) + ";\n";
			finishLet(l->name, dk, l->spec == nullptr, dk == K::S ? std::string("std::string()") : isList(dk) ? cppK(dk, l->sty) + "()" : "(" + cppK(dk, l->sty) + ")0", l->line, l->col, out, false, false, l->sty); // never reached: the name stays known to the code after it
			return;
		}
		auto *ix = static_cast<IndexExpr *>(o->expr);
		if (ix->base->type != ExprType::VAR || ix->index->type == ExprType::RANGE || ix->index->type == ExprType::SLICE) unsup("reference expression", l->line, l->col);
		const std::string &ln = static_cast<VarExpr *>(ix->base)->name;
		VarInfo *lv = ln == "self" ? nullptr : find(ln);
		// S23: the VM refuses a reference to a character or to an element of a tuple when it is taken
		if (lv && ix->base->sty && (ix->base->sty->k == TK::Str || ix->base->sty->k == TK::Tuple) && !lv->boxed && !lv->dyn && lv->k != K::X && lv->k != K::P) {
			K dk = kindOf(l->sty);
			if (!(dk == K::I || dk == K::F || dk == K::B || dk == K::S) || bigT(l->sty)) unsup("reference of this type", l->line, l->col);
			out += ind(1) + "ys::raise(\"OwnershipError\", " + quote(std::string("Cannot take reference of this type (") + (ix->base->sty->k == TK::Str ? "string()" : "tuple()") + " elements cannot be referenced)") + ", " + std::to_string(l->line) + ", " + std::to_string(l->col) + ");\n";
			finishLet(l->name, dk, l->spec == nullptr, (dk == K::S ? std::string("std::string()") : "(" + cppK(dk, l->sty) + ")0"), l->line, l->col, out, false, false, l->sty); // never reached: the name stays known to the code after it
			return;
		}
		bool gElem = lv && lv->k == K::G && lv->ty && lv->ty->args.size() == 1 && (kindOf(lv->ty->args[0]) == K::LI || kindOf(lv->ty->args[0]) == K::LF || kindOf(lv->ty->args[0]) == K::LB || kindOf(lv->ty->args[0]) == K::LX || kindOf(lv->ty->args[0]) == K::S) && !bigT(lv->ty->args[0]);
		const bool oElem = lv && lv->k == K::LO && lv->ty && lv->ty->k == TK::List && lv->ty->args.size() == 1 && l->sty && cppT(l->sty) == cppT(lv->ty->args[0]) && classOfType(l->sty) && !refHookOf(classOfType(l->sty)->name) && !copyClasses.count(classOfType(l->sty)->name); // 8D: `@l[i]` of a list of objects: the slot
		// 8M: `let r: bigint = @l[i]` of a `list[bigint | int]`: r is the element's ys::Num cell (kept alive by the reference) seen as an owning int
		const bool numElem = lv && lv->k == K::G && lv->ty && lv->ty->k == TK::List && lv->ty->args.size() == 1 && bigT(lv->ty->args[0]) && l->sty && l->sty->k == TK::BigInt && l->spec != nullptr && cppK(lv->k, lv->ty) == "std::vector<ys::Cp<ys::Num>>";
		if (!lv || lv->global || !lv->aliasOk || lv->boxed || lv->isAlias || !(lv->k == K::LI || lv->k == K::LF || lv->k == K::LB || gElem || oElem || numElem || (lv->k == K::D && !lv->gcnt.empty()))) unsup("reference into this list", l->line, l->col);
		if (!lv->gcnt.empty() && isConstName(ln)) unsup("reference into a const list that the function changes (a write raises ConstError)", l->line, l->col);
		if (!lv->gcnt.empty()) { elemERef(l, ix, lv, out); return; }
		K ek = numElem ? K::I : oElem ? K::O : gElem ? kindOf(lv->ty->args[0]) : elemOf(lv->k);
		if (!gElem && !oElem && isConstName(ln) && !isConstName(l->name) && kindOf(l->sty) == ek && !bigT(l->sty) && !(l->sty && l->sty->k == TK::Union)) { // LT7: `@l[i]` of a `let const` list: the list never changes, so the reference is a const copy of the element; a write raises ConstError
			auto bi = binds.find(ln);
			if (anyLambda || bi == binds.end() || bi->second.n != 1 || bi->second.odd || !bi->second.isConst || ln == l->name || !constRefUsesOk(l->name, ek)) unsup("reference to or of a const variable", l->line, l->col);
			Em idx = ex(ix->index);
			if (idx.k != K::I || idx.big) unsup("reference index of this type", l->line, l->col);
			redeclNames.insert(ln); redeclNames.insert(l->name);
			finishLet(l->name, ek, l->spec == nullptr, "(" + cppK(ek, l->sty) + ")" + lv->cpp + "[ys::at_idx(" + idx.c + ", " + lv->cpp + ".size(), " + loc(o) + ")]", l->line, l->col, out, false, false, l->sty);
			VarInfo *nv = find(l->name);
			nv->constRef = true;
			nv->aliasOk = false;
			return;
		}
		if (kindOf(l->sty) != ek || (gElem && cppT(l->sty) != cppT(lv->ty->args[0])) || (l->sty && l->sty->k == TK::Union) || isConstName(ln) || isConstName(l->name)) unsup("reference of this type", l->line, l->col);
		bool bad = false;
		std::set<Expr *> okUse;
		int decls = 0;
		for (auto &p : cur->f->params) if (p.name == ln || p.name == l->name) decls++;
		bool sharedList = false;
		for (auto &p : cur->f->params) if (p.name == ln && p.mode == CopyMode::REF) sharedList = true;
		visitStmts(cur->f->body, [&](Stmt *st) { if (st->type == StmtType::FUNC) sharedList = true; }, [](Expr *) {});
		visitStmts(cur->f->body, [&](Stmt *st) {
			if (st->type == StmtType::LET && (static_cast<LetStmt *>(st)->name == ln || static_cast<LetStmt *>(st)->name == l->name)) decls++;
			else if (st->type == StmtType::MULTI_LET) { for (auto &n : static_cast<MultiLetStmt *>(st)->names) if (n == ln || n == l->name) decls++; }
			else if (st->type == StmtType::FOR_EACH) { for (auto &n : static_cast<ForEachStmt *>(st)->loopVars) if (n == ln || n == l->name) decls++; for (auto *c : static_cast<ForEachStmt *>(st)->collections) okUse.insert(c); } // iterating the list does not resize it (a body that does mentions it as an in-place receiver: bad)
			else if (st->type == StmtType::ASSIGN) {
				auto *a = static_cast<AssignStmt *>(st);
				if (numElem && a->target->type == ExprType::INDEX && static_cast<IndexExpr *>(a->target)->base->type == ExprType::VAR && static_cast<VarExpr *>(static_cast<IndexExpr *>(a->target)->base)->name == ln) bad = true; // a store into the list replaces the cell the reference holds
				if (a->target->type == ExprType::VAR && (static_cast<VarExpr *>(a->target)->name == ln || (static_cast<VarExpr *>(a->target)->name == l->name && a->value && a->value->type == ExprType::OWNERSHIP && !(a->op == TokenType::ASSIGN && a->value->type == ExprType::OWNERSHIP && elemKeyOf(a->value) == elemKeyOf(o))))) bad = true;
			} else if (st->type == StmtType::MULTI_ASSIGN) {
				for (auto *t : static_cast<MultiAssignStmt *>(st)->targets) if (t->type == ExprType::VAR && (static_cast<VarExpr *>(t)->name == ln || static_cast<VarExpr *>(t)->name == l->name)) bad = true;
			} else if (st->type == StmtType::DELETE) {
				Expr *t = static_cast<DeleteStmt *>(st)->target;
				Expr *rt = t; while (rt->type == ExprType::INDEX) rt = static_cast<IndexExpr *>(rt)->base; // LT8A: only a delete that reaches the list or the reference matters
				if ((t->type == ExprType::VAR || t->type == ExprType::INDEX) && (rt->type != ExprType::VAR || static_cast<VarExpr *>(rt)->name == ln || static_cast<VarExpr *>(rt)->name == l->name)) bad = true;
			}
		}, [&](Expr *x) {
			if (x->type == ExprType::INDEX && static_cast<IndexExpr *>(x)->base->type == ExprType::VAR) okUse.insert(static_cast<IndexExpr *>(x)->base);
			else if (x->type == ExprType::BINARY && (static_cast<BinExpr *>(x)->op == TokenType::IS || static_cast<BinExpr *>(x)->op == TokenType::IS_NOT || static_cast<BinExpr *>(x)->op == TokenType::STRICT_EQ || static_cast<BinExpr *>(x)->op == TokenType::STRICT_NEQ || static_cast<BinExpr *>(x)->op == TokenType::EQ || static_cast<BinExpr *>(x)->op == TokenType::NEQ || static_cast<BinExpr *>(x)->op == TokenType::IS_IN || static_cast<BinExpr *>(x)->op == TokenType::IS_NOT_IN) && static_cast<BinExpr *>(x)->left) { okUse.insert(static_cast<BinExpr *>(x)->left); okUse.insert(static_cast<BinExpr *>(x)->right); }
			else if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::DEEP && static_cast<OwnershipExpr *>(x)->expr->type == ExprType::VAR) okUse.insert(static_cast<OwnershipExpr *>(x)->expr); // `$l` copies, it does not change l
			else if (x->type == ExprType::CALL) {
				auto *c = static_cast<CallExpr *>(x);
				if (!c->callee && (isPrintFn(c->name) || c->name == "length" || (c->res && c->res->kind == Resolved::Builtin && (c->name == "sorted" || c->name == "min" || c->name == "max" || c->name == "sum" || c->name == "typeof")))) for (auto *a : c->args) okUse.insert(a);
			} else if (x->type == ExprType::METHOD_CALL) {
				auto *m = static_cast<MethodCallExpr *>(x);
				if (m->res && !m->res->sig.empty() && m->res->sig[0] != '!' && m->res->kind != Resolved::Method) okUse.insert(m->object);
			}
			if (x->res && (x->res->kind == Resolved::Method || x->res->kind == Resolved::SuperCall || x->res->kind == Resolved::UserFunction || x->res->kind == Resolved::ImportedFunction || x->res->kind == Resolved::Constructor || x->res->kind == Resolved::Magic || x->res->kind == Resolved::MagicReverse)) bad = bad || sharedList; // user code cannot reach a list of this function unless it came in by reference (or a nested function captured it)
		});
		visitStmts(cur->f->body, [](Stmt *) {}, [&](Expr *x) {
			if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == ln && !okUse.count(x)) bad = true;
			if (x->type == ExprType::LAMBDA && static_cast<LambdaExpr *>(x)->hasCaptures) bad = true; // LT8A: a lambda without a capture list sees only its parameters and the globals
		});
		if (bad || decls > 2 || (ln == l->name && decls > 1)) unsup("reference into a list that the function changes, passes on or reassigns", l->line, l->col);
		Em idx = ex(ix->index);
		if (idx.k != K::I || idx.big) unsup("reference index of this type", l->line, l->col);
		if (numElem) {
			std::string keep = tmp();
			int refs = 0; // references to elements of this list in the function: each holds its cell, so `own` could not tell a second one to the same element from a list that shares it
			std::set<double> places;
			visitStmts(cur->f->body, [](Stmt *) {}, [&](Expr *x) {
				if (x->type != ExprType::OWNERSHIP || static_cast<OwnershipExpr *>(x)->mode != CopyMode::REF || static_cast<OwnershipExpr *>(x)->expr->type != ExprType::INDEX) return;
				auto *at = static_cast<IndexExpr *>(static_cast<OwnershipExpr *>(x)->expr);
				if (at->base->type != ExprType::VAR || static_cast<VarExpr *>(at->base)->name != ln) return;
				refs++;
				if (at->index->type == ExprType::NUMBER) places.insert(static_cast<NumberExpr *>(at->index)->val);
			});
			if (refs > 1 && places.size() != (size_t)refs) unsup("several references to elements of one list of bigint", l->line, l->col);
			out += ind(1) + "auto " + keep + " = ys::own(ys::at(" + lv->cpp + ", " + idx.c + ", " + loc(l->value) + "));\n"; // the cell stays alive as long as the reference
			VarInfo &nv = declare(l->name, K::I, true, l->line, l->col, l->sty);
			nv.dyn = true; nv.typedBig = true; nv.isAlias = true; nv.aliasOk = false;
			out += ind(1) + "ys::IOwn &" + nv.cpp + " = ys::num_iown(*" + keep + ");\n";
			return;
		}
		VarInfo &vi = declare(l->name, ek, l->spec == nullptr, l->line, l->col, gElem ? lv->ty->args[0] : oElem ? l->sty : nullptr);
		vi.viaRef = l->spec == nullptr;
		vi.elemKey = elemKeyOf(o);
		if (oElem) { // the variable is the list's slot: an assignment replaces the element (the old object is destroyed there)
			vi.isAlias = true; vi.aliasOk = false;
			out += ind(1) + cppK(K::O, l->sty) + " &" + vi.cpp + " = ys::at(" + lv->cpp + ", " + idx.c + ", " + loc(l->value) + ");\n";
			return;
		}
		vi.isAlias = true;
		vi.aliasOk = !gElem && ek != K::B; // LT7: the list never changes size here (checked above), so `let r2 = @r` is a second C++ reference to the element
		if (gElem) { // the reference follows the slot of the list: `r = [0]` replaces the element, a later `l[0] = ...` shows through r
			vi.boxed = true;
			out += ind(1) + "ys::Cp<" + cppT(lv->ty->args[0]) + "> &" + vi.cpp + " = ys::at(" + lv->cpp + ", " + idx.c + ", " + loc(l->value) + ");\n";
			return;
		}
		out += ind(1) + (ek == K::B ? "ys::B8" : cppOf(ek)) + " &" + vi.cpp + " = ys::at(" + lv->cpp + ", " + idx.c + ", " + loc(l->value) + ");\n";
	}

	// S23: the uses of a const reference that stay native: a scalar is read anywhere (a write raises ConstError, a reference to it is refused when passed on);
	// a list or string is read through an index, length / println / print / typeof / isConst, or a method (an in-place one raises ConstError)
bool Emitter::constRefUsesOk(const std::string &name, K k) {
		if (!cur || !cur->f) return false;
		bool ok = true;
		std::set<Expr *> good;
		visitStmts(cur->f->body, [&](Stmt *st) {
			if (st->type == StmtType::ASSIGN) { auto *a = static_cast<AssignStmt *>(st); if (a->target->type == ExprType::VAR && static_cast<VarExpr *>(a->target)->name == name) { if (a->op != TokenType::ASSIGN) ok = false; good.insert(a->target); } }
			else if (st->type == StmtType::MULTI_ASSIGN || st->type == StmtType::DELETE) ok = false;
			else if (st->type == StmtType::FOR_EACH) { for (auto *c : static_cast<ForEachStmt *>(st)->collections) if (c->type == ExprType::VAR && static_cast<VarExpr *>(c)->name == name) ok = false; }
		}, [&](Expr *x) {
			if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->expr->type == ExprType::VAR && static_cast<VarExpr *>(static_cast<OwnershipExpr *>(x)->expr)->name == name && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF) ok = false;
			if (x->type == ExprType::INDEX && static_cast<IndexExpr *>(x)->base->type == ExprType::VAR) good.insert(static_cast<IndexExpr *>(x)->base);
			if (x->type == ExprType::CALL) { auto *c = static_cast<CallExpr *>(x); if (!c->callee && (isPrintFn(c->name) || c->name == "length" || c->name == "typeof" || c->name == "isConst")) for (auto *a : c->args) good.insert(a); }
			if (x->type == ExprType::METHOD_CALL) { auto *m = static_cast<MethodCallExpr *>(x); good.insert(m->object); for (auto *a : m->args) if (effectful(a)) ok = false; }
			if (x->type == ExprType::LAMBDA) ok = false;
		});
		bool scalar = k == K::I || k == K::F || k == K::B;
		visitStmts(cur->f->body, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == name && !scalar && !good.count(x)) ok = false; });
		return ok;
	}

	// S23: `let r = @obj.f` of a scalar / list field: r is the field's storage; it holds the object (a later `obj = ...` leaves r on the old object, as in the VM)
void Emitter::fieldAlias(LetStmt *l, GetExpr *g, std::string &out) {
		StaticRef sr;
		K fk = kindOf(g->sty);
		const bool elemObj = g->object->type == ExprType::INDEX && simpleObj(g->object) && static_cast<IndexExpr *>(g->object)->base->type == ExprType::VAR && static_cast<IndexExpr *>(g->object)->base->sty && static_cast<IndexExpr *>(g->object)->base->sty->k == TK::List; // 8D: `@l[0].f`: the reference holds the object the element had
		if (staticRefOf(g, sr) || !g->object->sty || !classOfType(g->object->sty) || !(g->object->type == ExprType::VAR || elemObj) || mayBeNull(g->object) || narrowedOpt(g)) unsup("reference to a field of this object", l->line, l->col);
		if (!(fk == K::I || fk == K::F || fk == K::FX || fk == K::B || fk == K::S || fk == K::LI || fk == K::LF || fk == K::LB || (fk == K::O && g->sty->k == TK::Class && g->sty->name != "object")) || bigT(g->sty) || kindOf(l->sty) != fk || cppK(fk, l->sty) != cppK(fk, g->sty) || isConstName(l->name)) unsup("reference of this type", l->line, l->col);
		if (!elemObj) for (CInfo *ci : classOrder) for (FuncStmt *m : ci->methods) if (m->name == "__destruct__") unsup("reference to a field in a program with destructors (the reference would keep the object alive)", l->line, l->col);
		std::string keep = tmp();
		out += ind(1) + "auto " + keep + " = " + ex(g->object).c + ";\n";
		redeclNames.insert(l->name);
		VarInfo &vi = declare(l->name, fk, l->spec == nullptr, l->line, l->col, g->sty);
		vi.isAlias = true;
		vi.aliasOk = true;
		vi.viaRef = l->spec == nullptr;
		if (trackedF(g->object->sty, g->name)) unsup("reference to a field that may be missing (constructor without super().__construct__)", l->line, l->col);
		if (weakF(g->object->sty, g->name)) unsup("a reference to a weak field", g->line, g->col);
		if (fk == K::O) { vi.fkeep = keep; vi.fplace = FLD(g->name) + fsfx(g->name, g->sty); }
		out += ind(1) + cppK(fk, g->sty) + " &" + vi.cpp + " = " + keep + "->" + FLD(g->name) + fsfx(g->name, g->sty) + ";\n";
	}

void Emitter::aliasLet(LetStmt *l, std::string &out, bool global) {
		auto *o = static_cast<OwnershipExpr *>(l->value);
		const bool constPlace = gConstVar.count(o->expr) || (o->expr->type == ExprType::GET && gConstMay.count(static_cast<GetExpr *>(o->expr)->object)) || inTuple(o->expr) || selfPlace(o->expr) || fieldHeld(o->expr);
		const bool constWrite = constPlace && cur && cur->f && (kindOf(l->sty) == K::O ? reassigns(cur->f->body, l->name) : writesParam(cur->f, l->name)); // the VM raises at the write
		if (constWrite && (o->expr->type == ExprType::GET || (o->expr->type == ExprType::INDEX && !(static_cast<IndexExpr *>(o->expr)->base->type == ExprType::VAR && isConstName(static_cast<VarExpr *>(static_cast<IndexExpr *>(o->expr)->base)->name)))))
			unsup("a written reference to an element or field of a const (the VM raises ConstError)", l->line, l->col);
		if (global && o->expr->type == ExprType::VAR) { // S23: `let alias = @counter` at the top level of the file: a C++ reference bound where it is defined
			const std::string &gn = static_cast<VarExpr *>(o->expr)->name;
			VarInfo *gv = gn == "self" ? nullptr : find(gn);
			K gk = kindOf(l->sty);
			if (!gv || !gv->global || gv->dyn || gv->boxed || gv->eref || gv->isAlias || gv->bound != HUGE_VAL || gk != gv->k || cppK(gk, l->sty) != cppK(gv->k, gv->ty) || !(gk == K::I || gk == K::F || gk == K::B || gk == K::S || gk == K::LI || gk == K::LF || gk == K::LB) || isConstName(gn) || isConstName(l->name) || gn == l->name) unsup("reference expression at the top level", l->line, l->col);
			redeclNames.insert(gn); redeclNames.insert(l->name);
			VarInfo &vi = declare(l->name, gk, l->spec == nullptr, l->line, l->col, gv->ty);
			vi.isAlias = true; vi.aliasOk = false; vi.viaRef = l->spec == nullptr; vi.locked = vi.viaRef;
			vi.boxed = false;
			globals += "static " + cppK(gk, gv->ty) + " &" + vi.cpp + " = " + gv->cpp + ";\n";
			return;
		}
		if (global && o->expr->type == ExprType::INDEX) { // 8D: `let e = @xs[i]` at the top level of a global list no code resizes: e is a pointer to the element, bound when the line runs
			auto *ix = static_cast<IndexExpr *>(o->expr);
			VarInfo *gv = ix->base->type == ExprType::VAR ? find(static_cast<VarExpr *>(ix->base)->name) : nullptr;
			K gk = kindOf(l->sty);
			if (!gv || !gv->global || gv->dyn || gv->boxed || gv->eref || gv->isAlias || !(gv->k == K::LI || gv->k == K::LF) || bigT(gv->ty) || elemOf(gv->k) != gk || cppK(gk, l->sty) != cppK(elemOf(gv->k), nullptr) || (l->sty && l->sty->k == TK::Union)
				|| ix->index->type == ExprType::RANGE || ix->index->type == ExprType::SLICE || isConstName(static_cast<VarExpr *>(ix->base)->name) || isConstName(l->name) || !globalListFrozen(static_cast<VarExpr *>(ix->base)->name))
				unsup("reference expression at the top level", l->line, l->col);
			Em idx = ex(ix->index);
			if (idx.k != K::I || idx.big) unsup("reference index of this type", l->line, l->col);
			redeclNames.insert(l->name);
			VarInfo &vi = declare(l->name, gk, l->spec == nullptr, l->line, l->col, nullptr);
			std::string ptr = vi.cpp + "_p";
			vi.isAlias = true; vi.aliasOk = false; vi.viaRef = l->spec == nullptr; vi.locked = vi.viaRef; vi.boxed = false;
			globals += std::string("static ") + cppOf(gk) + " *" + ptr + ";\n";
			vi.cpp = "(*" + ptr + ")";
			out += "    " + ptr + " = &ys::at(" + gv->cpp + ", " + idx.c + ", " + loc(l->value) + ");\n";
			return;
		}
		if (global || !cur || !cur->f) unsup("reference expression at the top level", l->line, l->col);
		if (o->expr->type == ExprType::INDEX) { elemAlias(l, o, out); return; }
		if (o->expr->type == ExprType::GET) { fieldAlias(l, static_cast<GetExpr *>(o->expr), out); return; }
		if (o->expr->type != ExprType::VAR) unsup("reference expression", l->line, l->col);
		const std::string &xn = static_cast<VarExpr *>(o->expr)->name;
		VarInfo *xv = xn == "self" ? nullptr : find(xn);
		bool globalOk = xv && xv->global && !xv->dyn && (xv->k == K::I || xv->k == K::F || xv->k == K::B || xv->k == K::S || xv->k == K::LI || xv->k == K::LF || xv->k == K::LB || xv->k == K::G);
		if (!xv || !(xv->aliasOk || globalOk) || xv->bound != HUGE_VAL || (xv->boxed && xv->global)) unsup("reference to this variable", l->line, l->col);
		K k = kindOf(l->sty);
		const bool bigOnInt = l->sty && l->sty->k == TK::BigInt && xv->k == K::I && !xv->dyn && !xv->typedBig && !bigT(xv->ty) && !xv->boxed; // 8D: `let r: bigint = @x` of an int: r is x; a store of a bigint raises the locked-type TypeError
		if (bigOnInt) k = xv->k;
		if (k != xv->k || (!bigOnInt && cppK(k, l->sty) != cppK(xv->k, xv->ty)) || k == K::X || (k != K::P && ((l->sty && l->sty->k == TK::Union) || (xv->ty && xv->ty->k == TK::Union))) || (k == K::P && (!l->sty || !xv->ty || cppT(l->sty) != cppT(xv->ty)))) unsup("reference of this type", l->line, l->col); // (`int | None` aliases `int | None`: a C++ reference to the std::optional)
		if (k == K::O && xv->ty && xv->ty->k == TK::Class && refHookOf(xv->ty->name)) { // the hook decides what `@x` is: the variable gets its result as an ordinary value (the VM: `r = other` then leaves x alone, even when the hook returned x's own object)
			FuncStmt *h = refHookOf(xv->ty->name);
			if (xv->boxed || cppK(k, l->sty) != cppK(xv->k, xv->ty)) unsup("__ref__ whose result type differs from the variable's", l->line, l->col);
			Em hr = bindCall(fns[h], {}, l->line, l->col, objRef(o->expr), fns[h].cpp, fns[h].ret);
			if (refGeneral && cppT(h->retSty) != cppK(xv->k, xv->ty)) unsup("__ref__ whose result type differs from the variable's", l->line, l->col);
			std::string val = hr.c;
			if (!refGeneral) { out += ind(1) + dropOf(hr) + ";\n"; val = xv->cpp; } // the hook always returns the object itself: it runs, then the variable holds the same object
			finishLet(l->name, K::O, l->isLocked, val, l->line, l->col, out, false, false, l->sty);
			return;
		}
		bool xConst = false; // a variable declared `let const` exactly once: a reference to it is a const reference
		if (isConstName(xn)) {
			auto bi = binds.find(xn);
			if (anyLambda || bi == binds.end() || bi->second.n != 1 || bi->second.odd || !bi->second.isConst || xn == l->name) unsup("reference to or of a const variable", l->line, l->col);
			xConst = true;
		} else if (constWrite) // a const parameter or loop variable
			xConst = true;
		if (isConstName(l->name)) unsup("reference to or of a const variable", l->line, l->col);
		if (xv->constRef) xConst = true;
		if (xConst && !constRefUsesOk(l->name, k)) unsup("reference to or of a const variable", l->line, l->col);
		if (xn == l->name) unsup("a name of a reference declared more than once", l->line, l->col);
		redeclNames.insert(xn);
		redeclNames.insert(l->name);
		VarInfo copy = *xv;
		VarInfo &vi = declare(l->name, copy.k, copy.locked, l->line, l->col, copy.ty);
		std::string cpp = vi.cpp;
		vi = copy;
		vi.cpp = cpp;
		vi.isAlias = true;
		vi.home = xv->home.empty() ? xv->cpp : xv->home;
		vi.aliasOk = true;
		vi.viaRef = l->spec == nullptr || bigOnInt;
		vi.locked = vi.viaRef;
		vi.lockedDecl = false;
		vi.constRef = xConst;
		out += ind(1) + (copy.boxed ? "ys::Cp<" + cppK(copy.k, copy.ty) + ">" : cppK(copy.k, copy.ty)) + " &" + vi.cpp + " = " + copy.cpp + ";\n";
	}

// `std::vector<T>{1, 2, 3}` of plain numbers as `std::array<T, 3>{1, 2, 3}`, and what is known about them; "" when it is anything else
static std::string numTable(const std::string &val, K k, rng::Table &t) {
	const std::string arr = litArray(val);
	if (arr == val) return "";
	static const std::regex num("(?:INT64_C\\((-?[0-9]{1,17})\\)|\\(?(-?[0-9]{1,17})(?:LL)?\\)?)"), flt("\\(?-?[0-9][0-9.e+-]*\\)?");
	const std::string in = arr.substr(arr.find('{') + 1, arr.size() - arr.find('{') - 2);
	std::string plain;
	for (size_t a = 0, b; a <= in.size(); a = b + 1) {
		b = std::min(in.find(',', a), in.size());
		std::string x = in.substr(a, b - a);
		x.erase(0, x.find_first_not_of(' '));
		std::smatch m;
		if (k == K::LF) { if (!std::regex_match(x, flt)) return ""; }
		else {
			if (!std::regex_match(x, m, num)) return "";
			const long long v = std::stoll(m[1].matched ? m[1].str() : m[2].str());
			t.lo = t.n ? std::min(t.lo, v) : v;
			t.hi = t.n ? std::max(t.hi, v) : v;
			x = std::to_string(v);
		}
		plain += (t.n ? ", " : "") + x;
		t.n++;
	}
	t.ints = k == K::LI;
	return t.n > 4096 ? "" : arr.substr(0, arr.find('{') + 1) + plain + "}";
}

void Emitter::finishLet(const std::string &name, K k, bool locked, const std::string &val0, int line, int col, std::string &out, bool global, bool dyn, TypeP sty) {
		VarInfo &vi = declare(name, k, locked, line, col, sty);
		vi.aliasOk = !global;
		vi.dyn = dyn;
		vi.typedBig = dyn && bigT(sty);
		std::string ty = dyn ? "ys::IOwn" : cppK(k, sty);
		std::string val = val0;
		if (!global && !dyn && k == K::O && cur && borrowSet.count(name) && !mayBeConst(sty) && ty.compare(0, 9, "ys::op<$c") == 0) { // a handle that only walks a frozen object graph: a raw pointer
			vi.borrowed = true;
			ty = ty.substr(7, ty.size() - 8) + " *";
			val = "(" + val0 + ").get()";
		}
		if (vi.boxed) {
			val = cellInit ? val0 : "ys::mkc<" + ty + ">(" + val0 + ")";
			ty = "ys::Cp<" + ty + ">";
		}
		if (global && k == K::D && !isOrdered(sty) && !(isConstName(name) && binds.count(name) && binds[name].n == 1 && binds[name].isConst)) unsup("dict held in a global variable (a function could change it while a caller reads it)", line, col);
		if (global && dyn) dynGlobals.push_back(vi.cpp);
		if (global && (k == K::O || k == K::LO)) objGlobals.push_back(vi.cpp);
		bool litConst = false; // sp14: `let const N: int = 5` at the top level of the program: a compile-time constant (loop bounds fold, tables size themselves)
		if (global && !dyn && !vi.boxed && k == K::I && !bigT(sty) && isConstName(name) && binds.count(name) && binds[name].n == 1 && binds[name].isConst) {
			static const std::regex lit("(INT64_C\\(-?[0-9]{1,17}\\))|(\\(?-?[0-9]{1,17}(LL)?\\)?)");
			litConst = std::regex_match(val, lit);
			if (litConst) { vi.litc = true; vi.lval = std::strtoll(val.find("INT64_C(") == 0 ? val.c_str() + 8 : val.c_str() + (val[0] == '(' ? 1 : 0), nullptr, 10); }
		}
		if (global && !dyn && !vi.boxed && (k == K::LI || k == K::LF) && isConstName(name) && binds.count(name) && binds[name].n == 1 && binds[name].isConst && proofsOn) { // D240: a constant list of numbers written out: a fixed array for the reads by index and the loops
			rng::Table t;
			const std::string arr = numTable(val, k, t);
			if (!arr.empty()) {
				vi.table = tmp((name + "_table").c_str());
				vi.tab = t;
				globals += "static constexpr " + arr.substr(0, arr.find('{')) + " " + vi.table + arr.substr(arr.find('{')) + ";\n";
			}
		}
		if (global && !dyn && !vi.boxed && sty && isStackArray(sty) && sty->args.size() >= 1 && sty->args[0]->k == TK::Int && isConstName(name) && binds.count(name) && binds[name].n == 1 && binds[name].isConst && proofsOn && val.rfind("ys::SA<long long,", 0) == 0) { // a constant stack_array[int, N] written out: the same table as for a list (reads by index and loops know the range of the numbers)
			rng::Table t;
			const size_t lp = val.find(">(");
			const std::string arr = lp == std::string::npos || val.back() != ')' ? "" : numTable("std::vector<int64_t>{" + val.substr(lp + 2, val.size() - lp - 3) + "}", K::LI, t);
			if (!arr.empty()) {
				vi.table = tmp((name + "_table").c_str());
				vi.tab = t;
				globals += "static constexpr " + arr.substr(0, arr.find('{')) + " " + vi.table + arr.substr(arr.find('{')) + ";\n";
			}
		}
		if (litConst) {
			globals += "static constexpr " + ty + " " + vi.cpp + " = " + val + ";\n";
		} else if (global) {
			globals += "static " + ty + " " + vi.cpp + ";\n";
			out += "    " + vi.cpp + " = " + val + ";\n";
		} else if (!vi.boxed && !dyn && cur && cur->f && (k == K::I || k == K::F || k == K::B) && !bigT(sty) && vrefInfo(cur->f).targets.count(name) && !isConstName(name) && !capBox.count(name)) {
			if (locked || (sty && sty->k == TK::Union)) unsup("variable rebound by `r = @y` that is locked or a union", line, col);
			vi.eref = true; vi.vref = true; vi.aliasOk = false; vi.viaRef = false;
			out += ind(1) + "ys::VRef<" + ty + "> " + vi.cpp + "{" + val + "};\n";
		} else if (!vi.boxed && !dyn && cur && capBox.count(name)) { // a closure that may outlive this function holds the variable by reference: it lives in a heap box
			vi.box = "bx_" + vi.cpp;
			vi.capBoxed = true;
			out += ind(1) + "auto " + vi.box + " = std::make_shared<" + ty + ">(" + val + ");\n";
			out += ind(1) + ty + " &" + vi.cpp + " = *" + vi.box + ";\n";
		} else if (!vi.boxed && !dyn && cur && cur->f && k == K::D && chSet.count(name) && sty && !capBox.count(name)) { // a dict that only `d[s[i]] = v` / `d.get(s[i], dflt)` touch: a table of bytes (strict_rt.hpp ChDict)
			vi.chDict = true;
			out += ind(1) + "ys::ChDict<" + cppT(sty->args[1]) + "> " + vi.cpp + ";\n";
		} else if (!vi.boxed && !dyn && cur && cur->f && k == K::D && iSet.count(name) && sty && !capBox.count(name)) { // a dict[int, scalar] that stays in this function: the first entries in the frame (strict_rt_dict.hpp IDict)
			out += ind(1) + "ys::IDict<" + cppT(sty->args[1]) + "> " + vi.cpp + ";\n";
		} else if (const std::string cell = vi.boxed || dyn ? "" : letCell(name, sty, val); !cell.empty()) {
			vi.held = tmp("held");
			vi.aliasOk = false;
			out += ind(1) + "const auto " + vi.held + " = " + cell + ";\n" + ind(1) + "const " + ty + " &" + vi.cpp + " = *" + vi.held + ";\n";
		} else if (std::string obj, field; !vi.boxed && !dyn && cur && cur->f && !boxedNames.count(name) && !capBox.count(name) && letNow && letNow->name == name && sty && letNow->value && letNow->value->sty && cppT(letNow->value->sty) == ty && localStays(name) && heldField(letNow->value, val, obj, field)) { // `let op = self.peek().text`: a text nobody writes, in an object held here
			vi.aliasOk = false;
			if (obj != "this") { const std::string h = tmp("held"); out += ind(1) + "const auto " + h + " = " + obj + ";\n"; obj = h; }
			out += ind(1) + "const " + ty + " &" + vi.cpp + " = " + obj + field + ";\n";
		} else if (!vi.boxed && !dyn && cur && k == K::S && isOneStrAt(val) && !capBox.count(name) && !boxedNames.count(name) && letNow && letNow->name == name && !blkPos.empty() && blkPos.back().second < blkPos.back().first->size() && (*blkPos.back().first)[blkPos.back().second] == letNow
			&& letterStays(std::vector<Stmt *>(blkPos.back().first->begin() + blkPos.back().second + 1, blkPos.back().first->end()), name)) {
			vi.aliasOk = false;
			if (staysInFrame(*blkPos.back().first)) { // only the byte is kept; the text of it is made where one is needed
				out += ind(1) + "const char " + vi.cpp + " = " + oneCh(val) + ";\n";
				vi.cpp = "ys::str_at1(" + vi.cpp + ")";
			} else out += ind(1) + "const std::string &" + vi.cpp + " = " + val + ";\n";
		} else if (!vi.boxed && !dyn && k == K::O && !capBox.count(name) && !boxedNames.count(name) && lentLet(name, sty)) { // `let n = self.nodes[i]`: the list keeps the object as long as n is used
			vi.aliasOk = false;
			const std::string T = ty.substr(7, ty.size() - 8), l = tmp("lent");
			static const std::string cs = "ys_cs, ";
			static const std::regex path("[A-Za-z_]\\w*((->|\\.)[A-Za-z_]\\w*)*");
			std::string in = val, mark; // the const marks around the place: ctag_if(ys_cs, x), ctag(x)
			for (std::string x;; in = x) {
				if (!(x = inCall(in, "ys::ctag(")).empty()) mark = "true";
				else if ((x = inCall(in, "ys::ctag_if(")).compare(0, cs.size(), cs) == 0) { x = x.substr(cs.size()); if (mark.empty()) mark = "ys_cs"; }
				else break;
			}
			const bool place = !inCall(in, "ys::at(").empty() || std::regex_match(in, path);
			if (!mark.empty() && place && constUnread(std::vector<Stmt *>(blkPos.back().first->begin() + blkPos.back().second + 1, blkPos.back().first->end()), name)) { mark.clear(); val = in; }
			if (mark.empty() || !place) out += ind(1) + "const " + ty + " &" + vi.cpp + " = " + val + ";\n";
			else out += ind(1) + "const ys::Lent<" + T + "> " + l + "(" + in + ", " + mark + ");\n" + ind(1) + "const " + ty + " &" + vi.cpp + " = " + l + ".v;\n";
		} else {
			if (k == K::G && !vi.boxed && !dyn && plainTexts(name, sty, val)) { vi.plainTexts = true; vi.aliasOk = false; ty = "std::vector<std::string>"; }
			out += ind(1) + ty + " " + vi.cpp + " = " + val + ";\n";
			if (!vi.boxed && !dyn && cur && cur->f && (k == K::I || k == K::F || k == K::B) && vrefInfo(cur->f).srcs.count(name)) { vi.alive = vi.cpp + "_al"; out += ind(1) + "ys::AliveG " + vi.alive + ";\n"; }
			if (!vi.boxed && !dyn && (k == K::LI || k == K::LF || k == K::LB || k == K::D || k == K::LO)) listBumps(vi, name, out);
		}
	}

void Emitter::multiLet(MultiLetStmt *l, std::string &out, bool global) {
		if (!l->unpack && l->names.size() == l->values.size() && !l->values.empty()) { // S23: `let a, b := @x, @l[0]`: one reference variable per name
			bool allRef = true;
			for (Expr *v : l->values) if (!(v && v->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(v)->mode == CopyMode::REF)) allRef = false;
			if (allRef && l->stys.size() == l->names.size()) {
				for (size_t i = 0; i < l->names.size(); i++) {
					LetStmt one(l->names[i], l->values[i], l->isConsts.size() > i && l->isConsts[i], l->isLocked, AccessLevel::PUBLIC);
					one.line = l->line; one.col = l->col;
					one.spec = l->specs.size() > i ? l->specs[i] : nullptr;
					one.sty = l->stys[i];
					letNow = &one;
					aliasLet(&one, out, global);
				}
				return;
			}
		}
		if (l->unpack) { // `let a, b = t`: one tuple value, one name per element
			if (l->values.empty() || !l->values[0]) unsup("tuple unpacking shape", l->line, l->col);
			if (TypeP lt = l->values[0]->sty; lt && lt->k == TK::List && lt->args.size() == 1 && l->stys.size() == l->names.size() && l->specs.size() <= l->names.size() && !bigT(lt->args[0])) {
				// `let w, h = s.split("x")`, `let a, b, c = xs`: a list of numbers, bools, strings or lists: the count is checked at run time (the VM's ValueError), each name takes a copy of its element
				const K lk = kindOf(lt), ek = kindOf(lt->args[0]);
				const bool cells = lk == K::G && (lt->args[0]->k == TK::Str || isList(ek) || ek == K::G), nums = (lk == K::LI && ek == K::I) || (lk == K::LF && ek == K::F) || (lk == K::LB && ek == K::B);
				bool same = cells || nums;
				for (size_t i = 0; i < l->names.size() && same; i++) same = i < l->stys.size() && kindOf(l->stys[i]) == ek && cppT(l->stys[i]) == cppT(lt->args[0]) && !(l->specs.size() > i && l->specs[i]);
				if (same) {
					Em t = ex(l->values[0]);
					std::string lv = tmp();
					out += ind(1) + "const auto " + lv + " = " + t.c + ";\n";
					out += ind(1) + "ys::unpack_n(" + lv + ".size(), " + std::to_string(l->names.size()) + ", " + std::to_string(l->line) + ", " + std::to_string(l->col) + ");\n";
					for (size_t i = 0; i < l->names.size(); i++) {
						const std::string el = lv + "[" + std::to_string(i) + "]";
						finishLet(l->names[i], ek, true, cells ? "ys::cp(" + el + ")" : el, l->line, l->col, out, global, false, l->stys[i]);
					}
					return;
				}
			}
			Em t = trVal(l->values[0]);
			if ((t.k != K::T && t.k != K::TO && t.k != K::TR) || t.ty->args.size() != l->names.size() || l->stys.size() != l->names.size()) unsup("unpacking of this value", l->line, l->col);
			std::string tv = tmp();
			const bool own = l->values[0]->type != ExprType::VAR; // the elements of a temporary are moved out
			out += ind(1) + (t.k == K::TR ? tupResCpp(t.ty) : cppT(t.ty)) + " " + tv + " = " + t.c + ";\n";
			std::vector<std::string> vals;
			for (size_t i = 0; i < l->names.size(); i++) {
				TypeP et = t.ty->args[i];
				K k = kindOf(l->stys[i]);
				if (k == K::X || k == K::N || k == K::P || k != kindOf(et) || (k == K::T && cppT(et) != cppT(l->stys[i]))) unsup("unpacking into this variable type", l->line, l->col);
				vals.push_back("ys::tget<" + std::to_string(i) + (t.k != K::T && own ? ">(std::move(" + tv + "))" : ">(" + tv + ")")); // (an object keeps its const bit)
			}
			for (size_t i = 0; i < l->names.size(); i++) {
				bool locked = !(l->specs.size() > i && l->specs[i]);
				finishLet(l->names[i], kindOf(l->stys[i]), locked, vals[i], l->line, l->col, out, global, false, l->stys[i]);
			}
			return;
		}
		if (l->names.size() != l->values.size()) unsup("multi-let shape", l->line, l->col);
		std::vector<std::string> vals;
		std::vector<std::string> temps;
		std::vector<bool> dyns;
		for (size_t i = 0; i < l->names.size(); i++) {
			K k = kindOf(l->stys.size() > i ? l->stys[i] : nullptr);
			if (k == K::X || k == K::N) unsup("variable type", l->line, l->col);
			if (l->stys.size() > i && bigT(l->stys[i]) && l->specs.size() > i && l->specs[i]) unsup("declared bigint in a multiple let", l->line, l->col);
			bool locked = !(l->specs.size() > i && l->specs[i]);
			Sink sk{locked ? "ys::S_LOCKED" : "ys::S_TYPED", l->names[i], l->line, l->col};
			if (locked && k == K::I) {
				Em e = ex(l->values[i]);
				if (e.big && !safeInt(l->values[i])) { dyns.push_back(true); vals.push_back(e.c); continue; }
				dyns.push_back(false);
				vals.push_back(conv(e, K::I, sk, l->line, l->col));
			} else {
				dyns.push_back(false);
				if (locked && k == K::P) unsup("inferred optional variable (the VM locks it to the type of its first value)", l->line, l->col);
				vals.push_back((k == K::O || k == K::U) ? ctagIf(l->values[i], convE(l->values[i], k, sk, l->stys[i])) : convE(l->values[i], k, sk, l->stys[i]));
			}
		}
		for (size_t i = 0; i < l->names.size(); i++) {
			K k = kindOf(l->stys[i]);
			std::string t = tmp();
			out += ind(1) + (dyns[i] ? "ys::I" : cppK(k, l->stys[i])) + " " + t + " = " + vals[i] + ";\n";
			temps.push_back(t);
		}
		for (size_t i = 0; i < l->names.size(); i++) {
			K k = kindOf(l->stys[i]);
			bool locked = !(l->specs.size() > i && l->specs[i]);
			finishLet(l->names[i], k, locked, "std::move(" + temps[i] + ")", l->line, l->col, out, global, dyns[i], l->stys[i]);
		}
	}

std::string Emitter::condOf(Expr *e) {
		if (e->type == ExprType::BINARY) {
			auto *b = static_cast<BinExpr *>(e);
			const bool setBar = b->bar && b->left && kindOf(b->left->sty) == K::SE; // `a & b` on sets is a set: its truth is not `truthy(a) && truthy(b)`
			if (b->op == TokenType::AND && b->left && !setBar) return "(" + condOf(b->left) + " && " + condOf(b->right) + ")";
			if (b->op == TokenType::OR && b->left && !setBar) return "(" + condOf(b->left) + " || " + condOf(b->right) + ")";
			if (b->op == TokenType::NOT && !b->left) return "(!" + condOf(b->right) + ")";
		}
		Em v = ex(e);
		return truthy(v);
	}

std::string Emitter::truthy(const Em &v) {
		switch (v.k) {
		case K::B: return v.c;
		case K::I: return v.big ? "ys::itruthy(" + v.c + ")" : "((" + v.c + ") != 0)";
		case K::F: return "((" + v.c + ") != 0.0)";
		case K::FX: return "((" + v.c + ") != 0)";
		case K::LX: return "(!(" + v.c + ").empty())";
		case K::S: return "(!(" + v.c + ").empty())";
		case K::O: {
			// an object is true unless it is None; a class with __to_bool__ decides itself (probed: once per test in if / while / ! / and / or / ?: / bool())
			FnInfo *tb = v.ty ? dunderOn(v.ty, "__to_bool__") : nullptr;
			if (!v.ty) for (auto &kv : classes) for (FuncStmt *f : kv.second.methods) if (f->name == "__to_bool__") unsup("truth value of an object of unknown class", 0, 0);
			if (!tb) return "((" + v.c + ") != nullptr)";
			K tbk = kindOf(tb->f->retSty);
			if (tbk == K::N || ((tbk == K::I || tbk == K::F || tbk == K::S) && !bigT(tb->f->retSty))) { // LT7: any other result counts by its truth (probed: None is false, 5 is true)
				std::string o = tmp();
				std::string call = o + "->" + tb->cpp + "()";
				return "\001 auto " + o + " = (" + v.c + "); " + o + " != nullptr && " + (tbk == K::N ? "((void)" + call + ", false)" : truthy(Em{call, tbk, false, tb->f->retSty})) + "; })";
			}
			if (tbk != K::B) unsup("__to_bool__ that does not return a bool", tb->f->line, tb->f->col);
			std::string o = tmp();
			return "\001 auto " + o + " = (" + v.c + "); " + o + " != nullptr && " + o + "->" + tb->cpp + "(); })";
		}
		case K::P: return "ys::opt_truthy(" + v.c + ")";
		case K::NL: return "false";
		case K::N: return "((void)(" + v.c + "), false)"; // 8L: the truth of a call that yields None (`x and exit(1)` as a condition)
		case K::LO: case K::LI: case K::LF: case K::LB: case K::G: case K::D: case K::SE: return "(!(" + v.c + ").empty())";
		case K::T: case K::FN: return std::string("((void)(") + v.c + "), " + (v.k == K::T && v.ty && v.ty->args.empty() ? "false" : "true") + ")"; // LT2: an empty tuple is falsy
		case K::NM: return "ys::ntruthy(" + v.c + ")";
		case K::U: {
			if (!isClassUnion(v.ty) && ![&] { if (!isGenUnion(v.ty)) return false; for (auto *m : v.ty->args) if (m->k == TK::Class && kindOf(m) == K::O) return true; return false; }()) return "ys::utruthy(" + v.c + ")";
			// LT8K: per alternative: an object by its __to_bool__ (else true; null handle false), a scalar by its value
			std::string u = tmp(), r;
			for (size_t i = 0; i < v.ty->args.size(); i++) {
				TypeP a = v.ty->args[i];
				std::string g = "std::get<" + std::to_string(i) + ">(" + u + ")";
				std::string t = a->k == TK::Class && kindOf(a) == K::O ? truthy(Em{g, K::O, false, a}) : a->k == TK::None ? "false" : "ys::utruthy_x(" + g + ")";
				r += "(" + u + ".index() == " + std::to_string(i) + ") ? (" + t + ") : ";
			}
			return "\001 const auto " + u + " = (" + v.c + "); " + r + "false; })";
		}
		case K::RG: if (v.ty && v.ty->k == TK::Bytes) return "ys::bytes_truthy(" + v.c + ")"; if (libClassType(v.ty) || fileUnionT(v.ty)) return "ys::obj_truthy(" + v.c + ")"; unsup("truth value of this type", 0, 0);
		default: unsup("truth value of this type", 0, 0);
		}
	}

// `let x := y` of a list, then an `if` that gives x a new list on some path before anything reads x (`let partners := live  if probe >= 0: { partners = buckets[k] }`):
// the VM shares the list, native copies it, and the copy is wasted on the paths that assign. The let loses its value; every other path of the `if` starts with `x = y`.
// The elements of a list of lists, objects or strings carry a const mark when y is const, and the rewrite would hide the `let` that sets it: then x may only be read
// (onlyReadList); a list of numbers has no such mark.
// Proved: y is a const name declared once (it cannot change between the let and the `if`), x is declared once, the conditions of the `if` mention neither and run no call
// (nothing can change y or look at x before the fill), a branch counts as assigning only when assignFlow says every path through it assigns x before mentioning it.
// The rewrite is done on the tree before the analyses, which then see an ordinary valueless let and ordinary assignments.
void Emitter::sinkInits(const std::vector<Stmt *> &program) {
	if (!proofsOn || getenv("YS_NO_SINK")) return;
	std::function<void(FuncStmt *)> fn = [&](FuncStmt *f) {
		if (f->hasCaptures || !f->captures.empty()) return;
		std::map<std::string, int> declared;
		std::set<std::string> constNames;
		for (auto &p : f->params) { declared[p.name]++; if (p.isConst && p.mode == CopyMode::SHALLOW && !p.isVariadic && !p.isKwargs) constNames.insert(p.name); }
		bool bail = false;
		visitStmts(f->body, [&](Stmt *st) {
			switch (st->type) {
			case StmtType::LET: { auto *l = static_cast<LetStmt *>(st); declared[l->name]++; if (l->isConst) constNames.insert(l->name); break; }
			case StmtType::MULTI_LET: { auto *m = static_cast<MultiLetStmt *>(st); for (size_t i = 0; i < m->names.size(); i++) { declared[m->names[i]]++; if (m->isConsts[i]) constNames.insert(m->names[i]); } break; }
			case StmtType::FOR_EACH: for (auto &n : static_cast<ForEachStmt *>(st)->loopVars) declared[n]++; break;
			case StmtType::TRY: for (auto &c : static_cast<TryStmt *>(st)->catches) if (!c.binding.empty()) declared[c.binding]++; break;
			case StmtType::FUNC: case StmtType::CLASS: bail = true; break;
			default: break;
			}
		}, [&](Expr *x) { if (x->type == ExprType::LAMBDA) bail = true; });
		if (bail) return;
		auto noCall = [&](Expr *e) {
			bool ok = true;
			sw::visit(e, [&](Expr *x) {
				switch (x->type) {
				case ExprType::NUMBER: case ExprType::BOOL: case ExprType::STRING: case ExprType::VAR: case ExprType::BINARY: case ExprType::TERNARY: break;
				default: ok = false;
				}
				if (x->type == ExprType::BINARY && x->res) ok = false; // an operator that runs user code
			});
			return ok;
		};
		// every mention of the list x is `x = ...`, `length(x)` or `for const r in x` with a body that writes nothing through r
		auto onlyReadList = [&](const std::string &x) {
			std::set<const Expr *> good;
			auto isX = [&](Expr *e) { return e && e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == x; };
			bool known = true;
			visitStmts(f->body, [&](Stmt *st) {
				if (st->type == StmtType::ASSIGN) { auto *a = static_cast<AssignStmt *>(st); if (a->op == TokenType::ASSIGN && isX(a->target)) good.insert(a->target); }
				if (st->type == StmtType::FOR_EACH) {
					auto *fe = static_cast<ForEachStmt *>(st);
					if (fe->collections.size() == 1 && isX(fe->collections[0]) && fe->loopVars.size() == 1 && fe->isConst.size() == 1 && fe->isConst[0] && !(fe->isRef.size() == 1 && fe->isRef[0]) && loopReads(fe)) good.insert(fe->collections[0]);
				}
			}, [&](Expr *e) {
				if (e->type == ExprType::LAMBDA) known = false;
				if (e->type != ExprType::CALL) return;
				auto *c = static_cast<CallExpr *>(e);
				if (!c->callee && c->res && c->res->kind == Resolved::Builtin && c->name == "length" && c->args.size() == 1 && isX(c->args[0])) good.insert(c->args[0]);
			});
			visitStmts(f->body, [](Stmt *) {}, [&](Expr *e) { if (isX(e) && !good.count(e)) known = false; });
			return known;
		};
		auto numbers = [](TypeP t) { return t && t->k == TK::List && t->args.size() == 1 && t->args[0] && (t->args[0]->k == TK::Int || t->args[0]->k == TK::Float || t->args[0]->k == TK::Bool); };
		std::function<void(std::vector<Stmt *> &)> block = [&](std::vector<Stmt *> &b) {
			for (size_t i = 0; i < b.size(); i++) {
				Stmt *s = b[i];
				if (s && s->type == StmtType::LET && i + 1 < b.size() && b[i + 1] && b[i + 1]->type == StmtType::IF) {
					auto *l = static_cast<LetStmt *>(s);
					auto *c = static_cast<IfStmt *>(b[i + 1]);
					K k = l->sty ? kindOf(l->sty) : K::X;
					const bool listy = isList(k) || k == K::G || k == K::LO;
					bool ok = listy && !l->isConst && !l->asNarrow && l->value && l->value->type == ExprType::VAR && l->name.find('.') == std::string::npos && declared[l->name] == 1 && !bigT(l->sty) && l->sty->k != TK::Union;
					std::string y;
					if (ok) {
						y = static_cast<VarExpr *>(l->value)->name;
						ok = constNames.count(y) && declared[y] == 1 && y != l->name && l->value->sty && kindOf(l->value->sty) == k && cppT(l->value->sty) == cppT(l->sty);
					}
					if (ok) ok = noCall(c->condition) && !mentionsExpr(c->condition, l->name) && !mentionsExpr(c->condition, y);
					for (auto &el : c->elifs) if (ok) ok = noCall(el.first) && !mentionsExpr(el.first, l->name) && !mentionsExpr(el.first, y);
					if (ok) ok = numbers(l->sty) || onlyReadList(l->name);
					std::vector<std::vector<Stmt *> *> branches{&c->body};
					for (auto &el : c->elifs) branches.push_back(&el.second);
					branches.push_back(&c->elseBody); // (empty: no else, the fill makes one)
					std::vector<bool> assigns;
					bool any = false;
					if (ok) for (auto *br : branches) {
						bool as = false, flowOk = assignFlow(*br, 0, l->name, as);
						assigns.push_back(flowOk && as && !br->empty());
						any = any || assigns.back();
					}
					if (ok && any) {
						auto fill = [&]() {
							auto *tv = new VarExpr(l->name);
							tv->sty = l->sty; tv->line = l->line; tv->col = l->col;
							auto *sv = new VarExpr(y);
							sv->sty = l->value->sty; sv->line = l->value->line; sv->col = l->value->col;
							auto *a = new AssignStmt(tv, TokenType::ASSIGN, sv);
							a->line = l->line; a->col = l->col;
							return a;
						};
						for (size_t j = 0; j < branches.size(); j++) {
							if (assigns[j]) continue;
							auto &br = *branches[j];
							size_t at = 0;
							while (at < br.size() && br[at] && br[at]->type == StmtType::LET && static_cast<LetStmt *>(br[at])->asNarrow) at++; // `if v is T as n:` binds first
							br.insert(br.begin() + at, fill());
						}
						l->value = nullptr; // the declaration alone: every path assigns before it reads
					}
				}
				if (!s) continue;
				switch (s->type) {
				case StmtType::IF: { auto *c = static_cast<IfStmt *>(s); block(c->body); for (auto &el : c->elifs) block(el.second); block(c->elseBody); break; }
				case StmtType::WHILE: block(static_cast<WhileStmt *>(s)->body); break;
				case StmtType::DO_WHILE: block(static_cast<DoWhileStmt *>(s)->body); break;
				case StmtType::FOR: block(static_cast<ForStmt *>(s)->body); break;
				case StmtType::FOR_EACH: block(static_cast<ForEachStmt *>(s)->body); break;
				case StmtType::TRY: { auto *t = static_cast<TryStmt *>(s); block(t->tryBlock); for (auto &c : t->catches) block(c.body); block(t->elseBlock); block(t->finallyBlock); break; }
				case StmtType::SWITCH: { auto *w = static_cast<SwitchStmt *>(s); for (auto &c : w->cases) block(c.body); block(w->defaultBody); break; }
				default: break;
				}
			}
		};
		block(f->body);
	};
	for (Stmt *st : program) {
		if (st->type == StmtType::FUNC) fn(static_cast<FuncStmt *>(st));
		else if (st->type == StmtType::CLASS) {
			auto *c = static_cast<ClassStmt *>(st);
			for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody})
				for (Stmt *ms : *body) if (ms->type == StmtType::FUNC) fn(static_cast<FuncStmt *>(ms));
		}
	}
}

} // namespace ysemit
