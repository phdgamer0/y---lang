// Emitter statements: `stmt0`, try / throw, assignment, for / switch, loops over collections.
// Part of the native backend emitter for `#mode=strict` files (see strict_emit_internal.hpp for the split).
#include "strict_emit_internal.hpp"
#include <regex>

namespace ysemit {

void Emitter::stmt(Stmt *s, std::string &out, int d) {
		const bool keeps = plainFactStmt(s);
		if (!keeps && !(s->type == StmtType::EXPR && static_cast<ExprStmt *>(s)->expr->type == ExprType::INC_DEC)) ixFacts.clear(); // (an `a++` still uses them)
		ixPending.clear();
		struct Done { // a `let` that names a variable of a fact ends it (the same name, another variable)
			Emitter &em; Stmt *s; bool keeps;
			~Done() {
				if (!keeps) em.ixFacts.clear();
				else {
					const std::string mark = "$v" + static_cast<LetStmt *>(s)->name + "$";
					for (auto it = em.ixFacts.begin(); it != em.ixFacts.end();) it = it->first.find(mark) != std::string::npos ? em.ixFacts.erase(it) : std::next(it);
					for (auto &p : em.ixPending) if (p.first.find(mark) == std::string::npos) { auto it = em.ixFacts.find(p.first); if (it == em.ixFacts.end() || p.second < it->second) em.ixFacts[p.first] = p.second; }
				}
				em.ixPending.clear();
			}
		} done{*this, s, keeps};
		{ auto gb = guardBefore.find(s); if (gb != guardBefore.end()) out += ind(d) + gb->second + "\n"; }
		auto rh = refHookStmts.find(s);
		if (rh != refHookStmts.end() && s->type != StmtType::LET) for (VarExpr *v : rh->second) { // the hook of `@x` runs before the statement
			FuncStmt *h = refHookOf(classOfType(v->sty)->name);
			Em r = bindCall(fns[h], {}, v->line, v->col, objRef(v), fns[h].cpp, fns[h].ret);
			out += ind(d) + dropOf(r) + ";\n";
		}
		auto rh8 = rebindHold.find(s);
		if (rh8 != rebindHold.end()) {
			auto &h = rh8->second;
			out += ind(d) + "{ " + h[0] + ".push_back(std::make_shared<" + h[3] + ">(std::move(" + h[2] + "))); " + h[2] + ".clear(); if (" + h[1] + " == &" + h[2] + ") " + h[1] + " = " + h[0] + ".back().get(); }\n";
		}
		auto rb = rebindList.find(s);
		if (rb != rebindList.end()) {
			std::string V = "std::decay_t<decltype(" + rb->second.second + ")>";
			out += ind(d) + "{ ys::LDetach<" + V + "> d_(" + rb->second.second + ");\n";
			stmt0(s, out, d);
			out += ind(d) + "d_.commit(" + rb->second.first + ", " + rb->second.second + "); }\n";
		} else
			stmt0(s, out, d);
		auto b = bumpAfter.find(s);
		if (b != bumpAfter.end()) for (auto &g : b->second) out += ind(d) + "++" + g + "->g;\n";
	}

void Emitter::stmt0(Stmt *s, std::string &out, int d) {
		std::string I = ind(d);
		switch (s->type) {
		case StmtType::LET: {
			std::string b;
			if (static_cast<LetStmt *>(s)->name.compare(0, 7, "__ffib_") == 0 || static_cast<LetStmt *>(s)->name.compare(0, 7, "__ffis_") == 0) { // an `extern` block inside a function: binds when it runs
				out += ffiBind(static_cast<LetStmt *>(s), true);
				return;
			}
			letStmt(static_cast<LetStmt *>(s), b, false);
			out += b;
			return;
		}
		case StmtType::MULTI_LET: {
			std::string b;
			multiLet(static_cast<MultiLetStmt *>(s), b, false);
			out += b;
			return;
		}
		case StmtType::EXPR: {
			auto *x = static_cast<ExprStmt *>(s)->expr;
			if (x->type == ExprType::INC_DEC) {
				auto *inc = static_cast<IncDecExpr *>(x);
				if (inc->expr->sty && kindOf(inc->expr->sty) == K::O) {
					out += I + dropOf(incObj(inc)) + ";\n";
					return;
				}
				out += incCheck(inc, I);
				assign(incToAssign(inc), out, d);
				return;
			}
			if (x->type == ExprType::METHOD_CALL && static_cast<MethodCallExpr *>(x)->method == "flatten" && static_cast<MethodCallExpr *>(x)->args.empty() && static_cast<MethodCallExpr *>(x)->object->type == ExprType::VAR
				&& static_cast<MethodCallExpr *>(x)->res && static_cast<MethodCallExpr *>(x)->res->kind == Resolved::BuiltinMethod && cur && cur->f) {
				// 8L: `rows.flatten()` of a local list of flat lists: the VM turns the list into the flat list in place (its type changes). The name is re-bound to a new flat list; the
				// code after it may only print the name (the checker still types it as the nested list)
				auto *mc = static_cast<MethodCallExpr *>(x);
				const std::string nm = static_cast<VarExpr *>(mc->object)->name;
				VarInfo *vi = find(nm);
				K ik = vi && vi->ty && vi->ty->k == TK::List && vi->ty->args.size() == 1 ? kindOf(vi->ty->args[0]) : K::X;
				if (vi && scopes.back().count(nm) && vi->k == K::G && !vi->boxed && !vi->global && !vi->isAlias && !vi->dyn && !vi->eref && !vi->capBoxed && !isConstName(nm) && (ik == K::LI || ik == K::LF || ik == K::LB)) {
					std::set<const Expr *> okUse;
					bool bad = false;
					visitStmts(cur->f->body, [&](Stmt *st) { if (st->type == StmtType::FUNC) bad = true; }, [&](Expr *y) {
						if (y->type == ExprType::CALL && !static_cast<CallExpr *>(y)->callee && (isPrintFn(static_cast<CallExpr *>(y)->name)))
							for (auto *a : static_cast<CallExpr *>(y)->args) okUse.insert(a);
						if (y->type == ExprType::LAMBDA) bad = true;
					});
					visitStmts(cur->f->body, [](Stmt *) {}, [&](Expr *y) { if (y->type == ExprType::VAR && static_cast<VarExpr *>(y)->name == nm && (y->line > s->line || (y->line == s->line && y->col > s->col)) && !okUse.count(y)) bad = true; });
					if (!bad) {
						std::string et = ik == K::LI ? "long long" : ik == K::LF ? "double" : "ys::B8", nv = tmp();
						out += I + "std::vector<" + et + "> " + nv + ";\n" + I + "for (auto &_c : " + vi->cpp + ") for (auto _e : *_c) " + nv + ".push_back(_e);\n";
						vi->cpp = nv;
						vi->k = ik == K::LI ? K::LI : ik == K::LF ? K::LF : K::LB;
						vi->ty = tList(ik == K::LI ? tInt() : ik == K::LF ? tFloat() : tBool());
						return;
					}
				}
			}
			discardExpr = x;
			Em e = ex(x, true);
			out += I + dropOf(e) + ";\n";
			return;
		}
		case StmtType::DELETE: {
			Expr *tg = static_cast<DeleteStmt *>(s)->target;
			if (tg->type != ExprType::INDEX) unsup("delete of this target", s->line, s->col);
			auto *ix = static_cast<IndexExpr *>(tg);
			if (ix->base->sty && ix->base->type == ExprType::VAR && ix->index->type != ExprType::SLICE && ix->index->type != ExprType::RANGE) { // `delete l[i]` of a scalar list (S20)
				K lk = kindOf(ix->base->sty);
				VarInfo *lv = find(static_cast<VarExpr *>(ix->base)->name);
				if ((lk == K::LI || lk == K::LF || lk == K::LB || lk == K::LO) && lv && !lv->boxed && !lv->eref && !lv->isAlias && !lv->dyn) {
					Em idx = ex(ix->index);
					if (idx.k != K::I || idx.big) unsup("delete index of this type", s->line, s->col);
					out += I + "ys::ldel(" + lv->cpp + ", " + idx.c + ", " + std::to_string(s->line) + ", " + std::to_string(s->col) + ");\n";
					return;
				}
			}
			if (ix->base->sty && kindOf(ix->base->sty) == K::O && ix->index->type != ExprType::SLICE && ix->index->type != ExprType::RANGE) { // LT-B4: `delete obj[k]` runs the class's __delete__(k)
				const SType *ct = classOfType(ix->base->sty);
				auto cit = ct ? classes.find(ct->name) : classes.end();
				FuncStmt *dh = nullptr;
				if (cit != classes.end())
					for (CInfo *x : cit->second.mro)
						{ for (FuncStmt *f : x->methods) if (f->name == "__delete__") { dh = f; break; } if (dh) break; }
				if (!dh) unsup("delete of an object without __delete__", s->line, s->col);
				Em r = bindCall(fns[dh], {ix->index}, ix->line, ix->col, objRef(ix->base), fns[dh].cpp, fns[dh].ret);
				out += I + dropOf(r) + ";\n";
				return;
			}
			if (!ix->base->sty || kindOf(ix->base->sty) != K::D || (ix->base->type != ExprType::VAR && !(ix->base->type == ExprType::GET && simpleObj(static_cast<GetExpr *>(ix->base)->object)))) unsup("delete of this target", s->line, s->col);
			Em base = ex(ix->base), idx = ex(ix->index);
			if (idx.k != kindOf(base.ty->args[0]) || (idx.big && !safeInt(ix->index))) unsup("dict key of this kind", s->line, s->col);
			Sink ksk{"ys::S_TYPED", "", ix->line, ix->col};
			if (objKey(base.ty->args[0])) unsup("delete from a dict keyed by objects", s->line, s->col);
			out += I + "ys::ddel(" + base.c + ", " + conv(idx, idx.k, ksk, s->line, s->col, base.ty->args[0]) + ", " + std::to_string(s->line) + ", " + std::to_string(s->col) + ");\n";
			return;
		}
		case StmtType::ASSIGN: assign(static_cast<AssignStmt *>(s), out, d); return;
		case StmtType::MULTI_ASSIGN: multiAssign(static_cast<MultiAssignStmt *>(s), out, d); return;
		case StmtType::RETURN: {
			auto *r = static_cast<ReturnStmt *>(s);
			retNow = r->value;
			retLit = r->value && r->value->type == ExprType::LIST ? r->value : nullptr;
			if (r->value && r->value->type == ExprType::BINARY && (static_cast<BinExpr *>(r->value)->op == TokenType::AND || static_cast<BinExpr *>(r->value)->op == TokenType::OR)) andOrCopy.insert(r->value);
			if (!r->value) { emitJump('r', I, out, "", s->line, s->col); return; }
			// N6: a value of a scalar type (int, float, bool, None or a union of them, e.g. the loop variable of `int | None`) cannot be changed by the finally block
			auto scalarOnly = [](TypeP t) { std::function<bool(TypeP)> f = [&](TypeP u) { if (!u) return false; if (u->k == TK::Union) { for (TypeP a : u->args) if (!f(a)) return false; return true; } return u->k == TK::Int || u->k == TK::Float || u->k == TK::Bool || u->k == TK::None; }; return f(t); };
			if (!fins.empty() && !scalarOnly(r->value->sty) && !(cur->ret == K::I || cur->ret == K::F || cur->ret == K::B || cur->ret == K::N || cur->ret == K::O || cur->ret == K::NM) && ((r->value->type == ExprType::VAR && static_cast<VarExpr *>(r->value)->name != "None") || r->value->type == ExprType::INDEX || r->value->type == ExprType::GET))
				unsup("return of a variable or element that is not a number, bool or object inside try with finally (the VM returns the very object: the finally block's change shows in the result)", s->line, s->col);
			if (!fins.empty() && (cur->wide || bigT(cur->retTy))) unsup("return of this result type inside try with finally", s->line, s->col);
			if (cur->ret == K::N) {
				// LT1: `return None` / `return println(..)` (a value of type None) in a None function: the value is evaluated, the function ends; a constructor ignores a literal it returns
				Expr *rv = r->value;
				bool noneVal = rv->sty && rv->sty->k == TK::None && ((rv->type == ExprType::VAR && static_cast<VarExpr *>(rv)->name == "None") || rv->type == ExprType::CALL);
				bool ctorLit = cur->isCtor && (rv->type == ExprType::NUMBER || rv->type == ExprType::STRING || rv->type == ExprType::BOOL);
				bool getNone = rv->type == ExprType::GET && rv->sty && rv->sty->k == TK::None; // 8G: `return self.top` of a field of type None
				if (!noneVal && !ctorLit && !getNone) unsup("value returned from a None function", s->line, s->col);
				if (getNone) { Em v = ex(rv); out += I + "(void)(" + v.c + ");\n"; emitJump('r', I, out, "", s->line, s->col); return; }
				if (rv->type == ExprType::CALL) { Em v = ex(rv, true); out += I + dropOf(v) + ";\n"; }
				emitJump('r', I, out, "", s->line, s->col);
				return;
			}
		if (cur->retElem >= 0) { // S24: `return @l[e]` of a reference parameter that is a list of scalars
			Expr *rx = r->value;
			if (rx->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(rx)->mode == CopyMode::REF) rx = static_cast<OwnershipExpr *>(rx)->expr;
			if (!fins.empty()) unsup("function returning a reference inside try with finally", s->line, s->col);
			auto *ix = static_cast<IndexExpr *>(rx);
			if (slotMode) {
				VarInfo *lv = find(static_cast<VarExpr *>(ix->base)->name);
				Em idx = ex(ix->index);
				if (!lv || idx.k != K::I || idx.big) unsup("reference index of this type", s->line, s->col);
				out += I + "return ys::at_idx(" + idx.c + ", " + lv->cpp + ".size(), " + loc(ix) + ");\n";
				return;
			}
			Sink sk{"ys::S_RETURN", dn(cur->f->name), s->line, s->col};
			emitJump('r', I, out, convE(rx, cur->ret, sk, cur->retTy), s->line, s->col);
			return;
		}
		if (cur->retFld || cur->retGlob) { // the reference to a member of `this` / to a global variable (returnsMemberOrGlobal checked every return)
			if (!fins.empty()) unsup("function returning a reference inside try with finally", s->line, s->col);
			Expr *rx = r->value;
			if (rx->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(rx)->mode == CopyMode::REF) rx = static_cast<OwnershipExpr *>(rx)->expr;
			if (cur->retGlob) {
				VarInfo *gv = find(static_cast<VarExpr *>(rx)->name);
				if (!gv || !gv->global || gv->dyn || gv->boxed || gv->isAlias || gv->k != cur->ret) unsup("function returning a reference to this global variable", s->line, s->col);
				out += I + "return " + gv->cpp + ";\n";
				return;
			}
			if (rx->type == ExprType::INDEX) {
				auto *gx = static_cast<IndexExpr *>(rx);
				Em base = ex(gx->base), idx = ex(gx->index);
				if (idx.k != K::I || (idx.big && !safeInt(gx->index)) || base.c.compare(0, 6, "this->") != 0) unsup("reference into a field list of this form", s->line, s->col);
				Sink sk3{"ys::S_INDEX", "", s->line, s->col};
				out += I + "return ys::at(" + base.c + ", " + conv(idx, K::I, sk3, s->line, s->col) + ", " + loc(gx) + ");\n";
				return;
			}
			Em fe = ex(rx);
			if (fe.c.compare(0, 6, "this->") != 0 || fe.c.find_first_of("(){}") != std::string::npos) unsup("reference to a field of this form", s->line, s->col);
			out += I + "return " + fe.c + ";\n";
			return;
		}
		if ((r->value->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(r->value)->mode == CopyMode::REF) || (cur->f->returnsRef && r->value->type == ExprType::VAR)) {
			// `return @x` of a local variable or a by-value parameter: the VM raises OwnershipError when the return runs
			Expr *rx = r->value->type == ExprType::OWNERSHIP ? static_cast<OwnershipExpr *>(r->value)->expr : r->value;
			VarInfo *rv = rx->type == ExprType::VAR ? find(static_cast<VarExpr *>(rx)->name) : nullptr;
			bool refParam = false;
			if (rv) for (auto &p : cur->f->params) if (p.name == static_cast<VarExpr *>(rx)->name && p.mode == CopyMode::REF) refParam = true;
			if (rx->type == ExprType::INDEX && cur->retRef && fins.empty() && globalElemRet(cur->f, rx)) { // S25: a C++ reference to the element of the frozen global list
				auto *gx = static_cast<IndexExpr *>(rx);
				VarInfo *gv = find(static_cast<VarExpr *>(gx->base)->name);
				Em idx = ex(gx->index);
				if (!gv || !gv->global || gv->dyn || gv->boxed || idx.k != K::I || (idx.big && !safeInt(gx->index)) || elemOf(gv->k) != cur->ret) unsup("reference into a global list of this type", s->line, s->col);
				Sink sk3{"ys::S_INDEX", "", s->line, s->col};
				out += I + "return ys::at(" + gv->cpp + ", " + conv(idx, K::I, sk3, s->line, s->col) + ", " + loc(gx) + ");\n";
				return;
			}
			if (rx->type == ExprType::INDEX && plainParamElem(cur->f, rx) && !cur->retRef && cur->retElem < 0) { // 8D: `return @p[i]` of a by-value list parameter: the index is checked, then the reference is dead at the caller (ruling 4)
				Em ix0 = ex(rx);
				out += I + "(void)(" + ix0.c + ");\n" + I + "ys::dead_ref_at(" + std::to_string(s->line) + ", " + std::to_string(s->col) + ");\n";
				return;
			}
			if (refParam && cur->retRef && fins.empty() && rv->k == cur->ret && !rv->boxed && !rv->dyn && cppK(rv->k, rv->ty) == cppK(cur->ret, cur->retTy)) { out += I + "return " + rv->cpp + ";\n"; return; }
			if (!rv || rv->global || rv->isAlias || refParam || !rv->aliasOk || !fins.empty()) unsup("function returning a reference", s->line, s->col);
			out += I + "ys::raise(\"OwnershipError\", \"Cannot return a reference to a local variable\", " + std::to_string(s->line) + ", " + std::to_string(s->col) + ");\n";
			return;
		}
		if (cur->ret == K::TR) {
			tupSinkExpr = r->value; tupSinkPre = "Type mismatch for the return value of '" + dn(cur->f->name) + "': "; tupSinkLine = s->line; tupSinkCol = s->col;
			emitJump('r', I, out, tupReturn(r->value, s->line, s->col), s->line, s->col);
			tupSinkExpr = nullptr;
			return;
		}
		Sink sk{"ys::S_RETURN", dn(cur->f->name), s->line, s->col};
		if (isCellKind(cur->ret)) {
			// the VM returns the very object: a caller's `let r := f()` would share it with the list it came from
			Expr *rv = r->value;
			bool shared = false;
			if (rv->type == ExprType::VAR) { VarInfo *vi = find(static_cast<VarExpr *>(rv)->name); shared = vi && vi->boxed; }
if (rv->type == ExprType::INDEX && static_cast<IndexExpr *>(rv)->base->sty && kindOf(static_cast<IndexExpr *>(rv)->base->sty) == K::G) shared = true;
			// an instance of an imported generic exists only in this file: module code cannot call it, so `allRisky` (a module's callers are unknown) does not apply
			bool mainOnly = !cur->f->genericOrigin.empty() || (cur->cls && cur->cls->decl && !cur->cls->decl->genericOrigin.empty());
			if (shared && strFrozen && !strCallMut && cur->retTy && cur->retTy->k == TK::Str) shared = false; // D221: no string is changed in place anywhere that something else could see it: sharing a string is not observable
			if (shared && !cur->cellTwin && ((allRisky && !mainOnly) || riskyResults.count(cur->f->name))) unsup("return of a string or list that is shared with a list", s->line, s->col);
		}
		if (r->value->type == ExprType::COMPREHENSION || r->value->type == ExprType::LIST) { compSinkExpr = r->value; compSinkPre = "Type mismatch for the return value of '" + dn(cur->f->name) + "': "; compSinkLine = s->line; compSinkCol = s->col; compSinkPrint = false; }
		if (r->value->type == ExprType::TUPLE) { tupSinkExpr = r->value; tupSinkInto.clear(); tupSinkPre = "Type mismatch for the return value of '" + dn(cur->f->name) + "': "; tupSinkLine = s->line; tupSinkCol = s->col; }
		if (bigT(cur->retTy)) { Em rv = ex(r->value); if (rv.k != K::I && rv.k != K::B) unsup("bigint result from this value", s->line, s->col); out += I + "return " + (cur->retTy->k == TK::BigInt ? "ys::to_bg(" : "(") + asIntLike(rv) + ");\n"; }
		else if (cellMode) { // generics v5 (5a): the twin hands back the cell the VM shares (an element of a list, a variable held in a list, another twin's result); any other value is a fresh cell
			if (!fins.empty()) unsup("a returned element cell inside try with finally", s->line, s->col);
			Expr *rv = r->value;
			std::string cellE;
			if (Expr *tc = twinCallOf(rv)) cellE = twinCell(tc);
			else if (rv->type == ExprType::TERNARY || rv->type == ExprType::BINARY) { // generics v5.1: `a if c else b` / `a or b` of shared results: the cell of the operand taken
				if (twinShared(rv)) { shapeAny = true; try { cellE = handle(rv, cur->retTy); } catch (...) { shapeAny = false; throw; } shapeAny = false; } else cellE = "ys::mkc<" + cppK(cur->ret, cur->retTy) + ">(" + convE(rv, cur->ret, sk, cur->retTy) + ")";
			} else if (rv->type == ExprType::INDEX && twinShared(rv)) {
				Em v = ex(rv);
				if (v.c.compare(0, 7, "ys::dr(") != 0 || v.c.back() != ')') unsup("an element returned as a cell (this form of index)", s->line, s->col);
				cellE = v.c.substr(7, v.c.size() - 8);
			} else if (rv->type == ExprType::VAR && twinShared(rv) && find(static_cast<VarExpr *>(rv)->name) && find(static_cast<VarExpr *>(rv)->name)->boxed) cellE = find(static_cast<VarExpr *>(rv)->name)->cpp;
			else if (rv->type == ExprType::GET && static_cast<GetExpr *>(rv)->object->type == ExprType::VAR && static_cast<VarExpr *>(static_cast<GetExpr *>(rv)->object)->name == "self" && cellField(static_cast<GetExpr *>(rv)->name, rv->sty)) cellE = "this->" + FLD(static_cast<GetExpr *>(rv)->name) + ".cell()"; // N1: the field's own cell
			else cellE = "ys::mkc<" + cppK(cur->ret, cur->retTy) + ">(" + convE(rv, cur->ret, sk, cur->retTy) + ")";
			emitJump('r', I, out, cellE, s->line, s->col);
		}
		else if (toMode) { // the text goes into the writer of the join; a return in the middle of the function leaves it as before
			std::function<void(Expr *, const std::string &)> give = [&](Expr *e, const std::string &II) { // `a if c else b` gives one side: no text is made for the other
				if (e->type == ExprType::TERNARY) {
					auto *t = static_cast<TernaryExpr *>(e);
					out += II + "if (" + condOf(t->condition) + ") {\n";
					give(t->trueBranch, II + "    ");
					out += II + "}\n";
					give(t->falseBranch, II);
					return;
				}
				const std::string v = convE(e, cur->ret, sk, cur->retTy);
				std::string q;
				size_t n;
				emitJump('r', II, out, asStrLit(v, q, n) ? "ys_wr_.put(" + q + ", " + std::to_string(n) + ")" : "ys::wr_ret(ys_wr_, " + v + ")", s->line, s->col);
			};
			give(r->value, I);
		}
		else {
			if (Expr *tc = (cur->cellTwin || cur->refTwin) ? twinCallOf(r->value, false) : nullptr) twinOk.insert(tc); // the value version of a twin: a copy is what its callers of the value version take
			emitJump('r', I, out, (cur->ret == K::O || cur->ret == K::U) ? ctagIf(r->value, convE(r->value, cur->ret, sk, cur->retTy)) : ctagCont(r->value, convE(r->value, cur->ret, sk, cur->retTy)), s->line, s->col);
		}
		tupSinkExpr = nullptr;
		compSinkExpr = nullptr;
			return;
		}
		case StmtType::IF: {
			auto *i = static_cast<IfStmt *>(s);
			prepAs(i->body);
			for (auto &el : i->elifs) prepAs(el.second);
			IfChain chain(i->elifs.size() + 1, i->elifs.size() >= 50 ? tmp() : "");
			out += chain.begin(I) + I + "if (" + condOf(i->condition) + ") {\n";
			scoped(i->body, out, d + 1);
			out += I + "}";
			for (auto &el : i->elifs) {
				out += " " + chain.next(I) + "if (" + condOf(el.first) + ") {\n";
				scoped(el.second, out, d + 1);
				out += I + "}";
			}
			if (!i->elseBody.empty()) {
				out += " else {\n";
				scoped(i->elseBody, out, d + 1);
				out += I + "}";
			}
			out += '\n' + chain.end(I);
			return;
		}
		case StmtType::WHILE: {
			auto *w = static_cast<WhileStmt *>(s);
			if (rng::Halving h; rf.halve.count(w) && rng::halving(w, h)) {
				auto plain = [](VarInfo *v) { return v && v->k == K::I && !bigT(v->ty) && !v->boxed && !v->dyn && !v->global && !v->viaRef && !v->eref && !v->capBoxed; };
				VarInfo *x = find(h.x), *n = find(h.n);
				if (plain(x) && plain(n)) {
					out += I + "if (" + x->cpp + " > " + std::to_string(h.stop) + ") { // one step per bit\n" + I + "    " + n->cpp + " += " + std::to_string(64 - h.stop) + " - __builtin_clzll((unsigned long long)" + x->cpp + ");\n" + I + "    " + x->cpp + " = " + std::to_string(h.stop) + ";\n" + I + "}\n";
					return;
				}
			}
			prepAs(w->body);
			versioned(w, out, d, [&](std::string &o, int dd) {
				o += ind(dd) + "while (" + condOf(w->condition) + ") {\n";
				loops.push_back({});
				{ std::string b; scoped(w->body, b, dd + 1); wrapBody(b, o, dd + 1); }
				loops.pop_back();
				o += ind(dd) + "}\n";
			});
			return;
		}
		case StmtType::DO_WHILE: {
			auto *w = static_cast<DoWhileStmt *>(s);
			// `continue` in a do-while jumps to the condition, as in C++
			out += I + "do {\n";
			loops.push_back({});
			{ std::string b; scoped(w->body, b, d + 1); wrapBody(b, out, d + 1); }
			loops.pop_back();
			out += I + "} while (" + condOf(w->condition) + ");\n";
			return;
		}
		case StmtType::FOR: forStmt(static_cast<ForStmt *>(s), out, d); return;
		case StmtType::FOR_EACH: forEach(static_cast<ForEachStmt *>(s), out, d); return;
		case StmtType::BREAK: emitJump('b', I, out, "", s->line, s->col); return;
		case StmtType::CONTINUE: emitJump('c', I, out, "", s->line, s->col); return;
		case StmtType::SWITCH: switchStmt(static_cast<SwitchStmt *>(s), out, d); return;
		case StmtType::SKIP: {
			auto *sk = static_cast<SkipStmt *>(s);
			auto *n = sk->count && sk->count->type == ExprType::NUMBER ? static_cast<NumberExpr *>(sk->count) : nullptr;
			if (!loops.empty() && loops.back().skipStep.empty() && n && !n->isFloat && n->val == 1) { // D172: a plain `skip` in a while / do-while / for loop is `continue`
				emitJump('c', I, out, "", s->line, s->col);
				return;
			}
			if (loops.empty() || loops.back().skipStep.empty()) unsup("skip outside a range/list loop", s->line, s->col);
			if (!n || n->isFloat || n->val < 1 || (n->val >= 1073741824.0 && !loops.back().rng.empty())) { // a literal that large in a range loop would overflow `ii += is * n`
				// S25: a computed (or negative) count on a loop over a list-like value: the VM's counter is clamped to 0 below and saturates above (ys::skip_idx)
				const std::string &ss = loops.back().skipStep;
				bool idxLoop = ss.size() > 4 && ss.compare(ss.size() - 4, 4, " += ") == 0 && ss.find('*') == std::string::npos;
				if (!idxLoop && loops.back().rng.empty()) unsup("skip with a computed count in this loop", s->line, s->col);
				Em e = ex(sk->count);
				if (e.k != K::I) unsup("skip with a count that is not an int", s->line, s->col);
				Sink sn{"ys::S_SKIP", "", s->line, s->col};
				if (!idxLoop) out += I + "ys::skip_rng(" + loops.back().rng + ", " + "ys::skip_nz(" + conv(e, K::I, sn, sk->count->line, sk->count->col) + ", " + std::to_string(s->line) + ", " + std::to_string(s->col) + "));\n";
				else out += I + "ys::skip_idx(" + ss.substr(0, ss.size() - 4) + ", " + "ys::skip_nz(" + conv(e, K::I, sn, sk->count->line, sk->count->col) + ", " + std::to_string(s->line) + ", " + std::to_string(s->col) + "));\n";
				emitJump('c', I, out, "", s->line, s->col); // ruling 8: `skip n` ends the round like `continue`
				return;
			}
			if (n->val > 1) out += I + loops.back().skipStep + std::to_string((long long)n->val - 1) + ";\n";
			emitJump('c', I, out, "", s->line, s->col);
			return;
		}
		case StmtType::TRY: tryStmt(static_cast<TryStmt *>(s), out, d); return;
		case StmtType::THROW: throwStmt(static_cast<ThrowStmt *>(s), out, d); return;
		case StmtType::ASSERT: {
			auto *a = static_cast<AssertStmt *>(s);
			std::string c = condOf(a->condition);
			if (a->message) {
				Em m = ex(a->message);
				if (m.k != K::S) unsup("assert message that is not a string", s->line, s->col);
				out += I + "if (!" + c + ") ys::raise_assert(" + m.c + ", true, " + std::to_string(s->line) + ", " + std::to_string(s->col) + ");\n";
			} else
				out += I + "if (!" + c + ") ys::raise_assert(std::string(), false, " + std::to_string(s->line) + ", " + std::to_string(s->col) + ");\n";
			return;
		}
		case StmtType::IMPORT: {
			auto *im = static_cast<ImportStmt *>(s);
			if (modId.count(im->libName)) { out += I + fileImport(im, true) + "\n"; return; }
			if (!libImport(im) && !std::set<std::string>{"Math", "Random", "Time", "Os", "System", "Regex", "FileStream", "Vector", "Events", "Serial", "Ffi", "Process", "Json", "Hash", "Encoding", "Csv", "Itertools", "Collections"}.count(im->libName)) unsup("import of " + im->libName, s->line, s->col);
			return;
		}
		case StmtType::FUNC:
			if (!nestedOk.count(static_cast<FuncStmt *>(s))) unsup("function defined in this place", s->line, s->col);
			return;
		default: unsup("statement kind", s->line, s->col);
		}
	}

bool Emitter::hasJump(const std::vector<Stmt *> &ss) {
		bool r = false;
		visitStmts(ss, [&](Stmt *s) {
			if (s->type == StmtType::RETURN || s->type == StmtType::BREAK || s->type == StmtType::CONTINUE || s->type == StmtType::SKIP) r = true;
		}, [](Expr *) {});
		return r;
	}

	// a return (kind 'r', value expression rv or "" for none), break ('b') or continue ('c'): through the finally blocks it leaves, innermost first
void Emitter::emitJump(char kind, const std::string &I, std::string &out, const std::string &rv, int line, int col) {
		size_t t = 0, j = loops.size();
		if (kind == 'b') t = loops.empty() ? 0 : loops.size() - 1;
		if (kind == 'c') {
			while (j > 0 && loops[j - 1].isSwitch) j--;
			if (j == 0) unsup("continue outside a loop", line, col);
			t = j - 1;
		}
		for (auto &sm : smStack) if (kind == 'r' || sm.loopDepth > t) out += I + sm.name + ".early = true;\n"; // the handles of the scopes this jump leaves die by cancelling their tasks
		for (size_t m = fins.size(); m-- > 0;) {
			FinCtx &f = fins[m];
			if (kind != 'r' && t >= f.depth) continue; // the target loop is inside this try
			if (kind == 'r') { f.ret = true; out += I + (rv.empty() ? "" : "_rv" + f.id + " = " + rv + "; ") + "_j" + f.id + " = 1; goto _fin" + f.id + ";\n"; }
			else if (kind == 'b') { f.brk = true; out += I + "_j" + f.id + " = 2; goto _fin" + f.id + ";\n"; }
			else { f.cnt = true; out += I + "_j" + f.id + " = 3; goto _fin" + f.id + ";\n"; }
			return;
		}
		if (kind == 'r') out += I + (rv.empty() ? "return;\n" : "return " + rv + ";\n");
		else if (kind == 'b') out += I + "break;\n";
		else if (j == loops.size()) out += I + "continue;\n";
		else { // `continue` in a switch continues the enclosing loop: jump to the end of its body
			if (loops[j - 1].label.empty()) loops[j - 1].label = "cont_" + std::to_string(++uniq);
			out += I + "goto " + loops[j - 1].label + ";\n";
		}
	}

// the second copy of a finally block: a C++ label is visible in the whole function, so the labels defined in the copy get names of their own
std::string Emitter::relabel(const std::string &code) {
		static const std::regex def("\\n *((?:cont_|_fin)[0-9_]+): ;");
		std::string r = code;
		for (std::sregex_iterator it(code.begin(), code.end(), def), end; it != end; ++it) {
			const std::string from = (*it)[1].str(), to = from + "_" + std::to_string(++uniq);
			for (const std::string &tail : {std::string(": ;"), std::string(";")})
				for (size_t p = 0; (p = r.find(from + tail, p)) != std::string::npos; p += to.size()) r.replace(p, from.size(), to);
		}
		return r;
	}

void Emitter::tryStmt(TryStmt *t, std::string &out, int d) {
		std::string I = ind(d);
		bool fin = !t->finallyBlock.empty();
		std::string finBody;
		if (fin && hasJump(t->finallyBlock)) {
			// LT1: a jump inside a finally block runs natively (a return in the handler swallows the error). VM quirk: a call of a function whose finally block holds no call and
			// only jumps can be folded at compile time and then loses the side effects of the try body; such a shape stays refused when the try part has a call
			bool skipIn = false, finCalls = false, bodyCalls = false;
			auto isCall = [](Expr *e) { return e->type == ExprType::CALL || e->type == ExprType::METHOD_CALL; };
			visitStmts(t->finallyBlock, [&](Stmt *st) { if (st->type == StmtType::SKIP) skipIn = true; }, [&](Expr *e) { if (isCall(e)) finCalls = true; });
			visitStmts(t->tryBlock, [](Stmt *) {}, [&](Expr *e) { if (isCall(e)) bodyCalls = true; });
			for (auto &c : t->catches) visitStmts(c.body, [](Stmt *) {}, [&](Expr *e) { if (isCall(e)) bodyCalls = true; });
			if (skipIn) unsup("skip inside a finally block", t->line, t->col);
			if (!finCalls && bodyCalls) unsup("return/break/continue inside a finally block that has no call (the VM may fold the call and drop the try part's output)", t->line, t->col);
		}
		if (fin) {
			push();
			block(t->finallyBlock, finBody, d + 2);
			pop();
			if (gSpawnTicks) finBody = I + "        ys::tk::Shield _sh;\n" + finBody;
		}
		const std::string okv = "_ok" + std::to_string(++uniq); // `else` runs only when the try block finished without an error
		std::string pre, o;
		if (fin) {
			FinCtx fc;
			fc.id = std::to_string(++uniq);
			fc.depth = loops.size();
			fins.push_back(fc);
		}
		if (!t->elseBlock.empty()) pre += I + "    bool " + okv + " = false;\n";
		if (fin) o += I + "    try {\n";
		o += I + "    try {\n";
		{
			std::vector<std::string> cts;
			for (auto &c : t->catches) { if (c.types.empty()) cts.push_back("Error"); for (auto &n : c.types) cts.push_back(n); }
			tryCatches.push_back(cts);
			if ((anyWarnThrow || !dtorClasses.empty()) && !cts.empty()) { // the VM looks for a handler in every frame when a Warning is thrown (S16); with destructors an uncaught error is known at the throw (ruling 2)
				std::string id = std::to_string(++uniq), names;
				for (auto &n : cts) names += (names.empty() ? "" : ", ") + quote(n);
				o += I + "        static const std::vector<const char *> _tc" + id + " = {" + names + "};\n" + I + "        ys::TryReg _tr" + id + "(&_tc" + id + ");\n";
			}
			if (pendOn) o += I + "        {\n";
			scoped(t->tryBlock, o, d + 2);
			if (pendOn) o += I + "        }\n" + I + "        ys::pend_check();\n";
			tryCatches.pop_back();
		}
		if (!t->elseBlock.empty()) o += I + "        " + okv + " = true;\n";
		o += I + "    }";
		if (!t->catches.empty()) {
			o += " catch (ys::Error &_e) {\n";
			bool first = true;
			for (auto &c : t->catches) {
				std::string cond;
				for (auto &n : c.types) {
					if (!isBuiltinErr(n) && !(classes.count(n) && isErrC(&classes[n]))) unsup("catch of " + n, c.line, c.col);
					cond += (cond.empty() ? "" : " || ") + std::string("_e.is(") + quote(n) + ")";
				}
				if (cond.empty()) cond = "true";
				o += I + "        " + (first ? "if" : "else if") + " (" + cond + ") {\n";
				first = false;
				push();
				if (!c.binding.empty() && c.sty && c.sty->k == TK::Class && classes.count(c.sty->name) && isErrC(&classes[c.sty->name])) {
					// the bound value is the thrown instance itself
					VarInfo &v = declare(c.binding, K::O, false, c.line, c.col, c.sty);
					o += I + "            " + cppT(c.sty) + " " + v.cpp + " = " + (classes.count(c.sty->name) && classes[c.sty->name].fam ? "ys::dcast<" : "ys::scast<") + CN(c.sty->name) + ">(_e.obj);\n";
				} else if (!c.binding.empty()) {
					VarInfo v;
					v.cpp = VN(c.binding);
					v.k = K::X;
					scopes.back()[c.binding] = v;
					errVars.insert(c.binding);
					o += I + "            ys::Error " + v.cpp + " = _e;\n";
				}
				if (gSpawnTicks) for (auto &n : c.types) if (n == "CancelledError") { o += I + "            ys::tk::Shield _sh;\n"; break; }
				block(c.body, o, d + 3);
				errVars.erase(c.binding);
				pop();
				o += I + "        }\n";
			}
			o += I + "        else throw;\n";
			o += I + "    }\n";
		} else
			o += " catch (ys::Error &) { throw; }\n";
		if (!t->elseBlock.empty()) {
			o += I + "    if (" + okv + ") {\n";
			scoped(t->elseBlock, o, d + 2);
			o += I + "    }\n";
		}
		std::string post;
		if (fin) {
			FinCtx fc = fins.back();
			fins.pop_back();
			const std::string &id = fc.id;
			if (fc.ret || fc.brk || fc.cnt) {
				pre += I + "    int _j" + id + " = 0;\n";
				if (fc.ret && cur->ret != K::N) pre += I + "    " + cppK(cur->ret, cur->retTy) + " _rv" + id + "{};\n";
				o += I + "    _fin" + id + ": ;\n";
			}
			o += I + "    } catch (...) {\n" + finBody + I + "        throw;\n" + I + "    }\n";
			o += I + "    {\n" + relabel(finBody) + I + "    }\n";
			if (fc.ret) { post += I + "    if (_j" + id + " == 1) {\n"; emitJump('r', I + "        ", post, cur->ret == K::N ? "" : "std::move(_rv" + id + ")", t->line, t->col); post += I + "    }\n"; }
			if (fc.brk) { post += I + "    if (_j" + id + " == 2) {\n"; emitJump('b', I + "        ", post, "", t->line, t->col); post += I + "    }\n"; }
			if (fc.cnt) { post += I + "    if (_j" + id + " == 3) {\n"; emitJump('c', I + "        ", post, "", t->line, t->col); post += I + "    }\n"; }
		}
		out += I + "{\n" + pre + o + post + I + "}\n";
	}

	// a Warning (the type or a descendant, built-in or a user class): the VM shows it and goes on with the next statement unless a `catch` takes it. Not matched: refused (S15, n08)
bool Emitter::isWarnName(const std::string &n) {
		std::string b = n;
		auto c = classes.find(n);
		if (c != classes.end()) for (const CInfo *x : c->second.mro) if (!x->errRoot.empty()) b = x->errRoot;
		for (const ErrorTypeInfo *e = findErrorType(b); e; e = e->parent[0] ? findErrorType(e->parent) : nullptr)
			if (std::string(e->name) == "Warning") return true;
		return false;
	}

std::vector<std::string> Emitter::errLineage(const std::string &n) { // the class, its user ancestors, the built-in ones
		std::vector<std::string> r;
		std::string b = n;
		auto c = classes.find(n);
		if (c != classes.end()) {
			for (const CInfo *x : c->second.mro) { r.push_back(x->name); if (!x->errRoot.empty()) b = x->errRoot; }
		}
		for (const ErrorTypeInfo *e = findErrorType(b); e; e = e->parent[0] ? findErrorType(e->parent) : nullptr) r.push_back(e->name);
		r.push_back("Error");
		return r;
	}

void Emitter::throwStmt(ThrowStmt *t, std::string &out, int d) {
	struct Cold { int &n; Cold(int &x) : n(x) { n++; } ~Cold() { n--; } } cold(coldMsg); // the text of an error is built once: the plain form keeps the function's size (and so its inlining) as it was
		std::string I = ind(d);
		bool softWarn = false;
		{
			std::string wn;
			if (!t->errorType.empty() && isWarnName(t->errorType)) wn = t->errorType;
			else if (t->errorType.empty() && t->message && t->message->sty && classOfType(t->message->sty) && isWarnName(classOfType(t->message->sty)->name)) wn = classOfType(t->message->sty)->name;
			if (!wn.empty()) { // shown and the next statement runs, unless a handler matches: only a `catch` of the enclosing try body (same function) is certain
				std::vector<std::string> lin = errLineage(wn);
				bool caught = false;
				for (auto &cts : tryCatches) for (auto &n : cts) if (std::find(lin.begin(), lin.end(), n) != lin.end()) caught = true;
				bool objForm = t->errorType.empty() && t->message && t->message->sty && classOfType(t->message->sty) && (t->message->type == ExprType::CALL || t->message->type == ExprType::VAR);
				if (!caught && !(!t->errorType.empty() && !classes.count(t->errorType) && isBuiltinErr(t->errorType) && !(t->message && t->message->type == ExprType::CALL)) && !objForm) unsup("throw of a Warning that no catch of its own try block takes (the VM shows it and goes on)", t->line, t->col);
				if (!caught && objForm) softWarn = true; // LT1: shown by the VM when no active try takes it: ys::warn_obj
			}
			if (wn.empty() && t->errorType.empty() && anyWarnThrow && t->message && t->message->type == ExprType::VAR && errVars.count(static_cast<VarExpr *>(t->message)->name)) {
				bool caught = false;
				for (auto &cts : tryCatches) for (auto &n : cts) if (n == "Error") caught = true;
				if (!caught) unsup("rethrow of a caught error in a file that throws Warnings (a Warning is not rethrown by the VM)", t->line, t->col);
			}
		}
		if (t->errorType.empty() && t->message && t->message->type == ExprType::CALL) { // `throw ValueError("m")` of a built-in error: the same as `throw ValueError, "m"` (error position probed: the throw)
			auto *ce = static_cast<CallExpr *>(t->message);
			if (!ce->callee && !classes.count(ce->name) && isBuiltinErr(ce->name) && !isWarnName(ce->name) && ce->args.size() <= 1) {
				std::string msg = "std::string()";
				if (!ce->args.empty()) {
					if (ce->args[0]->type == ExprType::BINARY && static_cast<BinExpr *>(ce->args[0])->op == TokenType::COLON) unsup("named argument to an error constructor", t->line, t->col);
					Em m = ex(ce->args[0]);
					if (m.k != K::S) unsup("error message that is not a string", t->line, t->col);
					msg = fmtAny(m, t->line, t->col);
				}
				out += I + "ys::raise(" + quote(ce->name) + ", " + msg + ", " + std::to_string(t->line) + ", " + std::to_string(t->col) + ");\n";
				return;
			}
		}
		if (t->errorType.empty()) {
			// `throw e` of a caught error
			if (t->message && t->message->type == ExprType::VAR && errVars.count(static_cast<VarExpr *>(t->message)->name)) {
				out += I + "ys::throw_val(" + VN(static_cast<VarExpr *>(t->message)->name) + ", " + std::to_string(t->line) + ", " + std::to_string(t->col) + ");\n";
				return;
			}
			if (t->message && t->message->sty && classOfType(t->message->sty) && isErrC(&classes[classOfType(t->message->sty)->name])) {
				Em o = ex(t->message);
				out += I + (softWarn ? "ys::warn_obj(" : "ys::throw_obj_inl(") + o.c + ", " + std::to_string(t->line) + ", " + std::to_string(t->col) + ");\n";
				return;
			}
			if (t->message && t->message->sty && t->message->sty->k == TK::Class && kindOf(t->message->sty) == K::ER && (t->message->type == ExprType::VAR || t->message->type == ExprType::GET || (t->message->type == ExprType::CALL && static_cast<CallExpr *>(t->message)->res && static_cast<CallExpr *>(t->message)->res->kind == Resolved::Constructor))) {
				Em o = ex(t->message); // LT1: `throw ValueError("m", 42)`
				if (o.k == K::ER) { out += I + "ys::throw_val(" + o.c + ", " + std::to_string(t->line) + ", " + std::to_string(t->col) + ");\n"; return; }
			}
			unsup("throw of a value", t->line, t->col);
		}
		if (classes.count(t->errorType)) { // `throw C, msg` builds C(msg)
			CInfo &ci = classes[t->errorType];
			if (!isErrC(&ci)) unsup("throw of " + t->errorType, t->line, t->col);
			std::vector<FuncStmt *> cts = effectiveCtors(&ci);
			if (cts.size() > 1) unsup("throw of a class with overloaded constructors", t->line, t->col);
			std::vector<Expr *> args;
			if (t->message) args.push_back(t->message);
			Em o = newObject(ci, cts.empty() ? nullptr : cts[0], args, t->line, t->col);
			out += I + "ys::throw_obj_inl(" + o.c + ", " + std::to_string(t->line) + ", " + std::to_string(t->col) + ");\n";
			return;
		}
		if (!isBuiltinErr(t->errorType)) unsup("throw of " + t->errorType, t->line, t->col);
		std::string msg = "std::string()";
		if (t->message) {
			Em m = ex(t->message);
			msg = fmtAny(m, t->line, t->col);
		}
		out += I + (isWarnName(t->errorType) ? "ys::warn_or_raise(" : "ys::raise(") + quote(t->errorType) + ", " + msg + ", " + std::to_string(t->line) + ", " + std::to_string(t->col) + ");\n";
	}

	// `i++` / `i--` as a statement: the same as `i += 1`
	// `xs[i]++` raises "List index out of bounds" (the VM's own text for ++, a store says "out of range"): a check of the index first. The index is evaluated twice, so it must be pure.
std::string Emitter::incCheck(IncDecExpr *inc, const std::string &I) {
		if (inc->expr->type != ExprType::INDEX) return "";
		auto *ix = static_cast<IndexExpr *>(inc->expr);
		if (!ix->base->sty || kindOf(ix->base->sty) != K::LI) return "";
		bool pure = true;
		visit(ix, [&](Expr *x) {
			auto isInt = [](Expr *y) { return !y || (y->sty && y->sty->k == TK::Int); };
			if (x->type == ExprType::BINARY) { auto *b = static_cast<BinExpr *>(x); if (b->op != TokenType::PLUS && b->op != TokenType::MINUS && !(isInt(b->left) && isInt(b->right))) pure = false; } // arithmetic on ints: the second evaluation gives the same value (an error came with the first)
			else if (x->type == ExprType::GET) { if (!simpleObj(x)) pure = false; }
			else if (!(x->type == ExprType::VAR || x->type == ExprType::NUMBER || x->type == ExprType::INDEX)) pure = false;
		});
		if (!pure) unsup("++/-- on a list element whose index has side effects", inc->line, inc->col);
		Em b = ex(ix->base), i = ex(ix->index);
		if (i.k != K::I) unsup("++/-- index of this type", inc->line, inc->col);
		return (orderSeen({ix->base, ix->index}) ? I + "(void)" + b.c + ";\n" : "") + I + "ys::inc_check(" + b.c + ".size(), " + i.c + ", " + std::to_string(inc->line) + ", " + std::to_string(inc->col) + ");\n";
	}

AssignStmt *Emitter::incToAssign(IncDecExpr *inc) {
		if (kindOf(inc->expr->sty) != K::I && kindOf(inc->expr->sty) != K::FX) unsup("++ on this type", inc->line, inc->col);
		auto *one = new NumberExpr(1, false, "1");
		one->sty = inc->expr->sty;
		one->line = inc->line;
		one->col = inc->col;
		auto *a = new AssignStmt(inc->expr, inc->isIncrement ? TokenType::PLUS_EQ : TokenType::MINUS_EQ, one);
		a->line = inc->line;
		a->col = inc->col;
		if (rf.safe.count(inc)) rf.safe.insert(a);
		if (guardMode && gf.safe.count(inc)) gf.safe.insert(a);
		if (verSafe.count(inc)) verSafe.insert(a);
		if (verCalc.count(inc)) verCalc.insert(a);
		return a;
	}

std::string Emitter::varAssignExpr(AssignStmt *a) {
		auto *v = static_cast<VarExpr *>(a->target);
		VarInfo *vi = find(v->name);
		if (!vi && a->op == TokenType::ASSIGN && rebound.count(v->name) && a->value->sty && a->target->sty && kindOf(a->value->sty) == K::FN && cppT(a->value->sty) == cppT(a->target->sty)) {
			Em e = ex(a->value); // LT2: `greet = shout`
			if (e.k != K::FN) unsup("function rebinding to this value", a->line, a->col);
			return "gfn_" + v->name + " = " + e.c;
		}
		if (!vi) unsup("assignment to an unknown name", a->line, a->col);
		K k = vi->k;
		if (vi->constRef) { // S23
			if (a->op != TokenType::ASSIGN && !(a->value->type == ExprType::NUMBER || a->value->type == ExprType::STRING || a->value->type == ExprType::BOOL || a->value->type == ExprType::VAR)) unsup("compound assignment to a const reference", a->line, a->col);
			return "ys::raise(\"ConstError\", \"" + (vi->constMsg.empty() ? std::string("Cannot assign to const reference") : vi->constMsg) + "\", " + std::to_string(a->line) + ", " + std::to_string(a->col) + ")";
		}
		if (vi->eref && a->op != TokenType::ASSIGN) unsup("compound assignment to a reference that can die", a->line, a->col);
		Sink sk{vi->refElem ? (vi->refSink ? vi->refSink : "ys::S_ELEM") : vi->viaRef && (vi->isAlias || a->op == TokenType::ASSIGN) ? "ys::S_LOCKREF" : vi->viaRef ? "ys::S_LOCKED" : vi->locked || vi->lockedDecl ? "ys::S_LOCKED" : "ys::S_TYPED", vi->refElem ? std::string() : v->name, a->line, a->col};
		if (vi->typedBig) { // a declared bigint: any int or BigInt is stored as it is
			if (a->op == TokenType::ASSIGN) {
				Em e = ex(a->value);
				if (e.k != K::I && e.k != K::B) unsup("non-int stored into a bigint variable", a->line, a->col);
				return vi->cpp + " = " + asIntLike(e);
			}
			Em cur3{"ys::clone(" + vi->cpp + ")", K::I, true, vi->ty};
			Em res = compound(a, cur3);
			if (res.k != K::I) unsup("compound assignment result", a->line, a->col);
			return vi->cpp + " = " + asI(res);
		}
		if (vi->dyn) {
			std::string loc2 = std::to_string(a->line) + ", " + std::to_string(a->col);
			if (a->op == TokenType::ASSIGN) {
				Em e = ex(a->value);
				if (e.k != K::I && e.k != K::B) unsup("non-int stored into an int variable", a->line, a->col);
				return "ys::assign_locked(" + vi->cpp + ", " + asIntLike(e) + ", " + loc2 + ")";
			}
			Em cur3{"ys::clone(" + vi->cpp + ")", K::I, true};
			Em res = compound(a, cur3);
			if (res.k != K::I) unsup("compound assignment result", a->line, a->col);
			return "ys::assign_locked(" + vi->cpp + ", " + res.c + ", " + loc2 + ")";
		}
		if (vi->locked && k == K::F) {
			Em e = ex(a->value);
			if (a->op == TokenType::ASSIGN && e.k != K::F) unsup("int stored into a locked float variable", a->line, a->col);
		}
		std::string place = vi->boxed ? "(*" + vi->cpp + ")" : vi->cpp;
		auto store = [&](const std::string &val) { if (vi->borrowed) return vi->cpp + " = (" + val + ").get()"; return vi->boxed ? vi->cpp + " = ys::mkc<" + cppK(k, vi->ty) + ">(" + val + ")" : rebindTo(vi->cpp, k, val); }; // a boxed name is rebound: the list keeps the old object
		if (a->op == TokenType::ASSIGN) return store((k == K::O || k == K::U) ? ctagIf(a->value, convE(a->value, k, sk, vi->ty)) : convE(a->value, k, sk, vi->ty)); // (a variable that takes a const object can be passed as `@x`)
		if (k == K::S && !vi->boxed && a->op == TokenType::PLUS_EQ && !(pinsOn(), strPins) && !(vi->global && effectful(a->value)) && laterWrites(a->target, a->value) != 1 && !(strChange(a->target, {a->value}) & 1)) {
			Em rhs = ex(a->value); // in place: `s = s + x` would copy the whole string every time
			return strAppend(vi->cpp, fmtAny(rhs, a->line, a->col));
		}
		if (k == K::S && a->op == TokenType::PLUS_EQ) {
			const int ch = strChange(a->target, {a->value});
			if (ch == 3) unsup("an operand that a later operand of the same expression both changes in place and replaces", a->line, a->col);
			if (ch == 2) { const std::string t = tmp(), text = fmtAny(ex(a->value), a->line, a->col); return "\001 const std::string " + t + " = " + text + "; " + store(place + " + " + t) + "; })"; } // the change in place comes first
		}
		Em cur2{place, k, false, vi->ty};
		Em res = compound(a, cur2);
		return store(conv(res, k, sk, a->line, a->col, vi->ty));
	}

void Emitter::assign(AssignStmt *a, std::string &out, int d) {
		std::string pre, into; // what the VM says when a list or tuple literal with a BigInt in it is stored here
		if (a->op == TokenType::ASSIGN && a->value && (a->value->type == ExprType::LIST || a->value->type == ExprType::TUPLE) && a->target) {
			Expr *t = a->target;
			StaticRef sr;
			if (t->type == ExprType::VAR) pre = "Type mismatch for '" + static_cast<VarExpr *>(t)->name + "': ";
			else if (t->type == ExprType::GET && !staticRefOf(static_cast<GetExpr *>(t), sr)) pre = "Type mismatch for field '" + static_cast<GetExpr *>(t)->name + "': ";
			else if (t->type == ExprType::INDEX) {
				TypeP bt = static_cast<IndexExpr *>(t)->base->sty;
				if (bt && (bt->k == TK::List || bt->k == TK::Dict) && hasTypeWord(bt)) { pre = "Cannot put "; into = vmTypeWord(bt) + (bt->k == TK::Dict ? " as a value" : ""); }
			}
		}
		TupSink sinkHere(*this, pre.empty() ? nullptr : a->value, pre, into, a->line, a->col);
		std::string I = ind(d);
		if (a->lockType) unsup("typed field assignment", a->line, a->col);
		Expr *tg = a->target;
		if (tg->type == ExprType::INDEX) constResult(static_cast<IndexExpr *>(tg)->base);
		if (a->op == TokenType::ASSIGN && (tg->type == ExprType::INDEX || tg->type == ExprType::GET)) aliasStore(a->value); // N9
		if (a->op == TokenType::ASSIGN && tg->type == ExprType::GET && sharedResult(a->value) && aliasOf(a->value).key != aliasKey(tg)) unsup("the result of a method that hands out a list, dict or set something else holds, stored in a field (the VM shares it)", a->line, a->col); // (`self.xs = self.xs.sort()` is fine)
		IndexExpr *callIx = tg->type == ExprType::INDEX ? static_cast<IndexExpr *>(tg) : nullptr; // the index whose base is a call: `f()[0] = v`, and the `f()[0]` of `f()[0][1] = v`
		while (callIx && callIx->base->type == ExprType::INDEX) callIx = static_cast<IndexExpr *>(callIx->base);
		if (callIx && callIx != tg && kindOf(callIx->base->sty) != K::G) callIx = static_cast<IndexExpr *>(tg);
		const bool callBase = callIx && (callIx->base->type == ExprType::CALL || callIx->base->type == ExprType::METHOD_CALL), twinBase = callIx && (twinCallOf(callIx->base, false) || cellShape(callIx->base));
		if (callBase && !twinBase && (isList(kindOf(callIx->base->sty)) || kindOf(callIx->base->sty) == K::G || handsOut(callIx->base))) unsup("a store into a list that a call made and nothing holds", callIx->base->line, callIx->base->col);
		if (tg->type == ExprType::INDEX && !callBase && handsOut(static_cast<IndexExpr *>(tg)->base)) unsup("a store into a value that something else holds (`(xs if c else ys)[0] = 1`: the VM changes that very object)", a->line, a->col);
		if (twinBase && static_cast<IndexExpr *>(tg)->index->type != ExprType::RANGE && static_cast<IndexExpr *>(tg)->index->type != ExprType::SLICE) { // generics v5 (5a): `first(xs)[0] = 5` stores into the element the call hands back
			auto *ix = callIx;
			Expr *tc = ix->base;
			std::string nm = "__tw" + std::to_string(++uniq), inner;
			K tk = kindOf(tc->sty);
			if (!(isList(tk) || tk == K::G)) unsup("a generic call whose result the VM shares, of this type", tc->line, tc->col);
			push();
			std::string vc = declare(nm, tk, false, tc->line, tc->col, tc->sty).cpp;
			twinW = WCtx{true, "", a->line, a->col, true};
			std::string bind = twinBind(tc, vc);
			auto *v = new VarExpr(nm);
			v->sty = tc->sty; v->line = tc->line; v->col = tc->col;
			Expr *saved = ix->base;
			ix->base = v;
			try { assign(a, inner, d + 1); } catch (...) { ix->base = saved; pop(); throw; }
			ix->base = saved;
			pop();
			out += I + "{\n" + I + "    " + bind + "\n" + inner + I + "}\n";
			return;
		}
		if (tg->type == ExprType::INDEX) {
			auto *ix = static_cast<IndexExpr *>(tg);
			std::string bind, inner;
			const WCtx wsv = wctx;
			if (constTags) wctx = WCtx{true, "", a->line, a->col, true};
			const bool done = withHeld(ix->base, {ix->index, a->value}, {}, bind, [&] { wctx = wsv; assign(a, inner, d + 1); });
			wctx = wsv;
			if (done) { out += I + "{\n" + I + "    " + bind + "\n" + inner + I + "}\n"; return; }
		}
		if (tg->type == ExprType::VAR) {
			VarInfo *vv = find(static_cast<VarExpr *>(tg)->name);
			if (vv && vv->k == K::TL) unsup("assignment to a variable that holds a tuple of lists", a->line, a->col);
			if (vv && (vv->k == K::VC || !vv->vrefVec.empty())) { vecAssign(a, out, d); return; }
		} else if (tg->type == ExprType::INDEX && static_cast<IndexExpr *>(tg)->base->sty && static_cast<IndexExpr *>(tg)->base->sty->k == TK::Vector) { vecAssign(a, out, d); return; }
		if (tg->type == ExprType::VAR && a->op == TokenType::ASSIGN) { // 8D: `q = @l[3]` for `let q = @l[3]`: q already names that place, the VM does nothing
			VarInfo *qv = find(static_cast<VarExpr *>(tg)->name);
			std::string key = elemKeyOf(a->value);
			if (qv && !key.empty() && qv->elemKey == key && qv->isAlias && !qv->eref) return;
		}
		if (tg->type == ExprType::VAR && a->op == TokenType::ASSIGN && a->value && a->value->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(a->value)->mode == CopyMode::REF) { // 8F: `r = @y` / `r = @b.f` of a ys::VRef
			VarInfo *rv = find(static_cast<VarExpr *>(tg)->name);
			Expr *in = static_cast<OwnershipExpr *>(a->value)->expr;
			if ((gConstVar.count(in) || selfPlace(in)) && cur && cur->f && writesParam(cur->f, static_cast<VarExpr *>(tg)->name)) unsup("a reference variable that is written and pointed at a const (the VM raises ConstError)", a->line, a->col);
			if (rv && rv->vref && (in->type == ExprType::VAR || in->type == ExprType::GET)) {
				if (in->type == ExprType::VAR) {
					const std::string &yn = static_cast<VarExpr *>(in)->name;
					VarInfo *yv = yn == "self" ? nullptr : find(yn);
					bool param = false;
					if (cur && cur->f) for (auto &cp : cur->f->params) if (cp.name == yn) param = true;
					if (!yv || yv == rv || yv->k != rv->k || cppK(yv->k, yv->ty) != cppK(rv->k, rv->ty) || yv->global || yv->boxed || yv->dyn || yv->isAlias || yv->eref || yv->capBoxed || yv->borrowed || yv->bound != HUGE_VAL || isConstName(yn) || (yv->ty && yv->ty->k == TK::Union) || !(!yv->alive.empty() || (param && yv->aliasOk)))
						unsup("reference variable that is assigned a reference again", a->line, a->col);
					out += I + rv->cpp + ".bind_var(&" + yv->cpp + ", " + (yv->alive.empty() ? "nullptr" : yv->alive + ".a") + ");\n";
					return;
				}
				auto *g = static_cast<GetExpr *>(in);
				StaticRef sr;
				K fk = kindOf(g->sty);
				if (staticRefOf(g, sr) || !g->object->sty || !classOfType(g->object->sty) || g->object->type != ExprType::VAR || mayBeNull(g->object) || narrowedOpt(g) || fk != rv->k || bigT(g->sty) || cppK(fk, g->sty) != cppK(rv->k, rv->ty) || (g->sty && g->sty->k == TK::Union))
					unsup("reference to a field of this object", a->line, a->col);
				if (weakF(g->object->sty, g->name)) unsup("a reference to a weak field", g->line, g->col);
				out += I + rv->cpp + ".bind_obj(&(" + ex(g->object).c + ")->" + FLD(g->name) + fsfx(g->name, g->sty) + ", ys::op<ys::Obj>(" + ex(g->object).c + "));\n";
				return;
			}
		}
		if (tg->type == ExprType::VAR && a->op == TokenType::ASSIGN && a->value && a->value->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(a->value)->mode == CopyMode::REF
			&& static_cast<OwnershipExpr *>(a->value)->expr->type == ExprType::VAR && static_cast<VarExpr *>(static_cast<OwnershipExpr *>(a->value)->expr)->name != static_cast<VarExpr *>(tg)->name) {
			// S23: `r = @y` for a reference variable r of the same block: r names y from here on (a new C++ reference; the code before keeps the old one)
			const std::string &tn = static_cast<VarExpr *>(tg)->name, &yn = static_cast<VarExpr *>(static_cast<OwnershipExpr *>(a->value)->expr)->name;
			VarInfo *rv = find(tn), *yv = yn == "self" ? nullptr : find(yn);
			if (rv && yv && !yv->home.empty() && rv->home.empty() && yv->home == rv->cpp && !rv->boxed && !yv->boxed) { // `y = @r` where r already names y's place: the VM refuses the loop
				out += I + "ys::raise(\"RuntimeError\", \"A reference cannot refer to the place it is stored in\", " + std::to_string(a->line) + ", " + std::to_string(a->col) + ");\n";
				return;
			}
			if (!rv || !rv->isAlias || !rv->aliasOk || rv->boxed || rv->refElem || rv->eref || rv->global || !scopes.back().count(tn)) unsup("reference variable that is assigned a reference again", a->line, a->col);
			bool globalOk = yv && yv->global && !yv->dyn && (yv->k == K::I || yv->k == K::F || yv->k == K::B || yv->k == K::S || yv->k == K::LI || yv->k == K::LF || yv->k == K::LB || yv->k == K::G);
			if (!yv || !(yv->aliasOk || globalOk) || yv->boxed || yv->bound != HUGE_VAL || yv->k != rv->k || cppK(yv->k, yv->ty) != cppK(rv->k, rv->ty) || yv->k == K::P || isConstName(yn) || isConstName(tn) || (yv->ty && yv->ty->k == TK::Union)) unsup("reference variable that is assigned a reference again", a->line, a->col);
			VarInfo copy = *yv;
			copy.cpp = VN(tn) + "_r" + std::to_string(++uniq);
			copy.home = yv->home.empty() ? yv->cpp : yv->home;
			copy.isAlias = true; copy.aliasOk = true; copy.viaRef = rv->viaRef; copy.locked = rv->locked; copy.lockedDecl = false;
			out += I + cppK(copy.k, copy.ty) + " &" + copy.cpp + " = " + yv->cpp + ";\n";
			scopes.back()[tn] = copy;
			return;
		}
		if (tg->type == ExprType::VAR && a->op == TokenType::ASSIGN && a->value && a->value->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(a->value)->mode == CopyMode::REF
			&& static_cast<OwnershipExpr *>(a->value)->expr->type == ExprType::VAR && static_cast<VarExpr *>(static_cast<OwnershipExpr *>(a->value)->expr)->name == static_cast<VarExpr *>(tg)->name) { // S23: `x = @x`
			VarInfo *sv = find(static_cast<VarExpr *>(tg)->name);
			bool refParam = false;
			if (cur && cur->f) for (auto &cp : cur->f->params) if (cp.name == static_cast<VarExpr *>(tg)->name && cp.mode == CopyMode::REF) refParam = true;
			if (sv && !sv->isAlias && !sv->viaRef && !refParam && !sv->eref) {
				out += I + "ys::raise(\"RuntimeError\", \"A reference cannot refer to the place it is stored in\", " + std::to_string(a->line) + ", " + std::to_string(a->col) + ");\n";
				return;
			}
			if (sv && !sv->eref && !sv->refElem && (sv->isAlias || refParam)) return; // S24: a reference variable or parameter made a reference to itself: the VM does nothing
		}
		// S24: `x[i] = @y[j]` / `x[i] = @y` of a list: the VM refuses to put a reference into a typed list (after the operands' own index checks)
		if (tg->type == ExprType::INDEX && a->op == TokenType::ASSIGN && a->value && a->value->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(a->value)->mode == CopyMode::REF) {
			auto *tix = static_cast<IndexExpr *>(tg);
			Expr *vx = static_cast<OwnershipExpr *>(a->value)->expr;
			bool simpleV = vx->type == ExprType::VAR || (vx->type == ExprType::INDEX && static_cast<IndexExpr *>(vx)->base->type == ExprType::VAR && static_cast<IndexExpr *>(vx)->index->type != ExprType::RANGE && static_cast<IndexExpr *>(vx)->index->type != ExprType::SLICE);
			bool pure = true;
			visit(a->value, [&](Expr *y) { if (y->type == ExprType::CALL || y->type == ExprType::METHOD_CALL || y->type == ExprType::LAMBDA || y->type == ExprType::COMPREHENSION) pure = false; });
			visit(tix->index, [&](Expr *y) { if (y->type == ExprType::CALL || y->type == ExprType::METHOD_CALL || y->type == ExprType::LAMBDA || y->type == ExprType::COMPREHENSION) pure = false; });
			if (simpleV && pure && tix->base->type == ExprType::VAR && tix->base->sty && tix->base->sty->k == TK::List && tix->index->type != ExprType::RANGE && tix->index->type != ExprType::SLICE && vx->sty && tg->sty
				&& kindOf(tix->base->sty) != K::LO && kindOf(tix->base->sty) != K::G) {
				std::function<std::string(TypeP)> tw = [&](TypeP t) -> std::string {
					if (t->k == TK::List && t->args.size() == 1) return "list()[" + tw(t->args[0]) + "]";
					return vmTypeWord(t);
				};
				Em base = ex(tix->base), idx = ex(tix->index);
				if (idx.k != K::I || idx.big) unsup("reference index of this type", a->line, a->col);
				Em val = ex(vx);
				out += I + "(void)(" + val.c + ");\n";
				out += I + "(void)ys::at_w(" + base.c + ", " + idx.c + ", " + loc(tix) + ");\n";
				out += I + "ys::raise(\"TypeError\", " + quote("Cannot put @" + tw(vx->sty) + " into list()[" + tw(tg->sty) + "]") + ", " + std::to_string(a->line) + ", " + std::to_string(a->col) + ");\n";
				return;
			}
		}
		{ Expr *root = tg; while (root && (root->type == ExprType::INDEX || root->type == ExprType::GET)) root = root->type == ExprType::INDEX ? static_cast<IndexExpr *>(root)->base : static_cast<GetExpr *>(root)->object;
		  if (tg->type != ExprType::VAR && root && root->type == ExprType::VAR) { VarInfo *rv0 = find(static_cast<VarExpr *>(root)->name); if (rv0 && rv0->constRef) unsup("store through a const reference", a->line, a->col); } }
		if (tg->type == ExprType::VAR && !(a->op != TokenType::ASSIGN && tg->sty && kindOf(tg->sty) == K::O)) {
			out += I + varAssignExpr(a) + ";\n";
			return;
		}
		if (a->op != TokenType::ASSIGN && tg->sty && kindOf(tg->sty) == K::O) {
			const char *nm = nullptr;
			switch (a->op) {
			case TokenType::PLUS_EQ: nm = "__plus_eq__"; break;
			case TokenType::MINUS_EQ: nm = "__minus_eq__"; break;
			case TokenType::STAR_EQ: nm = "__times_eq__"; break;
			case TokenType::DIV_EQ: nm = "__divide_eq__"; break;
			case TokenType::FLOOR_DIV_EQ: nm = "__int_divide_eq__"; break;
			case TokenType::MOD_EQ: nm = "__modulo_eq__"; break;
			case TokenType::POW_EQ: nm = "__power_eq__"; break;
			case TokenType::BITWISE_AND_EQ: case TokenType::BITWISE_OR_EQ: case TokenType::BITWISE_XOR_EQ: case TokenType::BITWISE_SHL_EQ: case TokenType::BITWISE_SHR_EQ: nm = ""; break; // the VM never calls an in-place hook for these (`__and_equals__` is a plain name): `a &&= b` is `a = a && b`
			default: break;
			}
			if (!nm) unsup("compound assignment on an object", a->line, a->col);
			FnInfo *fi = *nm ? dunderOn(tg->sty, nm) : nullptr;
			if (!fi) {
				// LT1: no in-place method: `b += k` is `b = b + k` (the VM rebinds the variable to what __plus__ returns, probed)
				const char *bn = a->op == TokenType::PLUS_EQ ? "__plus__" : a->op == TokenType::MINUS_EQ ? "__minus__" : a->op == TokenType::STAR_EQ ? "__times__" : a->op == TokenType::DIV_EQ ? "__divide__" : a->op == TokenType::FLOOR_DIV_EQ ? "__int_divide__" : a->op == TokenType::MOD_EQ ? "__modulo__" : a->op == TokenType::POW_EQ ? "__power__" : a->op == TokenType::BITWISE_AND_EQ ? "__bit_and__" : a->op == TokenType::BITWISE_OR_EQ ? "__bit_or__" : a->op == TokenType::BITWISE_XOR_EQ ? "__bit_xor__" : a->op == TokenType::BITWISE_SHL_EQ ? "__bit_shl__" : "__bit_shr__";
				FnInfo *bf = dunderOn(tg->sty, bn);
				VarInfo *bv = tg->type == ExprType::VAR ? find(static_cast<VarExpr *>(tg)->name) : nullptr;
				if (!bf || !bv || bv->boxed || bv->isAlias || bv->eref || bv->viaRef || bv->constRef || isConstName(static_cast<VarExpr *>(tg)->name) || tg->sty->k != TK::Class || bf->ret != K::O || !bf->retTy || bf->retTy->k != TK::Class || bf->retTy->name != tg->sty->name || bf->wide)
					unsup("compound assignment on an object whose class has no " + std::string(nm), a->line, a->col);
				Em call = bindCall(*bf, {a->value}, a->line, a->col, bv->cpp, bf->cpp, bf->ret);
				out += I + bv->cpp + " = " + call.c + ";\n";
				return;
			}
			if (!simpleObj(tg)) unsup("compound assignment through a computed object", a->line, a->col);
			Em call = bindCall(*fi, {a->value}, a->line, a->col, objRef(tg), fi->cpp, fi->ret);
			out += I + dropOf(call) + ";\n";
			return;
		}
		// the store runs through a name that holds the object g reads from
		auto throughHeld = [&](GetExpr *g, bool calm) {
			Expr *const obj = g->object;
			const std::string t = tmp("target");
			VarInfo v;
			v.cpp = t; v.k = K::O; v.ty = obj->sty;
			VarExpr held("\x01" + t);
			held.sty = obj->sty; held.line = obj->line; held.col = obj->col;
			Expr *const h = constHolder(obj); // (through self: the method tests ys_cs where it writes)
			out += I + "{\n" + I + "    " + (calm && !tempRoot(obj) && !h ? "auto &&" : "const auto ") + t + " = " + (h ? ctagHeld(obj, objRef(obj)) : objRef(obj)) + ";\n";
			scopes.back()[held.name] = v;
			struct Back { GetExpr *g; Expr *obj; std::map<std::string, VarInfo> &sc; const std::string &n; ~Back() { g->object = obj; sc.erase(n); } } back{g, obj, scopes.back(), held.name};
			g->object = &held;
			assign(a, out, d + 1);
			out += I + "}\n";
		};
		if (tg->type == ExprType::GET) {
			auto *g = static_cast<GetExpr *>(tg);
			StaticRef sr;
			if (staticRefOf(g, sr)) {
				if (isList(kindOf(sr.decl->sty)) || kindOf(sr.decl->sty) == K::G || kindOf(sr.decl->sty) == K::D) unsup("assignment to a static list or dict field", a->line, a->col);
				// the VM creates or updates the own slot of the run-time class (`obj`) or of the named class; through an instance it makes an instance attribute: not emitted
				if (sr.decl->isConst) unsup("assignment to a constant static field", a->line, a->col);
				if (sr.mode == 2) { // ruling 6: written through an instance, the field of the class that declares it
					for (CInfo *x : sr.cls->mro) for (LetStmt *l : allFields(*x)) if (l->name == "self." + g->name) unsup("static field and instance field of one name", a->line, a->col);
					K fk2 = kindOf(sr.decl->sty);
					if (fk2 != kindOf(tg->sty) || !simpleObj(g->object)) unsup("static field assigned through a computed object or at another type", a->line, a->col);
					if (fk2 == K::S && !(a->op == TokenType::ASSIGN && a->value->type == ExprType::STRING)) unsup("static string field written through an instance other than by a literal", a->line, a->col);
					std::string ob = guardObj(g->object, 's', g->name, a->line, a->col);
					Sink sk2{"ys::S_FIELD", dn(sr.cls->name) + "." + g->name, a->line, a->col};
					if (a->op == TokenType::ASSIGN) out += I + ob + "->ys_sthr_" + g->name + "(" + convE(a->value, fk2, sk2, tg->sty) + ");\n";
					else {
						Em cur2{ob + "->ys_sget_" + g->name + "()", fk2, false, tg->sty};
						Em res = compound(a, cur2);
						out += I + ob + "->ys_sthr_" + g->name + "(" + conv(res, fk2, sk2, a->line, a->col) + ");\n";
					}
					return;
				}
				if (sr.mode == 0 && (!cur || !cur->cls)) unsup("obj.field outside a method", a->line, a->col);
				K fk = kindOf(sr.decl->sty);
				if (fk != kindOf(tg->sty)) unsup("static field assigned at another type", a->line, a->col);
				std::string rd = sr.mode == 0 ? "this->ys_sget_" + g->name + "()" : "sget_" + sr.cls->name + "_" + g->name + "()";
				std::string wr = sr.mode == 0 ? "this->ys_sset_" + g->name : "sset_" + sr.cls->name + "_" + g->name;
				// the VM names the class that is written: the run-time class for `obj`, the named class for `Class.f`
				Sink sk{"ys::S_FIELD", sr.mode == 0 ? "(std::string(this->ys_cname()) + " + quote("." + g->name) + ").c_str()" : dn(sr.cls->name) + "." + g->name, a->line, a->col};
				sk.raw = sr.mode == 0;
				if (a->op == TokenType::ASSIGN && fk == K::S && a->value->type != ExprType::STRING) unsup("assignment of a non-literal string to a static field (is it the program's constant or a new string?)", a->line, a->col);
				if (a->op == TokenType::ASSIGN) out += I + wr + "(" + convE(a->value, fk, sk, tg->sty) + ");\n";
				else if (fk == K::S && a->op == TokenType::PLUS_EQ) out += I + (sr.mode == 0 ? "this->ys_sapp_" + g->name : "sapp_" + sr.cls->name + "_" + g->name) + "(" + fmtAny(ex(a->value), a->line, a->col) + ");\n";
				else if (fk == K::S) unsup("compound assignment other than += on a static string field", a->line, a->col);
				else {
					Em cur2{rd, fk, false, tg->sty};
					Em res = compound(a, cur2);
					out += I + wr + "(" + conv(res, fk, sk, a->line, a->col) + ");\n";
				}
				return;
			}
			if (g->object->sty && !classOfType(g->object->sty) && libClassType(g->object->sty)) { // D222: a property of a library object (the kit's `properties`): the VM's instance field, stored through the bridge
				bool ro = false;
				TypeP pt = strictLibField(g->object->sty->name, g->name, &ro);
				if (!pt || ro) unsup("assignment to this attribute", a->line, a->col);
				if (!simpleObj(g->object)) unsup("field assignment through a computed object", a->line, a->col);
				K fk = kindOf(tg->sty);
				Em recv = ex(g->object);
				Em nv;
				if (a->op == TokenType::ASSIGN) nv = ex(a->value);
				else {
					if (!(fk == K::I || fk == K::F || fk == K::S)) unsup("compound assignment to a library property of this type", a->line, a->col); // the type of an `any` property is not known here
					nv = compound(a, ex(tg));
				}
				if (!(nv.k == K::I || nv.k == K::F || nv.k == K::B || nv.k == K::S || (nv.k == K::RG && a->op == TokenType::ASSIGN && libClassType(nv.ty)) || (nv.k == K::D && a->op == TokenType::ASSIGN && freshContExpr(a->value)))) unsup("a library property assigned a value of this type", a->line, a->col);
				if (fk == K::F && nv.k != K::F) unsup("an int stored in a float library property (the VM keeps it an int)", a->line, a->col);
				if (nv.k == K::S && a->op == TokenType::ASSIGN) { // the VM stores the very string cell of a variable, an element or a field (a later in-place change shows in the property): only a new string, or a program that changes no string in place, is told apart
					ExprType vt = a->value->type;
					if (!(vt == ExprType::STRING || vt == ExprType::FSTRING || (vt == ExprType::BINARY && static_cast<BinExpr *>(a->value)->op == TokenType::PLUS)) && !strFrozen) unsup("a library property assigned a string that something else holds (the VM shares the string cell)", a->line, a->col);
				}
				out += I + "{ ys::V _o = " + recv.c + "; ys::set_field(_o, " + quote(g->name) + ", " + vOf(nv, a->line, a->col) + ", " + std::to_string(g->line) + ", " + std::to_string(g->col) + "); }\n";
				return;
			}
			if (!g->object->sty || !classOfType(g->object->sty)) unsup("assignment to this attribute", a->line, a->col);
			// `ps[i].v += f(x)`: the VM evaluates the object, holds it, then evaluates the value: the object under a name of its own, and the store through that name
			bool calm = true; // nothing in the value can take the object out of its place: no need to hold it
			visit(a->value, [&](Expr *x) { if (x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL || x->type == ExprType::INC_DEC || x->type == ExprType::LAMBDA || x->type == ExprType::COMPREHENSION || x->type == ExprType::FSTRING || x->res) calm = false; });
			bool elem = false;
			visit(g->object, [&](Expr *x) { if (x->type == ExprType::INDEX) elem = true; });
			const bool canHold = kindOf(g->object->sty) == K::O && g->object->sty->k == TK::Class;
			if (!canHold && !simpleObj(g->object)) unsup("field assignment through a computed object", a->line, a->col);
			if (canHold && (elem || !simpleObj(g->object) || (!calm && g->object->type == ExprType::GET) || objMoves(g->object, effOf({a->value})))) { throughHeld(g, calm); return; }
			K fk = kindOf(tg->sty);
			if (!(fk == K::I || fk == K::F || fk == K::FX || fk == K::B || fk == K::S || fk == K::LI || fk == K::LF || fk == K::LB || fk == K::G || fk == K::O || fk == K::LO || fk == K::P || fk == K::U || fk == K::NM || fk == K::T || fk == K::FN || fk == K::HD || fk == K::D || fk == K::SE || (fk == K::RG && (tg->sty->k == TK::Bytes || libValT(tg->sty) || libClassType(tg->sty) || fileUnionT(tg->sty) || isFxUnion(tg->sty) || isWideUnion(tg->sty) || libList(tg->sty))))) unsup("field of this type", a->line, a->col);
			if (tg->sty->k == TK::Bytes && (a->op != TokenType::ASSIGN || fieldSrc(a->value) || !(freshContExpr(a->value) || deadLocal(a->value, a)))) unsup("a bytes field assigned a bytes that something else holds (the VM shares it) or a part of a const one (the VM keeps the mark)", a->line, a->col);
			if (fk == K::D || fk == K::SE) { // D218: the VM stores the very dict / set (both places see later changes): only one that nothing else holds can be moved into the field
				bool fresh = freshContExpr(a->value) || deadLocal(a->value, a);
				if (a->op != TokenType::ASSIGN || !fresh) unsup(std::string("a ") + (fk == K::D ? "dict" : "set") + " field assigned a " + (fk == K::D ? "dict" : "set") + " that something else holds (the VM shares it)", a->line, a->col);
			}
			bool cellStore = false;
			const bool constStore = a->op == TokenType::ASSIGN && fieldConst(g->object->sty, g->name) && cellField(g->name, tg->sty) && fieldSrc(a->value); // the field takes a value the VM keeps const: the cell carries the bit
			if (a->op == TokenType::ASSIGN && (isList(fk) || fk == K::G || fk == K::LO || fk == K::LX) && (!freshListExpr(a->value) || constStore)) { // the VM stores the very list: both places see later changes
				if (cellField(g->name, tg->sty) && !trackedF(g->object->sty, g->name) && (a->value->type == ExprType::VAR || a->value->type == ExprType::GET || a->value->type == ExprType::METHOD_CALL || a->value->type == ExprType::CALL || a->value->type == ExprType::TERNARY || a->value->type == ExprType::BINARY)) { cellStore = true; if (constTags && srcCont(a->value)) { if (classOfType(g->object->sty) && fieldNeverMutated(classOfType(g->object->sty)->name, g->name)) markDone.insert(a->value); else if (!taggedCont(a->value->sty)) unsup("a const list stored whole into a field that the program writes through (the VM keeps the list const)", a->line, a->col); } } /* a const list stored whole: when nothing writes through that field its const mark cannot show */ // N5 (D202): the field is an FCell: it takes the cell of a shared list
				else unsup("a list field assigned a list that something else holds (the VM shares the list)", a->line, a->col);
			}
			if (a->op == TokenType::ASSIGN && (fk == K::U || fk == K::P) && hasListAlt(a->value->sty) && !freshListExpr(a->value)) // a union field: the VM stores the very list
				unsup("a union field assigned a list that something else holds (the VM shares the list)", a->line, a->col);
			std::string place = guardObj(g->object, a->op == TokenType::ASSIGN ? 's' : 'g', g->name, a->line, a->col) + "->" + FLD(g->name) + (a->op == TokenType::ASSIGN ? std::string() : fsfx(g->name, tg->sty));
			const std::string stored = constTags && a->op != TokenType::ASSIGN ? guardObj(g->object, 's', g->name, a->line, a->col) + "->" + FLD(g->name) + fsfx(g->name, tg->sty) : std::string(); // a compound assignment reads the field, works out the value, then finds the object const (the VM's order)
			if (trackedF(g->object->sty, g->name)) { // a store makes the field exist; a compound assignment reads it first
				std::string go = guardObj(g->object, a->op == TokenType::ASSIGN ? 's' : 'g', g->name, a->line, a->col);
				place = a->op == TokenType::ASSIGN ? "(" + go + "->h_" + FLD(g->name) + " = true, " + go + ")->" + FLD(g->name) : go + "->ys_ck_" + FLD(g->name) + "(" + std::to_string(a->line) + ", " + std::to_string(a->col) + ")->" + FLD(g->name);
			}
			Sink sk{"ys::S_FIELD", g->name, a->line, a->col};
			if (bigT(tg->sty)) { // a bigint field is a ys::Num: a store takes the box, a read is a copy
				if (a->op == TokenType::ASSIGN) out += I + place + " = ys::Num(" + convE(a->value, fk, sk, tg->sty) + ");\n";
				else { Em cur2{"ys::num_I(" + place + ")", K::I, true, tg->sty}; Em res = compound(a, cur2); out += I + (stored.empty() ? place : stored) + " = ys::Num(" + conv(res, fk, sk, a->line, a->col, tg->sty) + ");\n"; }
				return;
			}
			if (cellStore) out += I + place + " = " + handleStore(a->value, constStore) + ";\n";
			else if (a->op == TokenType::ASSIGN) {
				const std::string val = fk == K::O || fk == K::U ? ctagIf(a->value, convE(a->value, fk, sk, tg->sty)) : ctagCont(a->value, convE(a->value, fk, sk, tg->sty));
				out += I + (cellField(g->name, tg->sty) ? place + " = " + val : rebindTo(place, fk, val)) + ";\n"; // (a store into a cell field leaves a held cell alone)
			}
			else if (fk == K::S && a->op == TokenType::PLUS_EQ && laterWrites(tg, a->value) != 1 && !(strChange(tg, {a->value}) & 1)) {
				std::string v = fmtAny(ex(a->value), a->line, a->col);
				if (!stored.empty()) { out += I + "{ std::string _v = " + v + "; " + strAppend(stored, "_v") + "; }\n"; return; }
				out += I + strAppend(place, v) + ";\n";
			}
			else {
				Em cur2{place, fk, false, tg->sty};
				Em res = compound(a, cur2);
				const std::string to = stored.empty() ? place : stored;
				if (cellField(g->name, tg->sty) && to.size() > 4 && to.compare(to.size() - 4, 4, ".r()") == 0) { out += I + to.substr(0, to.size() - 4) + " = " + conv(res, fk, sk, a->line, a->col) + ";\n"; return; } // `l += m` makes a new list: the cell that others share is left alone
				out += I + rebindTo(to, fk, conv(res, fk, sk, a->line, a->col)) + ";\n";
			}
			return;
		}
		if (tg->type == ExprType::INDEX) {
			auto *ix = static_cast<IndexExpr *>(tg);
			if (ix->base->type == ExprType::GET && objMoves(static_cast<GetExpr *>(ix->base)->object, effOf({ix->index, a->value}))) { throughHeld(static_cast<GetExpr *>(ix->base), false); return; }
			if (replacesPlace(ix->base, a->value)) unsup("a store whose value puts another list in the place the store goes to", a->line, a->col); // the VM stores into the list it read first
			std::vector<Expr **> once; // the parts of the target that run code, innermost first: each runs once, before the index and the value
			Expr *ahead = nullptr; // the row the first of them is an index of
			Expr **root = &ix->base;
			while ((*root)->type == ExprType::GET || (*root)->type == ExprType::INDEX) {
				if ((*root)->type == ExprType::INDEX) {
					Expr *&at = static_cast<IndexExpr *>(*root)->index;
					if (runsCode(at) && at->sty && (kindOf(at->sty) == K::I || kindOf(at->sty) == K::S) && !bigT(at->sty)) { once.insert(once.begin(), &at); ahead = static_cast<IndexExpr *>(*root)->base; }
				}
				root = (*root)->type == ExprType::GET ? &static_cast<GetExpr *>(*root)->object : &static_cast<IndexExpr *>(*root)->base;
			}
			if (((*root)->type == ExprType::CALL || (*root)->type == ExprType::METHOD_CALL) && (*root)->sty && kindOf((*root)->sty) == K::O && !mayBeNull(*root)) { once.insert(once.begin(), root); ahead = nullptr; }
			if (!once.empty()) {
				Expr **part = once[0], *call = *part;
				const std::string o = tmp("part");
				Em v0 = ex(call);
				if (v0.big) unsup("a store through an index that can be a BigInt", a->line, a->col);
				out += I + "{\n" + (ahead && raises(ahead) ? I + "    (void)" + ex(ahead).c + ";\n" : "") + I + "    auto " + o + " = " + v0.c + ";\n";
				push();
				const std::string name = "ys_" + o;
				declare(name, v0.k, false, a->line, a->col, call->sty).cpp = o;
				VarExpr v(name);
				v.sty = call->sty; v.line = call->line; v.col = call->col;
				*part = &v;
				try { assign(a, out, d + 1); } catch (...) { *part = call; throw; }
				*part = call;
				pop();
				out += I + "}\n";
				return;
			}
			Em base;
			{ WCtx wsv = wctx; if (constTags) wctx = WCtx{true, "", a->line, a->col, true}; base = ex(ix->base); wctx = wsv; } // D190
			std::string baseRd = base.c; // the read of `l[i] += v` is no write: a const field raises at the store, after the value was worked out
			if (a->op != TokenType::ASSIGN && constTags && fieldHeld(ix->base)) baseRd = ex(ix->base).c;
			auto rowFirst = [&] { // `c[i][j] = v`: an error of the row comes before one of j or v (a row that only reads is read once more; one that runs code is held: withHeld)
				if (raises(ix->base) && !runsCode(ix->base) && (raises(ix->index) || raises(a->value))) out += I + "    (void)" + base.c + ";\n";
			};
			if (ix->index->type == ExprType::RANGE && a->op == TokenType::ASSIGN && (base.k == K::LI || base.k == K::LF || base.k == K::LB) && ix->base->type == ExprType::VAR && loops.empty()) {
				// LT2: `xs[a..b] = ys` / `xs[a...b] = ys` with literal non-negative bounds on a local list of scalars: the elements [a, b) (clamped to the length; an empty or
				// reversed span inserts at a) are replaced by those of ys (probed: negative bounds and a step behave otherwise and stay refused)
				auto *r = static_cast<RangeExpr *>(ix->index);
				VarInfo *lv = find(static_cast<VarExpr *>(ix->base)->name);
				auto lit = [](Expr *x) { return x && x->type == ExprType::NUMBER && !static_cast<NumberExpr *>(x)->isFloat && static_cast<NumberExpr *>(x)->val >= 0 && static_cast<NumberExpr *>(x)->val < 1e12; };
				Em rhs = ex(a->value);
				if (!r->step && r->startInclusive && lit(r->start) && lit(r->end) && rhs.k == base.k && lv && !lv->global && lv->gcnt.empty() && !lv->isAlias && !lv->eref && !lv->refElem && !lv->viaRef && !lv->constRef && !isConstName(static_cast<VarExpr *>(ix->base)->name)) {
					long long S = (long long)static_cast<NumberExpr *>(r->start)->val, E = (long long)static_cast<NumberExpr *>(r->end)->val + (r->endInclusive ? 1 : 0);
					out += I + "ys::splice(" + base.c + ", " + std::to_string(S) + ", " + std::to_string(E) + ", " + rhs.c + ");\n";
					return;
				}
			}
			if (ix->index->type == ExprType::SLICE && a->op == TokenType::ASSIGN && (base.k == K::LI || base.k == K::LF || base.k == K::LB) && ix->base->type == ExprType::VAR && loops.empty()) {
				// N6: `xs[a:b] = ys` on a local list of scalars (the VM: bounds clamped, a negative one counts from the back, the span is replaced by the list or tuple; a step raises ValueError)
				auto *sl = static_cast<SliceExpr *>(ix->index);
				VarInfo *lv = find(static_cast<VarExpr *>(ix->base)->name);
				bool ok = !sl->step && lv && !lv->global && lv->gcnt.empty() && !lv->isAlias && !lv->eref && !lv->refElem && !lv->viaRef && !lv->constRef && !isConstName(static_cast<VarExpr *>(ix->base)->name) && !effectful(a->value) && !(sl->start && effectful(sl->start)) && !(sl->end && effectful(sl->end));
				Em rhs = ok ? ex(a->value) : Em{};
				if (ok && (rhs.k == base.k || (rhs.k == K::T && rhs.ty && !rhs.ty->args.empty() && !rhs.ty->flex))) {
					bool tup = rhs.k == K::T;
					if (tup) for (TypeP ta : rhs.ty->args) if (kindOf(ta) != (base.k == K::LI ? K::I : base.k == K::LF ? K::F : K::B) || bigT(ta)) ok = false;
					Em lo = sl->start ? ex(sl->start) : Em{"0", K::I}, hi = sl->end ? ex(sl->end) : Em{"0", K::I};
					if (ok && lo.k == K::I && hi.k == K::I && !lo.big && !hi.big) {
						out += I + "ys::slice_assign(" + base.c + ", " + (sl->start ? "true" : "false") + ", " + lo.c + ", " + (sl->end ? "true" : "false") + ", " + hi.c + ", " + rhs.c + ");\n";
						return;
					}
				}
			}
			if ((ix->index->type == ExprType::RANGE || ix->index->type == ExprType::SLICE) && !(ix->base->sty && ix->base->sty->k == TK::Bytes)) unsup("slice assignment", a->line, a->col);
			if (base.k == K::O) { // `obj[i] = v` runs __put__(i, v): the object, the index, then the value (probed: docs/strict-mode-log-s11.md)
				const SType *ct = classOfType(ix->base->sty);
				FuncStmt *pf = ct && classes.count(ct->name) ? findDunder(&classes[ct->name], "__put__") : nullptr;
				FuncStmt *af = pf && ct && a->op == TokenType::PLUS_EQ ? findDunder(&classes[ct->name], "__at__") : nullptr;
				if (af && fns.count(pf) && fns.count(af) && !mayBeNull(ix->base) && ix->base->type == ExprType::VAR && pf->params.size() == 2 && af->params.size() == 1 && af->retSty && pf->params[1].sty && cppT(af->retSty) == cppT(pf->params[1].sty)
					&& af->retSty->k == TK::Union && af->retSty->args.size() == 2 && ((af->retSty->args[0]->k == TK::Int && af->retSty->args[1]->k == TK::Str) || (af->retSty->args[0]->k == TK::Str && af->retSty->args[1]->k == TK::Int))) {
					// D229: `g[k] += v` on an object: index, `__at__(k)`, the value, the sum (the VM's own `+` on an `int | str` and an int or str), `__put__(k, sum)`; a sum that leaves 64 bits is a TypeError at the
					// parameter of __put__ (probed), reported at the operator
					TypeP ut = af->retSty;
					Em idx = ex(ix->index);
					if (idx.big || !ix->index->sty) unsup("compound store through __put__ with this index", a->line, a->col);
					const std::string w = std::to_string(a->line) + ", " + std::to_string(a->col);
					const std::string iv = tmp("ix"), cv = tmp("cur"), rv = tmp("rhs"), nv = tmp("sum");
					out += I + "{\n" + I + "    " + cppK(idx.k, idx.ty ? idx.ty : ix->index->sty) + " " + iv + " = " + idx.c + ";\n";
					push();
					declare("ys_cix", idx.k, false, a->line, a->col, idx.ty ? idx.ty : ix->index->sty).cpp = iv;
					VarExpr ixv("ys_cix");
					ixv.line = a->line; ixv.col = a->col; ixv.sty = ix->index->sty;
					FnInfo &afi = fns[af], &pfi = fns[pf];
					Em at = bindCall(afi, {&ixv}, a->line, a->col, objRef(ix->base), afi.cpp, afi.ret);
					out += I + "    " + cppT(ut) + " " + cv + " = " + at.c + ";\n";
					Em r = ex(a->value);
					if (!((r.k == K::I && !r.big) || r.k == K::S)) unsup("compound store through __put__ with this value", a->line, a->col);
					out += I + "    auto " + rv + " = " + r.c + ";\n";
					std::string ty;
					for (TypeP m : ut->args) ty += (ty.empty() ? "" : "|") + std::string(m->k == TK::Int ? "int()" : "string()");
					out += I + "    ys::V " + nv + "_v = ys::binop(" + std::to_string((int)TokenType::PLUS) + ", ys::uv(" + cv + "), " + vOf(Em{rv, r.k, false, r.ty}, a->line, a->col) + ", " + w + ");\n";
					out += I + "    if (ys::V::tag(" + nv + "_v) == 2) ys::raise(\"TypeError\", \"Type mismatch for '" + pf->params[1].name + "': expected " + ty + ", got bigint()\", " + w + ");\n";
					out += I + "    " + cppT(ut) + " " + nv + " = ys::from<" + cppT(ut) + ">(" + nv + "_v);\n";
					declare("ys_cnv", K::U, false, a->line, a->col, ut).cpp = nv;
					VarExpr nvv("ys_cnv");
					nvv.line = a->line; nvv.col = a->col; nvv.sty = ut;
					Em call = bindCall(pfi, {&ixv, &nvv}, a->line, a->col, objRef(ix->base), pfi.cpp, pfi.ret);
					out += I + "    " + dropOf(call) + ";\n" + I + "}\n";
					pop();
					return;
				}
				if (!pf || !fns.count(pf) || a->op != TokenType::ASSIGN || mayBeNull(ix->base)) unsup("store into an element of an object (no __put__, a compound store, or an object that may be None)", a->line, a->col);
				FnInfo &pfi = fns[pf];
				Em call = bindCall(pfi, {ix->index, a->value}, a->line, a->col, objRef(ix->base), pfi.cpp, pfi.ret);
				out += I + dropOf(call) + ";\n";
				return;
			}
			if (base.k == K::D) { // key first, then the old value (compound), then the right-hand side, then the store: probed in docs/strict-mode-log-s7.md
				if (ix->base->type != ExprType::VAR && !(ix->base->type == ExprType::GET && kindOf(ix->base->sty) == K::D && getChainOfVar(ix->base))) { // (a dict field of a variable or `self`: a C++ lvalue)
					std::function<bool(Expr *)> cellChain = [&](Expr *e) { // LT-B5: `d[a][b] = v` of a dict of dicts (any depth): each inner dict is the cell `(*ys::dat(d, a))`
						if (e->type == ExprType::VAR || (e->type == ExprType::GET && getChainOfVar(e))) return e->sty && kindOf(e->sty) == K::D;
						if (e->type != ExprType::INDEX) return false;
						auto *ie = static_cast<IndexExpr *>(e);
						return ie->base->sty && kindOf(ie->base->sty) == K::D && dictCell(ie->base->sty->args[1]) && cellChain(ie->base);
					};
					auto *ib = ix->base->type == ExprType::INDEX ? static_cast<IndexExpr *>(ix->base) : nullptr;
					if (!(ib && ib->base->sty && kindOf(ib->base->sty) == K::D && dictCell(ib->base->sty->args[1]) && cellChain(ib->base))) unsup("store into a dict that is not a variable", a->line, a->col);
				}
				TypeP kt = base.ty->args[0], vt = base.ty->args[1];
				K kk = kindOf(kt), vk = kindOf(vt);
				keyKeepsText(ix->index, {a->value});
				Em idx = ex(ix->index);
				if (keyUnion(kt) && idx.k != K::U && !idx.big) { Sink uk{"ys::S_TYPED", "", a->line, a->col}; idx = Em{conv(idx, K::U, uk, a->line, a->col, kt), K::U, false, kt}; } // 8L
				if (idx.k != kk || (idx.big && !safeInt(ix->index))) unsup("dict key of this kind", a->line, a->col);
				Sink ksk{"ys::S_TYPED", "", ix->line, ix->col};
				Sink vsk{kk == K::S ? "ys::S_DVALS" : "ys::S_DVALI", "", a->line, a->col};
				std::string key = tmp(), val = tmp();
				if (objKey(kt) && (dictCell(vt) || bigT(vt))) unsup("dict keyed by objects with this value type", a->line, a->col);
				// nothing in the statement runs code of the program: the key can be read where it is, and the slot found for the old value takes the new one
				const bool plainSlot = (kt->k == TK::Str || kt->k == TK::Int) && !bigT(kt) && (vk == K::I || vk == K::F || vk == K::B || vk == K::S) && !dictCell(vt) && !bigT(vt) && !(isOrdered(ix->base->sty)) && quietText(ix->base) && quietText(ix->index) && quietText(a->value);
				const bool oneCh = kk == K::S && cppKey(kt) == "std::string" && isOneStrAt(idx.c);
				if (plainSlot && (!chDictVar(ix->base) || oneCh)) {
					const std::string slot = tmp("slot"), at = I + "    ";
					out += I + "{\n" + at + (oneCh ? "char " + key + " = ys::str_ch(" + idx.c.substr(sizeof "ys::str_at1(" - 1) : (kk == K::S ? "const auto &" : cppKey(kt) + " ") + key + " = " + conv(idx, kk, ksk, ix->line, ix->col, kt)) + ";\n";
					if (a->op != TokenType::ASSIGN) {
						out += at + "auto &" + slot + " = ys::dat(" + base.c + ", " + (oneCh ? "std::string(1, " + key + ")" : key) + ", " + std::to_string(a->line) + ", " + std::to_string(a->col) + ");\n";
						if (vk == K::S && a->op == TokenType::PLUS_EQ) out += at + strAppend(slot, fmtAny(ex(a->value), a->line, a->col)) + ";\n";
						else {
							out += at + "const " + cppT(vt) + " " + val + "_c = " + slot + ";\n"; // (the variable of the old value: a compound of ints reads it more than once)
							Em res = compound(a, Em{val + "_c", vk, false, vt});
							out += at + slot + " = " + conv(res, vk, vsk, a->line, a->col, vt) + ";\n";
						}
						out += I + "}\n";
						return;
					}
					MethodCallExpr *get = nullptr;
					int gets = 0;
					visit(a->value, [&](Expr *x) {
						auto *m = x->type == ExprType::METHOD_CALL ? static_cast<MethodCallExpr *>(x) : nullptr;
						if (m && m->method == "get" && m->args.size() == 2 && sameRead(m->object, ix->base) && sameRead(m->args[0], ix->index)) { get = m; gets++; }
					});
					const std::string put = oneCh ? "ys::dput_ch(" : "ys::dset(";
					if (gets == 1) {
						struct Reset { const Expr *&p; bool &made; ~Reset() { p = nullptr; made = false; } } reset{slotGet, slotMade};
						slotGet = get;
						slotName = slot;
						auto *sum = a->value->type == ExprType::BINARY ? static_cast<BinExpr *>(a->value) : nullptr;
						auto small = [](Expr *x) { return x->type == ExprType::NUMBER && !static_cast<NumberExpr *>(x)->isFloat && std::fabs(static_cast<NumberExpr *>(x)->val) < 2147483648.0; };
						if (vk == K::I && !oneCh == !chDictVar(ix->base) && sum && (sum->op == TokenType::PLUS || sum->op == TokenType::MINUS) && sum->left == get && small(sum->right) && small(get->args[1])) { // a counter: the sum of a new entry cannot overflow, so the entry can be made first
							slotMade = true;
							out += at + "auto &" + slot + " = ys::dmake(" + base.c + ", " + key + ", " + convE(get->args[1], vk, vsk, vt) + ");\n";
							out += at + slot + " = " + convE(a->value, vk, vsk, vt) + ";\n" + I + "}\n";
							return;
						}
						out += at + "auto *" + slot + " = ys::dfind(" + base.c + ", " + key + ");\n";
						if (vk == K::S && sum && sum->op == TokenType::PLUS && sum->left == get) { // `d[k] = d.get(k, "") + x`: x goes behind the text that is there
							out += at + "if (" + slot + ") " + strAppend("(*" + slot + ")", fmtAny(ex(sum->right), a->line, a->col)) + ";\n";
							out += at + "else " + put + base.c + ", " + key + ", " + convE(a->value, vk, vsk, vt) + ");\n" + I + "}\n";
							return;
						}
						out += at + cppT(vt) + " " + val + " = " + convE(a->value, vk, vsk, vt) + ";\n";
						out += at + "if (" + slot + ") *" + slot + " = std::move(" + val + ");\n";
						out += at + "else " + put + base.c + ", " + key + ", std::move(" + val + "));\n" + I + "}\n";
						return;
					}
					out += at + cppT(vt) + " " + val + " = " + convE(a->value, vk, vsk, vt) + ";\n";
					out += at + put + base.c + ", " + key + ", std::move(" + val + "));\n" + I + "}\n";
					return;
				}
				if (kk == K::S && cppKey(kt) == "std::string" && a->op == TokenType::ASSIGN && (vk == K::I || vk == K::F || vk == K::B) && !dictCell(vt) && !bigT(vt) && isOneStrAt(idx.c)) { // sp14: `d[s[i]] = v`: the key is one byte, found or made without a temporary string
					out += I + "{\n" + I + "    char " + key + " = ys::str_ch(" + idx.c.substr(sizeof "ys::str_at1(" - 1) + ";\n";
					out += I + "    " + cppT(vt) + " " + val + " = " + convE(a->value, vk, vsk, vt) + ";\n";
					out += I + "    ys::dput_ch(" + base.c + ", " + key + ", std::move(" + val + "));\n" + I + "}\n";
					return;
				}
				if (chDictVar(ix->base)) { // a ys::ChDict whose key is `s[i]` in another shape (a character of a list element, of a call): still one character (chDictLocals)
					std::string ks = tmp();
					out += I + "{\n" + I + "    std::string " + ks + " = " + conv(idx, kk, ksk, ix->line, ix->col, kt) + ";\n";
					out += I + "    " + cppT(vt) + " " + val + " = " + convE(a->value, vk, vsk, vt) + ";\n";
					out += I + "    ys::dput_ch(" + base.c + ", " + ks + "[0], std::move(" + val + "));\n" + I + "}\n";
					return;
				}
				out += I + "{\n" + I + "    " + cppKey(kt) + " " + key + " = " + conv(idx, kk, ksk, ix->line, ix->col, kt) + ";\n";
				if (dictCell(vt)) {
					if (a->op == TokenType::ASSIGN && cellShape(a->value, false)) { // generics v5.1: `d[k] = first(xs)`: the dict holds the very list
						out += I + "    ys::Cp<" + cppT(vt) + "> " + val + " = " + handle(a->value, vt) + ";\n";
					} else if (a->op == TokenType::ASSIGN && a->value->type == ExprType::VAR && vt->k == TK::List) { // D218: the variable's own cell (it is boxed: computeBoxed), as in a dict literal: the dict holds the very list
						out += I + "    ys::Cp<" + cppT(vt) + "> " + val + " = " + handle(a->value, vt) + ";\n";
					} else {
					if (a->op != TokenType::ASSIGN || !(a->value->type == ExprType::LIST || a->value->type == ExprType::DICT || a->value->type == ExprType::COMPREHENSION)) unsup("store into a dict of lists or dicts that is not a fresh list or dict (the VM shares it)", a->line, a->col);
					out += I + "    ys::Cp<" + cppT(vt) + "> " + val + " = ys::mkc<" + cppT(vt) + ">(" + convE(a->value, vk, vsk, vt) + ");\n";
					}
				} else if (a->op == TokenType::ASSIGN) {
					out += I + "    " + cppT(vt) + " " + val + " = " + ((vk == K::O || vk == K::U) ? ctagIf(a->value, convE(a->value, vk, vsk, vt)) : convE(a->value, vk, vsk, vt)) + ";\n";
				} else {
					bool userCall = false;
					visit(a->value, [&](Expr *x) { if ((x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL) && (!x->res || (x->res->kind != Resolved::Builtin && x->res->kind != Resolved::BuiltinMethod))) userCall = true; });
					if (userCall) unsup("compound store into a dict element with a user call on the right", a->line, a->col);
					out += I + "    " + cppT(vt) + " " + val + "_c = ys::dat(" + base.c + ", " + key + ", " + std::to_string(a->line) + ", " + std::to_string(a->col) + ");\n";
					Em cur2{bigT(vt) ? "ys::num_I(" + val + "_c)" : val + "_c", vk, bigT(vt), vt};
					Em res = compound(a, cur2);
					out += I + "    " + cppT(vt) + " " + val + " = " + conv(res, vk, vsk, a->line, a->col, vt) + ";\n";
				}
				out += I + "    " + base.c + "[std::move(" + key + ")] = std::move(" + val + ");\n" + I + "}\n";
				return;
			}
			if (base.k == K::LO) {
				if (a->op != TokenType::ASSIGN) unsup("compound assignment on an object element", a->line, a->col);
				Em idx = ixNative(ex(ix->index));
				if (idx.k != K::I) unsup("index of this type", a->line, a->col);
				Sink sk{"ys::S_ELEM", "", a->line, a->col};
				// the index and the value first, then the store looks the slot up: the value may change the list (a held C++ reference would dangle)
				std::string iv = tmp(), vv = tmp();
				out += I + "{\n";
				rowFirst();
				out += I + "    auto " + iv + " = " + idx.c + ";\n";
				out += I + "    auto " + vv + " = " + convO(a->value, sk) + ";\n";
				out += I + "    ys::at_w(" + base.c + ", " + iv + ", " + std::to_string(a->line) + ", " + std::to_string(a->col) + ") = std::move(" + vv + ");\n" + I + "}\n";
				return;
			}
			if (base.k == K::G) {
				TypeP et = base.ty->args[0];
				Em idx = ixNative(ex(ix->index));
				if (idx.k != K::I) unsup("index of this type", a->line, a->col);
				std::string where = std::to_string(a->line) + ", " + std::to_string(a->col); // the VM reports the position of the assignment operator
				out += I + "{\n";
				rowFirst();
				// the VM: index, then (compound) the old value, then the value, then the store checks the slot again. No C++ reference is held
				// across the value: it may change the list (append, clear) and the slot would dangle
				std::string iv = tmp();
				out += I + "    auto " + iv + " = " + idx.c + ";\n";
				if (a->op == TokenType::ASSIGN) {
					std::string vv = tmp();
					out += I + "    auto " + vv + " = " + handle(a->value, et) + ";\n";
					out += I + "    ys::at_w(" + base.c + ", " + iv + ", " + where + ") = std::move(" + vv + ");\n";
				} else {
					std::string cv = tmp();
					out += I + "    " + cppT(et) + " " + cv + " = ys::dr(ys::at(" + base.c + ", " + iv + ", " + where + "));\n";
					const bool big = bigT(et); // a bigint element
					Em cur2{big ? "ys::num_I(" + cv + ")" : cv, kindOf(et), big, et};
					Em res = compound(a, cur2);
					if (res.k != cur2.k) unsup("compound assignment result", a->line, a->col);
					out += I + "    ys::at_w(" + base.c + ", " + iv + ", " + where + ") = ys::mkc<" + cppT(et) + ">(" + (big ? "ys::Num(" + res.c + ")" : res.c) + ");\n";
				}
				out += I + "}\n";
				return;
			}
			// S25: `s[i] = "c"` of a string variable (the VM replaces one byte, after the index and the value; the value must be one byte long)
			if (base.k == K::S && a->op == TokenType::ASSIGN && ix->base->type == ExprType::VAR && !isConstName(static_cast<VarExpr *>(ix->base)->name)) {
				if (rebinds(effOf({ix->index, a->value}), ix->base, false, true)) unsup("a character stored in a string that a call in the same statement replaces (the VM stores it in the old string)", a->line, a->col);
				Em idx = ex(ix->index);
				if (idx.k != K::I || (idx.big && !safeInt(ix->index))) unsup("index of this type", a->line, a->col);
				Sink sk{"ys::S_INDEX", "", a->line, a->col};
				std::string iv = tmp(), vv = tmp();
				out += I + "{\n" + I + "    long long " + iv + " = " + conv(idx, K::I, sk, a->line, a->col) + ";\n";
				out += I + "    std::string " + vv + " = " + convE(a->value, K::S, sk) + ";\n";
				out += I + "    ys::str_set(" + base.c + ", " + iv + ", " + vv + ", " + std::to_string(ix->line) + ", " + std::to_string(ix->col) + ");\n" + I + "}\n";
				return;
			}
			// S25: `t[i] = v` of a tuple: the VM evaluates the index and the value, then raises
			if ((base.k == K::T || base.k == K::TL) && a->op == TokenType::ASSIGN) {
				Em idx = ex(ix->index), val = ex(a->value);
				auto drop = [](const Em &e) { return e.big ? "ys::drop(" + e.c + ")" : "(void)(" + e.c + ")"; };
				out += I + drop(idx) + ";\n" + I + drop(val) + ";\n";
				out += I + "ys::raise(\"MutationError\", \"Tuple object does not support item assignment\", " + std::to_string(a->line) + ", " + std::to_string(a->col) + ");\n";
				return;
			}
			if (ix->base->sty && ix->base->sty->k == TK::Bytes) { // a store into a bytes: the VM's own checks and errors (ys::bytes_store), index and slice (step 1)
				if (!isPlace(ix->base)) unsup("store into a bytes that is not a variable or field", a->line, a->col);
				std::string where2 = std::to_string(a->line) + ", " + std::to_string(a->col);
				std::string bv = "(" + base.c + ").v";
				if (ix->index->type == ExprType::SLICE) {
					if (a->op != TokenType::ASSIGN) unsup("compound store into a slice of a bytes", a->line, a->col);
					auto *sl = static_cast<SliceExpr *>(ix->index);
					Expr *parts[3] = {sl->start, sl->end, sl->step};
					std::string args, binds;
					for (int i = 0; i < 3; i++) {
						std::string nm = tmp();
						if (!parts[i]) { binds += I + "    ys::V " + nm + " = ys::V::none();\n"; args += ", " + nm; continue; }
						Em v = ex(parts[i]);
						if (v.k != K::I) unsup("slice bound of this type", a->line, a->col);
						binds += I + "    ys::V " + nm + " = " + vOf(v, a->line, a->col) + ";\n";
						args += ", " + nm;
					}
					Em val = ex(a->value);
					if (val.k != K::RG && !isList(val.k) && val.k != K::LX) unsup("slice store of this type into a bytes", a->line, a->col);
					out += I + "{\n" + binds + I + "    ys::V sv_ = " + vOf(val, a->line, a->col) + ";\n" + I + "    ys::bytes_slice_store(" + bv + args + ", sv_, " + where2 + ");\n" + I + "}\n";
					return;
				}
				if (ix->index->type == ExprType::RANGE) unsup("a range as the index of bytes", a->line, a->col);
				Em idx = ixNative(ex(ix->index));
				if (idx.k != K::I || idx.big) unsup("index of this type", a->line, a->col);
				std::string iv = tmp(), vv = tmp();
				{ // plain C++ on the object's vector: the index, then the value, then the store checks both (the VM's own errors come from ys::bput's slow path)
					Em val = a->op == TokenType::ASSIGN ? ex(a->value) : Em{};
					const bool u8 = val.k == K::FX && val.ty && cppT(val.ty) == "uint8_t";
					if (a->op != TokenType::ASSIGN || u8 || (val.k == K::I && !val.big)) {
						out += I + "{\n" + I + "    int64_t " + iv + " = " + idx.c + ";\n";
						if (a->op == TokenType::ASSIGN) out += I + "    int64_t " + vv + " = (int64_t)(" + val.c + ");\n";
						else {
							Em cur2{"ys::at(" + base.c + ", " + iv + ", " + where2 + ")", K::FX, false, ix->sty};
							Em res = compound(a, cur2);
							if (res.k != K::FX || !res.ty || cppT(res.ty) != "uint8_t") unsup("compound store into a bytes", a->line, a->col);
							out += I + "    int64_t " + vv + " = (int64_t)(" + res.c + ");\n";
						}
						out += I + "    ys::bput(" + base.c + ", " + iv + ", " + vv + ", " + where2 + ");\n" + I + "}\n";
						return;
					}
				}
				out += I + "{\n" + I + "    ys::V " + iv + " = " + vOf(idx, a->line, a->col) + ";\n";
				if (a->op == TokenType::ASSIGN) {
					Em val = ex(a->value);
					if (val.k != K::I && val.k != K::FX) unsup("value of this type stored into a bytes", a->line, a->col);
					out += I + "    ys::V " + vv + " = " + vOf(val, a->line, a->col) + ";\n";
				} else {
					Em cur2 = fromV("ys::vm_index(" + base.c + ", " + iv + ", " + where2 + ")", ix->sty, a->line, a->col);
					Em res = compound(a, cur2);
					if (res.k != K::FX) unsup("compound store into a bytes", a->line, a->col);
					out += I + "    ys::V " + vv + " = " + vOf(res, a->line, a->col) + ";\n";
				}
				out += I + "    ys::bytes_store(" + bv + ", " + iv + ", " + vv + ", " + where2 + ");\n" + I + "}\n";
				return;
			}
			if (base.k == K::LX) {
				TypeP et = base.ty->args[0];
				std::string T = cppT(et);
				Sink sk{"ys::S_ELEM", "", a->line, a->col};
				Em idx = ixNative(ex(ix->index));
				if (idx.k != K::I || idx.big) unsup("index of this type", a->line, a->col);
				std::string ref = tmp(), where2 = std::to_string(a->line) + ", " + std::to_string(a->col); // the VM reports the position of the assignment operator
				out += I + "{\n";
				rowFirst();
				if (a->op == TokenType::ASSIGN) { // the VM evaluates the index and the value (which can raise) before the store checks the index
					std::string iv = tmp(), vv = tmp();
					out += I + "    long long " + iv + " = " + idx.c + ";\n" + I + "    " + T + " " + vv + " = " + convE(a->value, K::FX, sk, et) + ";\n";
					out += I + "    " + atW(base.c, iv, where2, ix) + " = " + vv + ";\n";
				} else {
					std::string iv = tmp(); // old value by copy, the store looks the slot up again after the value was evaluated
					out += I + "    long long " + iv + " = " + idx.c + ";\n";
					out += I + "    " + T + " " + ref + " = " + atR(baseRd, iv, where2, ix, false) + ";\n";
					Em cur2{"((" + T + ")(" + ref + "))", K::FX, false, et};
					Em res = compound(a, cur2);
					out += I + "    " + atW(base.c, iv, where2, ix) + " = " + conv(res, K::FX, sk, a->line, a->col, et) + ";\n";
				}
				out += I + "}\n";
				return;
			}
			if (base.k == K::M) { // `m[i] = row` (D191): the row is copied in (the index, then the value, then the store looks the slot up)
				if (a->op != TokenType::ASSIGN) unsup("compound assignment on a row of a matrix", a->line, a->col);
				Em idx = ex(ix->index);
				if (idx.k != K::I) unsup("index of this type", a->line, a->col);
				TypeP rt = base.ty->args[0];
				std::string iv = tmp(), vv = tmp(), where = std::to_string(a->line) + ", " + std::to_string(a->col);
				out += I + "{\n";
				rowFirst();
				out += I + "    auto " + iv + " = " + idx.c + ";\n";
				out += I + "    " + cppT(rt) + " " + vv + " = " + ex(a->value).c + ";\n";
				out += I + "    ys::at_w(" + base.c + ", " + iv + ", " + where + ") = " + vv + ";\n" + I + "}\n";
				return;
			}
			if (!isList(base.k)) unsup("element assignment on this type", a->line, a->col);
			K ek = elemOf(base.k);
			Sink sk{"ys::S_ELEM", "", a->line, a->col};
			std::string ref = tmp();
			Em idx = ixNative(ex(ix->index));
			if (idx.k != K::I) unsup("index of this type", a->line, a->col);
			std::string where = std::to_string(a->line) + ", " + std::to_string(a->col); // the VM reports the position of the assignment operator
			out += I + "{\n";
			// `c[i][j] = v`, `c[i][j] += v`: the VM fetches the row c[i] before it evaluates j and v, so an index error of the row comes first
			if (ix->base->type == ExprType::INDEX && quietRow(ix->base) && !verFast.count(ix->base)) out += I + "    (void)" + base.c + ";\n";
			else rowFirst();
			// the VM reads the target before it evaluates the right-hand side only for compound assignment; the index first. The value may change
			// the list (append, clear), so no C++ reference into it is held across the value: the old value is copied, the store looks the slot up again
			std::string iv = tmp();
			out += I + "    auto " + iv + " = " + idx.c + ";\n";
			if (a->op == TokenType::ASSIGN) {
				std::string vv = tmp();
				const Em val = ex(a->value);
				if (ek == K::I && val.k == K::I && val.big) { // both the index and the value can be wrong: the VM names the index then
					out += I + "    const ys::I " + vv + " = " + val.c + ";\n" + I + "    if (__builtin_expect(" + vv + ".b != nullptr, 0)) ys::raise_put(" + base.c + ", " + iv + ", " + vv + ".b, " + where + ", " + where + ");\n";
					vv += ".v";
				} else out += I + "    auto " + vv + " = " + conv(val, ek, sk, a->value->line, a->value->col) + ";\n";
				out += I + "    " + atW(base.c, iv, where, ix) + " = " + vv + ";\n";
			} else {
				out += I + "    auto " + ref + " = " + atR(baseRd, iv, where, ix, idx.big) + ";\n";
				Em cur2{ek == K::B ? "(bool)" + ref : ref, ek, false};
				Em res = compound(a, cur2);
				out += I + "    " + atW(base.c, iv, where, ix) + " = " + conv(res, ek, sk, a->line, a->col) + ";\n";
			}
			out += I + "}\n";
			return;
		}
		unsup("assignment target", a->line, a->col);
	}

	// `cur op= value` as the value of `cur op value`
bool Emitter::sameRead(Expr *a, Expr *b) {
	if (!a || !b || a->type != b->type) return false;
	switch (a->type) {
	case ExprType::VAR: return static_cast<VarExpr *>(a)->name == static_cast<VarExpr *>(b)->name;
	case ExprType::STRING: return static_cast<StringExpr *>(a)->val == static_cast<StringExpr *>(b)->val;
	case ExprType::NUMBER: { auto *x = static_cast<NumberExpr *>(a), *y = static_cast<NumberExpr *>(b); return !x->isFloat && !y->isFloat && x->val == y->val && std::fabs(x->val) < 9007199254740992.0; }
	case ExprType::GET: return static_cast<GetExpr *>(a)->name == static_cast<GetExpr *>(b)->name && sameRead(static_cast<GetExpr *>(a)->object, static_cast<GetExpr *>(b)->object);
	case ExprType::INDEX: return sameRead(static_cast<IndexExpr *>(a)->base, static_cast<IndexExpr *>(b)->base) && sameRead(static_cast<IndexExpr *>(a)->index, static_cast<IndexExpr *>(b)->index);
	default: return false;
	}
}

Em Emitter::compound(AssignStmt *a, const Em &cur2) {
		TokenType op;
		switch (a->op) {
		case TokenType::PLUS_EQ: op = TokenType::PLUS; break;
		case TokenType::MINUS_EQ: op = TokenType::MINUS; break;
		case TokenType::STAR_EQ: op = TokenType::STAR; break;
		case TokenType::DIV_EQ: op = TokenType::SLASH; break;
		case TokenType::FLOOR_DIV_EQ: op = TokenType::FLOOR_DIV; break;
		case TokenType::MOD_EQ: op = TokenType::MOD; break;
		case TokenType::POW_EQ: op = TokenType::POW; break;
		case TokenType::AND_EQ: op = TokenType::AND; break; // LT7: `ok &= v` is `ok and v` (the right side stays inside the short circuit)
		case TokenType::OR_EQ: op = TokenType::OR; break;
		case TokenType::BITWISE_AND_EQ: op = TokenType::BITWISE_AND; break;
		case TokenType::BITWISE_OR_EQ: op = TokenType::BITWISE_OR; break;
		case TokenType::BITWISE_XOR_EQ: op = TokenType::BITWISE_XOR; break;
		case TokenType::BITWISE_SHL_EQ: op = TokenType::BITWISE_SHL; break;
		case TokenType::BITWISE_SHR_EQ: op = TokenType::BITWISE_SHR; break;
		default: unsup("compound assignment operator", a->line, a->col);
		}
		Em rhs = ex(a->value);
		if ((op == TokenType::AND || op == TokenType::OR) && cur2.k == K::B && rhs.k == K::B) return Em{"(" + cur2.c + (op == TokenType::AND ? " && " : " || ") + rhs.c + ")", K::B};
		if ((op == TokenType::AND || op == TokenType::OR) && cur2.k == K::SE && rhs.k == K::SE && cur2.ty && rhs.ty && cppT(cur2.ty) == cppT(rhs.ty)) // N1 (D196): `s |= t` / `s &= t` on sets
			return Em{std::string(op == TokenType::OR ? "ys::set_union(" : "ys::set_inter(") + cur2.c + ", " + rhs.c + ")", K::SE, false, cur2.ty};
		if (op == TokenType::AND || op == TokenType::OR) unsup("`and=` / `or=` on this type", a->line, a->col);
		// D226: `s += x % 3`: the value lies in [0, 2] whatever x is, even when x (a product that left 64 bits) is a bigint on the way, so it is read as a plain int64
		// (the generic path of the operand stays for that case); the sum is then the range analysis's business like any other
		Em rhsPlain = rhs;
		if (proofsOn && cur2.k == K::I && rhs.k == K::I && !cur2.big && rhs.big && rhs.ft && rhs.ftc == rhs.c && rhs.ft->op == '%' && !rhs.ft->b->op && litVal(rhs.ft->b->leaf) >= 1 && a->target->type == ExprType::VAR && rf.safe.count(a)) {
			const std::string w = std::to_string(a->line) + ", " + std::to_string(a->col);
			rhsPlain = Em{ftUse({&rhs}, [](const std::vector<std::string> &f) { return f[0]; }, [&](const std::vector<std::string> &g) { return "ys::to_int(" + g[0] + ", ys::S_TYPED, \"\", " + w + ")"; }), K::I};
		}
		if (rhsPlain.c != rhs.c) rhs = std::move(rhsPlain);
		if (proofsOn && cur2.k == K::I && rhs.k == K::I && !cur2.big && !rhs.big && (a->target->type == ExprType::VAR || verCalc.count(a))) { // 3b: proven not to overflow / non-negative operands
			bool arith = op == TokenType::PLUS || op == TokenType::MINUS || op == TokenType::STAR;
			bool divs = op == TokenType::MOD || op == TokenType::FLOOR_DIV;
			bool calls = false;
			visit(a->value, [&](Expr *y) { if (y->type == ExprType::CALL || y->type == ExprType::METHOD_CALL) calls = true; });
			if ((!calls || !otherCalls(a->value, true)) && ((arith && factSafe(a)) || (divs && factNonneg(a))))
				return Em{"(" + cur2.c + (op == TokenType::PLUS ? " + " : op == TokenType::MINUS ? " - " : op == TokenType::STAR ? " * " : op == TokenType::MOD ? " % " : " / ") + rhs.c + ")", K::I};
			if (calls && ((arith && factSafe(a)) || (divs && factNonneg(a)))) return provenSteps(op, cur2.c, rhs.c);
		}
		if (verCalc.count(a) && cur2.k == K::FX && rhs.k == K::FX && op != TokenType::FLOOR_DIV && !otherCalls(a->value, true)) return fxExact(op, cur2, rhs);
		std::string snapT; // `target op= call()`: the VM read the target before the call stored a new value into it
		Em left = cur2;
		const int ch = cur2.k == K::S ? strChange(a->target, {a->value}) : 0; // (`s += f(@s)` where f appends to its parameter gives s a new text)
		if (ch == 3) unsup("an operand that a later operand of the same expression both changes in place and replaces", a->line, a->col);
		const bool snap = (ch == 1 || laterWrites(a->target, a->value) == 1) && snapKind(cur2, a->target->sty, snapT);
		if (snap) left.c = tmp();
		Em res = binary(op, left, rhs, false, effectful(a->value), a->value, nullptr, a->line, a->col, a->target->sty, a->value->sty);
		if (snap) res.c = "\001 " + snapT + " " + left.c + " = " + cur2.c + "; " + res.c + "; })";
		return res;
	}

bool Emitter::deadLocal(Expr *v, Stmt *at) {
	if (!v || v->type != ExprType::VAR || !cur || !cur->f) return false;
	const std::string &n = static_cast<VarExpr *>(v)->name;
	VarInfo *vi = find(n);
	if (!vi || vi->global || vi->boxed || vi->isAlias || vi->viaRef || vi->capBoxed || vi->dyn || vi->eref || vi->borrowed || refNames.count(n) || cur->f->hasCaptures || !cur->f->captures.empty()) return false;
	const std::vector<Stmt *> &body = cur->f->body;
	size_t ai = body.size(), li = body.size();
	for (size_t i = 0; i < body.size(); i++) {
		if (body[i] == at) ai = i;
		else if (body[i]->type == StmtType::LET && static_cast<LetStmt *>(body[i])->name == n) li = i;
	}
	if (ai == body.size() || li >= ai) return false;
	bool used = false;
	for (size_t i = ai + 1; i < body.size(); i++)
		visitStmts({body[i]}, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == n) used = true; if (x->type == ExprType::LAMBDA) used = true; });
	if (used) return false;
	// before the store the dict was only indexed, called a method on, looped over or measured: no other place got it
	std::set<const Expr *> safe;
	visitStmts(body, [&](Stmt *st) {
		if (st->type == StmtType::FOR_EACH) for (Expr *c : static_cast<ForEachStmt *>(st)->collections) safe.insert(c);
		if (st->type == StmtType::ASSIGN) { auto *as = static_cast<AssignStmt *>(st); if (st == at) safe.insert(as->value); }
	}, [&](Expr *x) {
		if (x->type == ExprType::INDEX) safe.insert(static_cast<IndexExpr *>(x)->base);
		else if (x->type == ExprType::METHOD_CALL) safe.insert(static_cast<MethodCallExpr *>(x)->object);
		else if (x->type == ExprType::CALL && static_cast<CallExpr *>(x)->name == "length" && !static_cast<CallExpr *>(x)->callee) for (Expr *a : static_cast<CallExpr *>(x)->args) safe.insert(a);
	});
	bool shared = false;
	visitStmts(body, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == n && !safe.count(x)) shared = true; if (x->type == ExprType::LAMBDA) shared = true; });
	return !shared;
}

bool Emitter::takesOver(const FuncStmt *f, const ParamSpec &p) {
	if (p.mode != CopyMode::SHALLOW || p.isVariadic || p.isKwargs || !p.sty || !(kindOf(p.sty) == K::LI || kindOf(p.sty) == K::LF || kindOf(p.sty) == K::LB || (kindOf(p.sty) == K::G && deepScalarList(p.sty)))) return false;
	bool direct = false, lam = false;
	for (Stmt *s : f->body) {
		if (s->type != StmtType::LET) continue;
		auto *l = static_cast<LetStmt *>(s);
		if (l->name.compare(0, 5, "self.") != 0 || !l->value || l->value->type != ExprType::OWNERSHIP || !l->sty || cppT(l->sty) != cppT(p.sty)) continue;
		auto *o = static_cast<OwnershipExpr *>(l->value);
		if (o->mode == CopyMode::DEEP && o->expr->type == ExprType::VAR && static_cast<VarExpr *>(o->expr)->name == p.name) direct = true;
	}
	int uses = 0;
	visitStmts(f->body, [&](Stmt *s) { if (s->type == StmtType::FUNC) lam = true; }, [&](Expr *e) {
		if (e->type == ExprType::LAMBDA) lam = true;
		if (e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == p.name) uses++;
	});
	return direct && uses == 1 && !lam;
}

bool Emitter::diesInReturn(Expr *x) {
	if (!retNow || retNow->type != ExprType::CALL || !cur || !cur->f || !fins.empty()) return false;
	bool arg = false;
	for (Expr *a : static_cast<const CallExpr *>(retNow)->args) {
		if (a == x) arg = true;
		else if (!a->sty || (a->sty->k != TK::Int && a->sty->k != TK::Float && a->sty->k != TK::Bool)) return false; // (another list could name the same rows)
	}
	if (!arg || !localArg(x, kindOf(x->sty))) return false;
	const std::string &n = static_cast<VarExpr *>(x)->name;
	const VarInfo *vi = find(n);
	if (vi->borrowed || !vi->held.empty() || refNames.count(n)) return false;
	int decls = 0, uses = 0;
	bool bad = false;
	visitStmts(cur->f->body, [&](Stmt *s) {
		if (s->type == StmtType::TRY || s->type == StmtType::FUNC) bad = true; // a handler could still read it
		if (s->type == StmtType::LET && static_cast<LetStmt *>(s)->name == n) {
			const Expr *v = static_cast<LetStmt *>(s)->value;
			decls++;
			if (!v || (v->type != ExprType::LIST && v->type != ExprType::COMPREHENSION && v->type != ExprType::CALL)) bad = true;
		}
		if (s->type == StmtType::FOR_EACH) for (auto &v : static_cast<ForEachStmt *>(s)->loopVars) if (v == n) bad = true;
		if (s->type == StmtType::MULTI_LET) for (auto &v : static_cast<MultiLetStmt *>(s)->names) if (v == n) bad = true;
	}, [&](Expr *e) { if (e->type == ExprType::LAMBDA) bad = true; });
	for (auto &p : cur->f->params) if (p.name == n) bad = true;
	visit(const_cast<Expr *>(retNow), [&](Expr *e) { if (e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == n) uses++; });
	return decls == 1 && uses == 1 && !bad;
}

// `out.rows.append(row)` as the last use of a local `row` that was declared in the same block: nothing can tell the list's copy from the variable the VM shares
bool Emitter::deadArg(Expr *x) {
	if (!x || x->type != ExprType::VAR || !cur || !cur->f) return false;
	const FuncStmt *fn = cur->f;
	auto it = deadArgs.find(fn);
	if (it == deadArgs.end()) {
		std::set<const Expr *> res;
		bool lam = fn->hasCaptures || !fn->captures.empty();
		visitStmts(fn->body, [](Stmt *) {}, [&](Expr *e) { if (e->type == ExprType::LAMBDA) lam = true; });
		std::function<void(const std::vector<Stmt *> &)> block = [&](const std::vector<Stmt *> &b) {
			for (size_t ai = 0; ai < b.size() && !lam; ai++) {
				Stmt *st = b[ai];
				if (st->type == StmtType::EXPR && static_cast<ExprStmt *>(st)->expr->type == ExprType::METHOD_CALL) {
					auto *mc = static_cast<MethodCallExpr *>(static_cast<ExprStmt *>(st)->expr);
					for (Expr *a : mc->args) {
						if (a->type != ExprType::VAR) continue;
						const std::string &n = static_cast<VarExpr *>(a)->name;
						size_t li = b.size();
						for (size_t i = 0; i < ai; i++) if (b[i]->type == StmtType::LET && static_cast<LetStmt *>(b[i])->name == n) li = i;
						if (li == b.size()) continue;
						bool used = false;
						for (size_t i = ai + 1; i < b.size(); i++) visitStmts({b[i]}, [](Stmt *) {}, [&](Expr *e) { if (e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == n) used = true; });
						if (used) continue;
						std::set<const Expr *> safe; // before the call the list was only indexed, called a method on, looped over or measured
						bool shared = false;
						for (size_t i = li + 1; i <= ai; i++) visitStmts({b[i]}, [&](Stmt *s2) { if (s2->type == StmtType::FOR_EACH) for (Expr *c : static_cast<ForEachStmt *>(s2)->collections) safe.insert(c); }, [&](Expr *e) {
							if (e->type == ExprType::INDEX) safe.insert(static_cast<IndexExpr *>(e)->base);
							else if (e->type == ExprType::METHOD_CALL) safe.insert(static_cast<MethodCallExpr *>(e)->object);
							else if (e->type == ExprType::CALL && static_cast<CallExpr *>(e)->name == "length" && !static_cast<CallExpr *>(e)->callee) for (Expr *c : static_cast<CallExpr *>(e)->args) safe.insert(c);
						});
						safe.erase(a);
						for (size_t i = li + 1; i <= ai; i++) visitStmts({b[i]}, [](Stmt *) {}, [&](Expr *e) { if (e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == n && e != a && !safe.count(e)) shared = true; });
						if (!shared && static_cast<LetStmt *>(b[li])->value && static_cast<LetStmt *>(b[li])->value->type != ExprType::OWNERSHIP) res.insert(a);
					}
				}
				std::vector<const std::vector<Stmt *> *> subs;
				switch (st->type) {
				case StmtType::IF: { auto *i = static_cast<IfStmt *>(st); subs.push_back(&i->body); for (auto &e : i->elifs) subs.push_back(&e.second); subs.push_back(&i->elseBody); break; }
				case StmtType::WHILE: subs.push_back(&static_cast<WhileStmt *>(st)->body); break;
				case StmtType::DO_WHILE: subs.push_back(&static_cast<DoWhileStmt *>(st)->body); break;
				case StmtType::FOR: subs.push_back(&static_cast<ForStmt *>(st)->body); break;
				case StmtType::FOR_EACH: subs.push_back(&static_cast<ForEachStmt *>(st)->body); break;
				case StmtType::TRY: { auto *t = static_cast<TryStmt *>(st); subs.push_back(&t->tryBlock); for (auto &c : t->catches) subs.push_back(&c.body); subs.push_back(&t->elseBlock); subs.push_back(&t->finallyBlock); break; }
				case StmtType::SWITCH: { auto *sw = static_cast<SwitchStmt *>(st); for (auto &c : sw->cases) subs.push_back(&c.body); subs.push_back(&sw->defaultBody); break; }
				default: break;
				}
				for (auto *sb : subs) block(*sb);
			}
		};
		block(fn->body);
		it = deadArgs.emplace(fn, std::move(res)).first;
	}
	if (!it->second.count(x)) return false;
	VarInfo *vi = find(static_cast<VarExpr *>(x)->name);
	return vi && !vi->global && !vi->viaRef && !vi->capBoxed && !vi->isAlias && !vi->dyn && !vi->eref && !vi->borrowed && !refNames.count(static_cast<VarExpr *>(x)->name);
}

void Emitter::multiAssign(MultiAssignStmt *m, std::string &out, int d) {
		TypeP ut = m->unpack && m->values.size() == 1 && m->values[0] ? m->values[0]->sty : nullptr;
		if (ut ? ut->k != TK::Tuple || ut->flex || ut->args.size() != m->targets.size() : m->unpack || m->targets.size() != m->values.size()) unsup("tuple assignment", m->line, m->col);
		std::string I = ind(d);
		std::vector<std::string> ts;
		std::vector<K> ks;
		out += I + "{\n";
		std::vector<Em> vals;
		if (ut) {
			Em t = trVal(m->values[0]);
			if (t.k != K::T && t.k != K::TO && t.k != K::TR) unsup("unpacking of this value", m->line, m->col);
			const std::string tv = tmp();
			out += I + "    auto " + tv + " = " + t.c + ";\n";
			for (size_t i = 0; i < m->targets.size(); i++) {
				Em v{"ys::tget<" + std::to_string(i) + ">(" + (m->values[0]->type == ExprType::VAR ? tv : "std::move(" + tv + ")") + ")", kindOf(ut->args[i]), false, ut->args[i]};
				vals.push_back(v);
			}
		} else
			for (Expr *x : m->values) vals.push_back(ex(x));
		// a value that may be a BigInt the target refuses: the check belongs to the store, after the other values and the later targets, unless nobody can tell
		auto checkLater = [&](size_t i) {
			for (size_t j = i + 1; j < vals.size(); j++) {
				VarInfo *vi = m->targets[j]->type == ExprType::VAR ? find(static_cast<VarExpr *>(m->targets[j])->name) : nullptr;
				if (vals[j].big || runsCode(m->values[j]) || !tryCatches.empty() || !vi || vi->global || vi->boxed || vi->capBoxed || vi->isAlias || vi->viaRef) return true;
			}
			return false;
		};
		for (size_t i = 0; i < m->targets.size(); i++) {
			const Em &v = vals[i];
			K k = kindOf(m->targets[i]->sty);
			if (k == K::X || k == K::N) unsup("assignment type", m->line, m->col);
			std::string t = tmp();
			Sink sk{"ys::S_TYPED", "", m->line, m->col};
			if (m->targets[i]->type == ExprType::INDEX && kindOf(static_cast<IndexExpr *>(m->targets[i])->base->sty) == K::G) unsup("tuple assignment into a list of lists or strings", m->line, m->col);
			if (m->targets[i]->type == ExprType::VAR) {
				VarInfo *vi = find(static_cast<VarExpr *>(m->targets[i])->name);
				if (vi) { sk.name = static_cast<VarExpr *>(m->targets[i])->name; if (vi->locked) sk.kind = "ys::S_LOCKED"; }
			} else sk.kind = "ys::S_ELEM";
			if (v.big && checkLater(i)) {
				out += I + "    ys::IT " + t + " = " + v.c + ";\n";
				ts.push_back(conv(Em{t, K::I, true, v.ty}, k, sk, m->line, m->col, m->targets[i]->sty));
			} else {
				out += I + "    " + cppK(k, m->targets[i]->sty) + " " + t + " = " + (k == K::O && !ut ? ctagIf(m->values[i], conv(v, k, sk, m->line, m->col, m->targets[i]->sty)) : conv(v, k, sk, m->line, m->col, m->targets[i]->sty)) + ";\n";
				ts.push_back("std::move(" + t + ")");
			}
			ks.push_back(k);
		}
		for (size_t i = m->targets.size(); i-- > 0;) { // the last target first, as the VM (the order in which the old objects end)
			Expr *tg = m->targets[i];
			if (tg->type == ExprType::VAR) {
				VarInfo *vi = find(static_cast<VarExpr *>(tg)->name);
				if (!vi) unsup("assignment to an unknown name", m->line, m->col);
				out += I + "    " + (vi->boxed ? vi->cpp + " = ys::mkc<" + cppK(vi->k, vi->ty) + ">(" + ts[i] + ");\n" : rebindTo(vi->cpp, vi->k, "" + ts[i] + "") + ";\n");
			} else if (tg->type == ExprType::INDEX) {
				auto *ix = static_cast<IndexExpr *>(tg);
				Em base = ex(ix->base);
				Em idx = ex(ix->index);
				if (base.k == K::G) unsup("tuple assignment into a list of lists or strings", m->line, m->col);
				if (!isList(base.k) || idx.k != K::I) unsup("element assignment", m->line, m->col);
				out += I + "    ys::at_w(" + base.c + ", " + idx.c + ", " + std::to_string(ix->line) + ", " + std::to_string(ix->col) + ") = " + ts[i] + ";\n";
			} else
				unsup("assignment target", m->line, m->col);
		}
		out += I + "}\n";
	}

void Emitter::forStmt(ForStmt *f, std::string &out, int d) {
		std::string I = ind(d);
		push();
		out += I + "{\n";
		std::string init;
		for (Stmt *s : f->inits) {
			if (s->type == StmtType::ASSIGN && static_cast<AssignStmt *>(s)->target->type == ExprType::VAR) { // LT1: `for a = 1, b = 2 if ...`: plain assignments to variables that exist
				init += I + "    " + varAssignExpr(static_cast<AssignStmt *>(s)) + ";\n";
				continue;
			}
			if (s->type != StmtType::LET) unsup("for-initialiser", s->line, s->col);
			letStmt(static_cast<LetStmt *>(s), init, false);
		}
		out += init;
		auto loop = [&](std::string &o, int dd) {
			std::string steps;
			for (Stmt *s : f->steps) {
				AssignStmt *a = nullptr;
				if (s->type == StmtType::ASSIGN) a = static_cast<AssignStmt *>(s);
				else if (s->type == StmtType::EXPR && static_cast<ExprStmt *>(s)->expr->type == ExprType::INC_DEC) a = incToAssign(static_cast<IncDecExpr *>(static_cast<ExprStmt *>(s)->expr));
				if (!a) unsup("for-step", s->line, s->col);
				if (a->target->type != ExprType::VAR) unsup("for-step on an element", s->line, s->col);
				steps += (steps.empty() ? "" : ", ") + varAssignExpr(a);
			}
			o += ind(dd) + "for (; " + (f->condition ? condOf(f->condition) : std::string("true")) + "; " + steps + ") {\n";
			loops.push_back({});
			{ std::string b; scoped(f->body, b, dd + 1); wrapBody(b, o, dd + 1); }
			loops.pop_back();
			o += ind(dd) + "}\n";
		};
		if (f->condition) versioned(f, out, d + 1, loop); else loop(out, d + 1);
		out += I + "}\n";
		pop();
	}

void Emitter::vecAssign(AssignStmt *a, std::string &out, int d) {
	std::string I = ind(d);
	Expr *tg = a->target;
	const std::string where = std::to_string(a->line) + ", " + std::to_string(a->col);
	Expr *valueE = a->value;
	if (a->op != TokenType::ASSIGN && a->value && tg->type == ExprType::VAR && (a->op == TokenType::PLUS_EQ || a->op == TokenType::MINUS_EQ || a->op == TokenType::STAR_EQ || a->op == TokenType::DIV_EQ) && find(static_cast<VarExpr *>(tg)->name) && find(static_cast<VarExpr *>(tg)->name)->vrefVec.empty() && !find(static_cast<VarExpr *>(tg)->name)->isAlias) { // `u += w` makes a new vector and rebinds u (probed: a vector that shares u's old value is unchanged), so it is `u = u + w`
		auto *nb = new BinExpr(tg, a->value, a->op == TokenType::PLUS_EQ ? TokenType::PLUS : a->op == TokenType::MINUS_EQ ? TokenType::MINUS : a->op == TokenType::STAR_EQ ? TokenType::STAR : TokenType::SLASH);
		nb->line = a->line; nb->col = a->col; nb->sty = tg->sty;
		valueE = nb;
	}
	if ((a->op != TokenType::ASSIGN && valueE == a->value) || !a->value) unsup("compound assignment on a vector or one of its elements", a->line, a->col);
	if (tg->type == ExprType::VAR) {
		VarInfo *vv = find(static_cast<VarExpr *>(tg)->name);
		if (!vv->vrefVec.empty()) { // the variable of `for @e in v`
			if (!vecPure(a->value)) unsup("write to a loop element from a call", a->line, a->col);
			Em val = ex(a->value);
			char want = vv->k == K::I ? 'I' : 'F';
			std::string nv;
			if (want == 'I' && val.k == K::I) nv = val.big ? "ys::vec_small(" + val.c + ", " + where + ")" : val.c;
			else if (want == 'F' && val.k == K::F) nv = val.c;
			else if (want == 'F' && val.k == K::I && !val.big) nv = "(double)(" + val.c + ")";
			else unsup("write to a loop element of this type", a->line, a->col);
			out += I + vv->cpp + " = " + nv + ";\n";
			out += I + "ys::vec_set(" + vv->vrefVec + ", (long long)" + vv->vrefIdx + ", " + (want == 'I' ? "ys::V::i(" : "ys::V::f(") + vv->cpp + "), " + where + ");\n";
			return;
		}
		if (isMixed(valueE)) unsup("a vector with unchecked element kinds assigned to a variable", a->line, a->col);
		Em val = ex(valueE);
		Sink sk{"ys::S_TYPED", static_cast<VarExpr *>(tg)->name, a->line, a->col};
		out += I + vv->cpp + " = " + conv(val, K::VC, sk, a->line, a->col, vv->ty ? vv->ty : tg->sty) + ";\n";
		return;
	}
	auto *ti = static_cast<IndexExpr *>(tg);
	if (ti->base->type != ExprType::VAR || ti->index->type == ExprType::SLICE || ti->index->type == ExprType::RANGE) unsup("assignment into a vector that is not a variable, or a slice", a->line, a->col);
	VarInfo *bv = find(static_cast<VarExpr *>(ti->base)->name);
	if (!bv || bv->k != K::VC || bv->eref) unsup("assignment into this vector", a->line, a->col);
	noMixed(ti->base);
	if (!vecPure(ti->index) || !vecPure(a->value)) unsup("vector element assignment with a call in it", a->line, a->col);
	Em idx = ex(ti->index), val = ex(a->value);
	if (idx.k != K::I) unsup("vector index of this type", a->line, a->col);
	std::string ix = idx.big ? "ys::vec_small(" + idx.c + ", " + where + ")" : idx.c;
	std::string ti1 = tmp(), tv1 = tmp(); // the VM evaluates the index, then the value, then checks the index (probed)
	out += I + "{ long long " + ti1 + " = " + ix + "; ys::V " + tv1 + " = " + vecElemV(val, vecChar(ti->base->sty), a->line, a->col) + "; ys::vec_set(" + bv->cpp + ", " + ti1 + ", " + tv1 + ", " + where + "); }\n";
}

void Emitter::vecLoop(ForEachStmt *f, std::string &out, int d) {
	std::string I = ind(d);
	Expr *col = f->collections[0];
	const bool ref = !f->isRef.empty() && f->isRef[0];
	Em c = ex(col);
	if (c.k != K::VC) unsup("loop over a vector of this type", f->line, f->col);
	noMixed(col);
	K vk = kindOf(f->varStys[0]);
	if (!(vk == K::I || vk == K::F) || bigT(f->varStys[0]) || f->varStys[0]->k != col->sty->args[0]->k) unsup("vector loop variable type", f->line, f->col);
	const bool isVar = col->type == ExprType::VAR;
	const std::string vname = isVar ? static_cast<VarExpr *>(col)->name : std::string();
	if (isVar && reassigns(f->body, vname)) unsup("loop over a vector the body reassigns", f->line, f->col);
	const std::string name = f->loopVars[0];
	if (ref) {
		if (!isVar) unsup("reference loop over a vector that is not a variable", f->line, f->col);
		bool bad = false;
		visitStmts(f->body, [&](Stmt *st) {
			if (st->type == StmtType::ASSIGN && static_cast<AssignStmt *>(st)->target->type == ExprType::VAR && static_cast<VarExpr *>(static_cast<AssignStmt *>(st)->target)->name == name && static_cast<AssignStmt *>(st)->op != TokenType::ASSIGN) bad = true;
			if (st->type == StmtType::MULTI_ASSIGN) for (auto *t : static_cast<MultiAssignStmt *>(st)->targets) if (t->type == ExprType::VAR && static_cast<VarExpr *>(t)->name == name) bad = true;
			if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->name == name) bad = true;
			if (st->type == StmtType::FOR_EACH) for (auto &lv : static_cast<ForEachStmt *>(st)->loopVars) if (lv == name) bad = true;
			if (st->type == StmtType::FUNC || st->type == StmtType::DELETE) bad = true;
		}, [&](Expr *x) {
			if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == vname) bad = true; // the vector itself is never mentioned: the element is a local copy written back at each assignment
			if (x->type == ExprType::INC_DEC) bad = true;
			if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF) bad = true;
			if (x->type == ExprType::LAMBDA) bad = true;
			if (x->type == ExprType::CALL && !(static_cast<CallExpr *>(x)->res && static_cast<CallExpr *>(x)->res->kind == Resolved::Builtin && !static_cast<CallExpr *>(x)->callee)) bad = true;
			if (x->type == ExprType::METHOD_CALL) bad = true;
		});
		if (bad) unsup("reference loop over a vector whose body does more than read and assign the element", f->line, f->col);
	}
	std::string ii = tmp(), cc = tmp();
	std::string ref_ = c.c;
	out += I + "{\n";
	if (!isVar) { out += I + "    ys::Vec " + cc + " = " + c.c + ";\n"; ref_ = cc; }
	const std::string where = std::to_string(f->line) + ", " + std::to_string(f->col);
	out += I + "    for (long long " + ii + " = 0; " + ii + " < ys::vec_len(" + ref_ + "); ++" + ii + ") {\n";
	push();
	VarInfo &vi = declare(name, vk, false, f->line, f->col, f->varStys[0]);
	if (vi.boxed) unsup("loop variable that is put in a list", f->line, f->col);
	out += I + "        " + (vk == K::I ? "long long " : "double ") + vi.cpp + " = ys::vec_get" + (vk == K::I ? "i" : "f") + "(" + ref_ + ", " + ii + ", " + where + ");\n";
	if (ref) { // `skip` moves the loop counter while the body goes on: the element written back is the one this round started with
		out += I + "        const long long " + ii + "w = " + ii + ";\n";
		vi.vrefVec = ref_; vi.vrefIdx = ii + "w";
	}
	loops.push_back({ii + " += "});
	bodyOf(f, out, d + 2);
	loops.pop_back();
	pop();
	out += I + "    }\n" + I + "}\n";
}

// The list a loop walks, as the VM walks it: the very object its place held when the loop began. True: c names it in place (the caller must not copy it)
bool Emitter::loopList(ForEachStmt *f, Expr *col, const std::string &I, std::string &out, Em &c) {
	if (col->type != ExprType::VAR && col->type != ExprType::GET && col->type != ExprType::INDEX) return false;
	if (col->type == ExprType::INDEX && static_cast<IndexExpr *>(col)->base->sty && kindOf(static_cast<IndexExpr *>(col)->base->sty) == K::D && dictCell(static_cast<IndexExpr *>(col)->base->sty->args[1]) && c.c.size() > 3 && c.c.compare(0, 2, "(*") == 0) {
		const std::string k = tmp(); // the list the dict holds: keep the cell and read it live
		out += I + "auto " + k + " = " + c.c.substr(2, c.c.size() - 3) + ";\n";
		c.c = "(*" + k + ")";
		return true;
	}
	if (!(isList(c.k) || c.k == K::G || c.k == K::LO || c.k == K::LX)) return false;
	if (TempObj owner(*this, col); owner.obj) { out += I + owner.pre + "\n"; c.c = ex(col).c; return true; }
	std::string bind, place;
	if (rebinds(bodyEff(f), col, false) && holdPlace(col, bind, place)) { out += I + bind + "\n"; c.c = place; return true; } // a call in the body gives the list's place a new value
	return c.k != K::LX && liveList(col, f->body, I, out, c);
}

Emitter::Eff Emitter::bodyEff(ForEachStmt *f) {
	Eff e;
	auto cp = compParts.find(f);
	if (cp != compParts.end()) return effOf(cp->second);
	visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) { effNode(e, x); });
	return e;
}

// A loop over a string: the VM reads the string object it started on, so a change in place that a call in the body makes is seen and a new string in the variable or field is not.
// true: a place that can change in place, read it as the loop goes; false: a copy will do. Both kinds of change at once are refused.
bool Emitter::strLoopLive(ForEachStmt *f, Expr *col) {
	if (!strPlace(col)) return false;
	if (col->type == ExprType::VAR) {
		VarInfo *vi = find(static_cast<VarExpr *>(col)->name);
		if (!vi || !(vi->global || vi->boxed || vi->capBoxed || vi->isAlias || vi->viaRef || vi->refElem || refCaptured(static_cast<VarExpr *>(col)->name))) return false; // no call reaches it, forEachBody looks at the body itself
	}
	Eff e = bodyEff(f);
	visitStmts(f->body, [&](Stmt *st) {
		if (st->type != StmtType::ASSIGN) return;
		Expr *t = static_cast<AssignStmt *>(st)->target;
		if (t->type == ExprType::VAR) e.names.insert(static_cast<VarExpr *>(t)->name);
		else if (t->type == ExprType::GET) e.fields.insert(static_cast<GetExpr *>(t)->name);
		else if (t->type == ExprType::INDEX && static_cast<IndexExpr *>(t)->base->sty && static_cast<IndexExpr *>(t)->base->sty->k == TK::Str) e.ip.insert("std::string");
		else if (t->type == ExprType::INDEX && t->sty && t->sty->k == TK::Str) e.t.insert("std::string");
	}, [&](Expr *x) {
		if (x->type == ExprType::METHOD_CALL && static_cast<MethodCallExpr *>(x)->object->sty && static_cast<MethodCallExpr *>(x)->object->sty->k == TK::Str && isPlace(static_cast<MethodCallExpr *>(x)->object) && aliasMutKind(static_cast<MethodCallExpr *>(x))) e.ip.insert("std::string");
	});
	if (!strTouched(col, e)) return false;
	if (rebinds(e, col, false, true)) unsup("loop over a string the body changes", f->line, f->col);
	return true;
}

void Emitter::forEachBody(ForEachStmt *f, std::string &out, int d) {
	{ // a loop body that only reads and prints cannot change the element strings a temporary list shares with its source
		bool calls = false;
		visitStmts(f->body, [&](Stmt *st) { if (st->type == StmtType::ASSIGN || st->type == StmtType::DELETE || st->type == StmtType::MULTI_ASSIGN) calls = true; }, [&](Expr *x) {
			if (x->type == ExprType::CALL) { auto *c = static_cast<CallExpr *>(x); if (c->callee || !(isPrintFn(c->name) || c->name == "length" || c->name == "string" || c->name == "abs")) calls = true; }
			else if (x->type == ExprType::METHOD_CALL || x->type == ExprType::OWNERSHIP || x->type == ExprType::INC_DEC) calls = true;
		});
		if (!calls) for (Expr *fc : f->collections) forColls.insert(fc);
	}
	std::string I = ind(d);
	if (f->collections.size() == 1 && f->loopVars.size() == 1 && f->collections[0]->sty && f->collections[0]->sty->k == TK::Class && f->collections[0]->sty->name == "channel") { // `for v in ch`: until the channel is closed and empty
		TypeP ct = f->collections[0]->sty;
		if (!kNativeTasks) unsup("concurrency is VM-only on this platform: native tasks need Linux or macOS", f->line, f->col);
		if (kindOf(ct) != K::HD) unsup("a loop over a Channel whose element type native tasks cannot hold", f->line, f->col);
		gUsesConc = true;
		TypeP want = ct->args[0];
		Em c = ex(f->collections[0]);
		std::string chn = tmp(), on = tmp();
		out += I + "{\n" + I + "    auto " + chn + " = " + c.c + ";\n" + I + "    for (;;) {\n";
		out += I + "        auto " + on + " = " + chn + ".recv_or_end(" + std::to_string(f->line) + ", " + std::to_string(f->col) + ");\n" + I + "        if (!" + on + ") break;\n";
		push();
		VarInfo &vi = declare(f->loopVars[0], kindOf(want), false, f->line, f->col, want);
		out += I + "        " + cppT(want) + " " + vi.cpp + " = std::move(*" + on + ");\n";
		loops.push_back({});
		bodyOf(f, out, d + 2);
		loops.pop_back();
		pop();
		out += I + "    }\n" + I + "}\n";
		return;
	}
	for (size_t i = 0; i < f->isRef.size() && i < f->loopVars.size(); i++) if (f->isRef[i]) { // `for @v in xs` of a const list, vector or dict: a write to v raises in the VM
		Expr *rc = f->collections[i < f->collections.size() ? i : 0];
		if ((gConstVar.count(rc) || selfPlace(rc) || fieldHeld(rc)) && cur && cur->f && (i < f->varStys.size() && kindOf(f->varStys[i]) == K::O ? reassigns(f->body, f->loopVars[i]) : writesParam(cur->f, f->loopVars[i]))) unsup("a written reference to the elements of a const (the VM raises ConstError)", f->line, f->col);
	}
	if (f->collections.size() == 1 && f->loopVars.size() == 1 && f->collections[0]->sty && f->collections[0]->sty->k == TK::Vector) { vecLoop(f, out, d); return; }
	// `for line in text.lines()` with text a local or parameter text that the body never changes and nothing else can reach: the lines are cut out of text one at a
	// time into one std::string (no list of lines, no cell per line); the cut is splitLines (s_lines_raw) line by line
	if (f->collections.size() == 1 && f->loopVars.size() == 1 && f->collections[0]->type == ExprType::METHOD_CALL && !(f->isRef.size() && f->isRef[0])) {
		auto *mc = static_cast<MethodCallExpr *>(f->collections[0]);
		if (mc->method == "lines" && mc->args.empty() && mc->object->type == ExprType::VAR && mc->object->sty && mc->object->sty->k == TK::Str && f->varStys.size() == 1 && f->varStys[0] && f->varStys[0]->k == TK::Str && cur && cur->f) {
			const std::string tn = static_cast<VarExpr *>(mc->object)->name;
			VarInfo *tv = find(tn);
			bool jumps = false; // `skip 2` needs the position of the general loop
			visitStmts(f->body, [&](Stmt *s) { if (s->type == StmtType::SKIP) { Expr *n = static_cast<SkipStmt *>(s)->count; if (n && !(n->type == ExprType::NUMBER && static_cast<NumberExpr *>(n)->val == 1)) jumps = true; } }, [](Expr *) {});
			if (tv && !jumps && tv->k == K::S && !tv->global && !tv->boxed && !tv->isAlias && !tv->capBoxed && !tv->dyn && !tv->eref && !tv->vref && !mutatedNames(f->body).count(tn) && !reassigns(cur->f->body, tn)) {
				const size_t mark = out.size();
				Em c = ex(mc->object);
				const std::string src = tmp(), at = tmp(), pp = tmp(), ln = tmp("line"), end = tmp("stop");
				out += I + "{\n" + I + "    const std::string &" + src + " = " + c.c + ";\n" + I + "    std::string " + ln + ";\n";
				out += I + "    for (size_t " + at + " = 0; " + at + " < " + src + ".size();) {\n";
				out += I + "        size_t " + pp + " = " + src + ".find('\\n', " + at + ");\n";
				out += I + "        size_t " + end + " = " + pp + " == std::string::npos ? " + src + ".size() : " + pp + ";\n";
				out += I + "        " + ln + ".assign(" + src + ", " + at + ", " + end + " - " + at + ");\n";
				out += I + "        if (!" + ln + ".empty() && " + ln + ".back() == '\\r') " + ln + ".pop_back();\n";
				out += I + "        " + at + " = " + pp + " == std::string::npos ? " + src + ".size() : " + pp + " + 1;\n";
				push();
				VarInfo &vi = declare(f->loopVars[0], K::S, false, f->line, f->col, f->varStys[0]);
				if (vi.boxed) { out.resize(mark); pop(); } // the variable is put in a list: the general loop below
				else {
				const bool readOnly = !reassigns(f->body, f->loopVars[0]) && !mutatedNames(f->body).count(f->loopVars[0]); // then the variable is the buffer itself
				out += I + "        " + (readOnly ? "const std::string &" : "std::string ") + vi.cpp + " = " + ln + ";\n";
				loops.push_back({});
				bodyOf(f, out, d + 2);
				loops.pop_back();
				pop();
				out += I + "    }\n" + I + "}\n";
				return;
				}
			}
		}
	}
	// `for @v in xs`: matched only for ONE local list of int / float / bool that the body never mentions (so it cannot change size or be reassigned), the variable
	// being the element itself; every other reference loop is refused (also `for k, @v in d`: S15 n01)
	bool refLoop = false;
	for (bool b : f->isRef) if (b) refLoop = true;
	if (refLoop && std::any_of(f->collections.begin(), f->collections.end(), [](Expr *c) { return isBitset(c->sty); })) unsup("reference loop over a bitset (its bits are no places of their own)", f->line, f->col);
	// S23: the VM refuses a reference loop over a string, a range or a set (its items are not stored places) and over the keys of a dict, when the loop starts
	if (refLoop && f->collections.size() == 1 && f->loopVars.size() == 1 && f->isRef[0] && f->collections[0]->sty) {
		TK ck = f->collections[0]->sty->k;
		const char *nm = ck == TK::Str ? "string()" : ck == TK::Range ? "range()" : ck == TK::Set ? "set()" : nullptr;
		if (nm || ck == TK::Dict) {
			bool eff = false;
			visit(f->collections[0], [&](Expr *x) { if (x->type == ExprType::METHOD_CALL || (x->type == ExprType::CALL && !(static_cast<CallExpr *>(x)->name == "range" && !static_cast<CallExpr *>(x)->callee))) eff = true; });
			if (eff) unsup("reference loop over a collection that is computed by a call", f->line, f->col);
			std::string l = std::to_string(f->line), c = std::to_string(f->col);
			out += I + (nm ? "ys::raise(\"TypeError\", " + quote(std::string("Cannot loop by reference over a ") + nm + ": its items are not stored places") : "ys::raise(\"OwnershipError\", " + quote("Cannot loop over the keys of a dictionary by reference")) + ", " + l + ", " + c + ");\n";
			return;
		}
	}
	bool ergLoop = false; // S24: the body kills elements of the list: the variable is an ERef (reads: println / print / typeof; writes: `v = x`)
	std::set<Stmt *> rebindStmts; // 8D: see rebindOnlyBody
	bool rebindLoop = false;
	std::string holdN, curN;
	bool growLoop = false; // S24: the body mentions the list but only in ways that cannot kill a reference (append / extend / fill / reads / element stores): the variable is the expression `l[i]`
	if (refLoop && f->collections.size() == 1 && !(f->collections[0]->sty && (kindOf(f->collections[0]->sty) == K::D || kindOf(f->collections[0]->sty) == K::T))) {
		Expr *rc = f->collections[0];
		K rk = rc && rc->sty ? kindOf(rc->sty) : K::X;
		bool cellsOk = rk == K::LO || (rk == K::G && rc->sty->args.size() == 1 && !bigT(rc->sty->args[0]) && (kindOf(rc->sty->args[0]) == K::LI || kindOf(rc->sty->args[0]) == K::LF || kindOf(rc->sty->args[0]) == K::LB || kindOf(rc->sty->args[0]) == K::LX || kindOf(rc->sty->args[0]) == K::S));
		if (rk == K::G && rc->sty->args.size() == 1 && rc->sty->args[0] && rc->sty->args[0]->k == TK::BigInt) cellsOk = true; // 8D: list[bigint]: the variable is written back to the slot
		bool scalarsOk = rk == K::LI || rk == K::LF || rk == K::LB;
		if (!rc || f->loopVars.size() != 1 || !((rc->type == ExprType::VAR && (scalarsOk || cellsOk)) || (rc->type == ExprType::LIST && scalarsOk))) unsup("for with a reference variable", f->line, f->col);
		if (rc->type == ExprType::VAR) {
			VarInfo *cv = find(static_cast<VarExpr *>(rc)->name);
			// a list that is itself the variable of an enclosing reference loop (a row): its cell can be shared, so the body must be unable to resize anything
			bool rowOk = cv && cv->boxed && cv->isAlias && !cv->global && quietBody(f->body);
			if (!cv || cv->global || (cv->boxed && !rowOk)) unsup("reference loop over a global or shared list", f->line, f->col);
			bool mentioned = false;
			visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == static_cast<VarExpr *>(rc)->name) mentioned = true; });
			if (mentioned) {
				if (!scalarsOk || cv->isAlias || cv->boxed || cv->eref || cv->dyn) unsup("reference loop over a list that the body mentions", f->line, f->col);
				if (cv->gcnt.empty() && !isConstName(static_cast<VarExpr *>(rc)->name) && cur && cur->f && rebindOnlyBody(f->body, static_cast<VarExpr *>(rc)->name, rebindStmts) && !reassigns(cur->f->body, static_cast<VarExpr *>(rc)->name, &rebindStmts)) rebindLoop = true;
				else if (cur && cur->f && growSafeBody(f->body, static_cast<VarExpr *>(rc)->name, f->loopVars[0], cur->f->body)) growLoop = true;
				else if (!cv->gcnt.empty() && erefLoopOk(f)) ergLoop = true;
				else unsup("reference loop over a list that the body changes in a way the generation counter cannot follow", f->line, f->col);
			}
			if (!rebindLoop && (!cur || !cur->f || reassigns(cur->f->body, static_cast<VarExpr *>(rc)->name))) unsup("reference loop over a list that is reassigned or passed by reference in the function", f->line, f->col);
			if (cv->isAlias && !rowOk) unsup("reference loop over a global or shared list", f->line, f->col);
		}
	}
	if (f->collections.size() == 1 && f->loopVars.size() == 1 && f->collections[0]->sty && kindOf(f->collections[0]->sty) == K::SE) { // over a snapshot of the elements, in the set's order
		if (!f->isRef.empty() && f->isRef[0]) unsup("for with a reference variable", f->line, f->col);
		Em c = ex(f->collections[0]);
		TypeP want = c.ty->args[0];
		if (f->varStys.size() != 1 || cppT(f->varStys[0]) != cppT(want)) unsup("set loop variable type", f->line, f->col);
		if (objKey(want) && !f->isConst.empty() && f->isConst[0]) unsup("const loop variable over a set of objects", f->line, f->col);
		std::string snap = tmp(), ii = tmp();
		out += I + "{\n" + I + "    auto " + snap + " = ys::ssnap(" + c.c + ");\n";
		out += I + "    for (size_t " + ii + " = 0; " + ii + " < " + snap + ".size(); ++" + ii + ") {\n";
		push();
		VarInfo &vi = declare(f->loopVars[0], kindOf(want), false, f->line, f->col, want);
		if (vi.boxed) unsup("set loop variable that is put in a list", f->line, f->col);
		out += I + "        " + cppT(want) + " " + vi.cpp + " = ys::unkey(" + snap + "[" + ii + "]);\n";
		loops.push_back({ii + " += "});
		bodyOf(f, out, d + 2);
		loops.pop_back();
		pop();
		out += I + "    }\n" + I + "}\n";
		return;
	}
	if (f->collections.size() == 1 && f->collections[0]->sty && kindOf(f->collections[0]->sty) == K::D) { // a loop runs over a snapshot of the pairs (probed: docs/strict-mode-log-s7.md)
		if (f->loopVars.size() > 2 || f->varStys.size() != f->loopVars.size()) unsup("dict loop variables", f->line, f->col);
		if (bigT(f->collections[0]->sty->args[1])) unsup("loop over a dict with bigint values", f->line, f->col);
		const bool cellVals = dictCell(f->collections[0]->sty->args[1]); // LT3: `for k, v in d` / `for k, @v in d` over a dict of lists: v is a copy of the list / the list itself
		if (cellVals && f->loopVars.size() == 2 && !(f->isRef.size() > 1 && f->isRef[1]) && f->collections[0]->type != ExprType::VAR && !(f->collections[0]->type == ExprType::GET && static_cast<GetExpr *>(f->collections[0])->object->type == ExprType::VAR)) unsup("loop over the lists of a computed dict (the VM shares them)", f->line, f->col);
		// S20: `for k, @v in d` over a local dict of scalars that the body never mentions: v is the entry itself (a C++ reference), the loop runs over a snapshot of the keys
		bool dictRef = false;
		struct { Stmt *st = nullptr; int line = 0, col = 0; } goneGuard;
		std::vector<Stmt *> delStmtsOut;
		if (!f->isRef.empty() && (f->isRef[0] || (f->isRef.size() > 1 && f->isRef[1]))) {
			Expr *dc = f->collections[0];
			TypeP vt = dc->sty->args[1];
			K vk0 = kindOf(vt);
			if (f->loopVars.size() != 2 || f->isRef[0] || !f->isRef[1] || dc->type != ExprType::VAR || !(vk0 == K::I || vk0 == K::F || vk0 == K::B || vk0 == K::O || cellVals) || bigT(vt)) unsup("for with a reference variable", f->line, f->col);
			const std::string &dn = static_cast<VarExpr *>(dc)->name;
			VarInfo *dv = find(dn);
			if (!dv || dv->global || dv->boxed || dv->isAlias || dv->eref || !dv->gcnt.empty()) unsup("reference loop over a global or shared dict", f->line, f->col);
			bool mentioned = false;
			std::vector<Stmt *> delStmts;
			{ // 8D: the body may only `delete d[k]` (k the loop key) at its top level, and no later statement of the body may mention v: the entry is gone, nothing reads it
				bool deleted = false;
				auto mentions = [&](Stmt *st, const std::string &n) { bool m = false; std::vector<Stmt *> one{st}; visitStmts(one, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == n) m = true; }); return m; };
				Stmt *firstV = nullptr;
				for (Stmt *st : f->body) {
					if (!firstV && mentions(st, f->loopVars[1])) firstV = st;
					bool isDel = false;
					if (st->type == StmtType::DELETE) {
						Expr *t = static_cast<DeleteStmt *>(st)->target;
						if (t->type == ExprType::INDEX && static_cast<IndexExpr *>(t)->base->type == ExprType::VAR && static_cast<VarExpr *>(static_cast<IndexExpr *>(t)->base)->name == dn
							&& static_cast<IndexExpr *>(t)->index->type == ExprType::VAR && static_cast<VarExpr *>(static_cast<IndexExpr *>(t)->index)->name == f->loopVars[0] && f->loopVars[0] != dn) isDel = true;
					}
					if (isDel) { deleted = true; delStmts.push_back(st); continue; }
					if (mentions(st, dn) || (deleted && mentions(st, f->loopVars[1]))) mentioned = true;
				}
				// after a delete every reference of the loop is dead (the VM raises where the next round first touches v): the round's first use must be `v op= x` / `v = x`
				if (!delStmts.empty() && firstV) {
					auto *as = firstV->type == StmtType::ASSIGN ? static_cast<AssignStmt *>(firstV) : nullptr;
					bool valueMentions = false;
					if (as) visit(as->value, [&](Expr *x) { if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == f->loopVars[1]) valueMentions = true; });
					if (!as || as->target->type != ExprType::VAR || static_cast<VarExpr *>(as->target)->name != f->loopVars[1] || (as->op == TokenType::ASSIGN && valueMentions)) mentioned = true;
					else { goneGuard.st = firstV; goneGuard.line = as->target->line; goneGuard.col = as->target->col; }
				}
			}
			if (mentioned) unsup("reference loop over a dict that the body mentions", f->line, f->col);
			if (!cur || !cur->f || reassigns(cur->f->body, dn)) unsup("reference loop over a dict that is reassigned or passed by reference in the function", f->line, f->col);
			dictRef = true;
			delStmtsOut = delStmts;
		}
		Em c = ex(f->collections[0]);
		TypeP dt = c.ty;
		std::string snap = tmp(), kv = tmp(), dii = tmp();
		std::string goneN;
		if (!delStmtsOut.empty()) {
			goneN = tmp();
			if (goneGuard.st) guardBefore[goneGuard.st] = "if (" + goneN + "->g) ys::dead_ref_at(" + std::to_string(goneGuard.line) + ", " + std::to_string(goneGuard.col) + ");";
			for (Stmt *ds : delStmtsOut) bumpAfter[ds].push_back(goneN);
		}
		out += I + "{\n" + (goneN.empty() ? "" : I + "    auto " + goneN + " = std::make_shared<ys::GoneFlag>();\n") + I + "    auto " + snap + " = ys::" + (dictRef && kindOf(dt->args[1]) == K::O ? "dsnap_k" : "dsnap") + "(" + c.c + ");\n";
		out += I + "    for (size_t " + dii + " = 0; " + dii + " < " + snap + ".size(); ++" + dii + ") {\n" + I + "        auto &" + kv + " = " + snap + "[" + dii + "];\n"; // by index: `skip n` moves the index
		push();
		for (size_t i = 0; i < f->loopVars.size(); i++) {
			TypeP want = dt->args[f->loopVars.size() == 1 ? 0 : i];
			if (f->varStys[i] != want && cppT(f->varStys[i]) != cppT(want)) unsup("dict loop variable type", f->line, f->col);
			VarInfo &vi = declare(f->loopVars[i], kindOf(want), false, f->line, f->col, want);
			if (vi.boxed && (kindOf(want) != K::S || (cellVals && f->loopVars.size() == 2 && i == 1) || (dictRef && i == 1))) unsup("dict loop variable that is put in a list", f->line, f->col);
			if (cellVals && f->loopVars.size() == 2 && i == 1) { // the list the dict holds (the snapshot keeps the cell)
				out += I + "        " + cppT(want) + (dictRef ? " &" : " ") + vi.cpp + " = *" + kv + ".second;\n";
				continue;
			}
			if (dictRef && i == 1) {
				vi.refElem = true;
				vi.refSink = kindOf(dt->args[0]) == K::S ? "ys::S_DVALS" : "ys::S_DVALI";
				out += I + "        " + cppT(want) + " &" + vi.cpp + " = ys::dat(" + c.c + ", " + kv + ".first, " + std::to_string(f->line) + ", " + std::to_string(f->col) + ");\n";
				continue;
			}
			if (vi.boxed) { out += I + "        auto " + vi.cpp + " = ys::mkc<std::string>(" + kv + (f->loopVars.size() == 1 || i == 0 ? ".first" : ".second") + ");\n"; continue; } // a string that a list element may share is a cell
			{
				std::string el = "ys::unkey(" + kv + (f->loopVars.size() == 1 || i == 0 ? ".first" : ".second") + ")";
				if (f->loopVars.size() == 2 && i == 1 && kindOf(want) == K::O && loopMarks(f, want)) el = markElem(f->collections[0], el); // the values of a const dict are const
				out += I + "        " + cppT(want) + " " + vi.cpp + " = " + el + ";\n";
			}
		}
		loops.push_back({dii + " += "});
		bodyOf(f, out, d + 2);
		loops.pop_back();
		pop();
		out += I + "    }\n" + I + "}\n";
		return;
	}
	if (f->loopVars.size() == 2 && f->collections.size() == 1 && f->varStys.size() == 2 && std::find(f->isRef.begin(), f->isRef.end(), true) == f->isRef.end() && f->collections[0]->type == ExprType::CALL) {
		// `for i, x in enumerate(xs)`, also in a comprehension: the VM walks a list of pairs that hold the elements themselves; here a copy of xs (or xs itself while nothing can change it) is walked by index
		auto *ce = static_cast<CallExpr *>(f->collections[0]);
		double from = 0;
		Expr *src = ce->name == "enumerate" && !ce->callee && ce->res && ce->res->kind == Resolved::Builtin && (ce->args.size() == 1 || (ce->args.size() == 2 && litNum(ce->args[1], from) && std::fabs(from) < 9007199254740992.0)) ? ce->args[0] : nullptr;
		const K sk = src && src->sty ? kindOf(src->sty) : K::X;
		const bool nums = isList(sk) || sk == K::LX, comp = compBodies.count(f) != 0;
		TypeP et = sk == K::S ? f->varStys[1] : (sk == K::LO || sk == K::G || nums) && src->sty->args.size() == 1 ? src->sty->args[0] : nullptr;
		if (et && !bigT(et) && kindOf(f->varStys[0]) == K::I && kindOf(f->varStys[1]) == kindOf(et) && cppT(f->varStys[1]) == cppT(et)) {
			Em c = ex(src);
			if (c.k != sk) unsup("enumerate over this value", f->line, f->col);
			std::string cc = tmp();
			const std::string ii = tmp("pos");
			out += I + "{\n";
			bool leaveRef = false;
			const bool still = sk == K::LO ? loopElemStable(f, src) : sk != K::S && proofsOn && partsStay(f, et, src->sty); // nothing the rounds run can change the list or an element
			const bool leaves = sk == K::LO && !still && loopLeaves(f, src, leaveRef); // the loop is left at once after any change
			if ((still || leaves) && (src->type == ExprType::VAR || loopList(f, src, I + "    ", out, c))) cc = c.c;
			else out += I + "    " + (sk == K::S ? "const std::string" : cppK(c.k, c.ty)) + " " + cc + " = " + c.c + ";\n";
			out += I + "    for (size_t " + ii + " = 0; " + ii + " < " + cc + ".size(); ++" + ii + ") {\n";
			push();
			VarInfo &vi = declare(f->loopVars[0], K::I, false, f->line, f->col, f->varStys[0]);
			if (vi.boxed) unsup("loop variable that is put in a list", f->line, f->col);
			out += I + "        long long " + vi.cpp + " = (long long)" + ii + (from != 0 ? " + " + std::to_string((long long)from) : "") + ";\n";
			VarInfo &vx = declare(f->loopVars[1], kindOf(et), false, f->line, f->col, nums || sk == K::S ? nullptr : et);
			const std::string at = cc + "[" + ii + "]";
			if (sk == K::LO) out += I + "        " + ((still || leaveRef) && !loopMarks(f, et) ? "const " + cppT(et) + " &" : cppT(et) + " ") + vx.cpp + " = " + (loopMarks(f, et) ? markElem(src, at) : at) + ";\n";
			else if (nums || sk == K::S) {
				if (vx.boxed) unsup("loop variable that is put in a list", f->line, f->col);
				out += I + "        " + (sk == K::S ? "std::string " + vx.cpp + "(1, " + at + ")" : cppT(et) + " " + vx.cpp + " = " + (sk == K::LB ? "(bool)" : "") + at) + ";\n";
			} else if (vx.boxed) out += I + "        auto " + vx.cpp + " = ys::mkc<" + cppT(et) + ">(ys::dr(" + at + "));\n";
			else {
				const bool same = comp ? still : !reassigns(f->body, f->loopVars[1]) && (readsOnly(f) || (proofsOn && cellsStay(f, f->loopVars[1], et, src->sty)));
				const std::string held = same || comp || vx.capBoxed || !holdsCell(f, f->loopVars[1], et) ? std::string() : tmp("held");
				if (!held.empty()) out += I + "        const auto " + held + " = " + at + ";\n";
				out += I + "        " + cppT(et) + (same || !held.empty() ? " &" : " ") + vx.cpp + " = ys::dr(" + (held.empty() ? at : held) + ");\n";
			}
			loops.push_back({ii + " += "});
			bodyOf(f, out, d + 2);
			loops.pop_back();
			pop();
			out += I + "    }\n" + I + "}\n";
			return;
		}
	}
	if (f->collections.size() == 1 && f->loopVars.size() >= 2 && f->collections[0]->sty && kindOf(f->collections[0]->sty) == K::G && (kindOf(f->collections[0]->sty->args[0]) == K::T || (kindOf(f->collections[0]->sty->args[0]) == K::TO && !(f->collections[0]->type == ExprType::CALL && static_cast<CallExpr *>(f->collections[0])->name == "enumerate")))) { // (enumerate over objects: the loop further down)
		// `for a, b in list_of_tuples`: the variables are copies of the elements of the tuple
		if (!f->isRef.empty() && f->isRef[0]) unsup("for with a reference variable", f->line, f->col);
		Expr *col = f->collections[0];
		Em c = ex(col);
		TypeP et = c.ty->args[0];
		if (et->args.size() != f->loopVars.size() || f->varStys.size() != f->loopVars.size()) unsup("unpacking loop shape", f->line, f->col);
		bool plainVar = col->type == ExprType::VAR && readsOnly(f); // the VM takes the pairs apart before the first round: nothing the body does to the list shows
		if (VarInfo *lv = !plainVar && col->type == ExprType::VAR ? find(static_cast<VarExpr *>(col)->name) : nullptr) {
			const std::string &n = static_cast<VarExpr *>(col)->name, t = cppT(c.ty);
			const Eff e = bodyEff(f);
			plainVar = !(lv->global || lv->boxed || lv->isAlias || lv->viaRef || lv->capBoxed || lv->dyn || lv->eref || refNames.count(n) || mutatedNames(f->body).count(n) || reassigns(f->body, n) || e.all || e.refT.count(t) || e.t.count(t));
		}
		std::string ii = tmp(), cc = tmp(), tt = tmp();
		out += I + "{\n";
		std::string ref = plainVar ? c.c : cc;
		const bool once = !plainVar && kindOf(et) == K::T && !compBodies.count(f) && constCellList(col); // the variables are copies: nothing can change the list, so it is built once
		// a literal list of tuples of numbers that is only read: a constexpr array of plain values, no cells and no guard variable
		std::string arr;
		if (once && col->type == ExprType::LIST && kindOf(et) == K::T && cppT(et).find("ys::") == std::string::npos && cppT(et).find("std::string") == std::string::npos) {
			bool ok = true;
			for (Expr *x : static_cast<ListExpr *>(col)->elements) { // the text of each tuple must be a plain brace list
				const std::string t = x->type == ExprType::TUPLE ? ex(x).c : std::string("ys::");
				if (t.find("ys::") != std::string::npos || t.find("std::string") != std::string::npos || t.compare(0, 11, "std::tuple<") != 0) { ok = false; break; }
				arr += (arr.empty() ? "" : ", ") + t;
			}
			if (!ok || static_cast<ListExpr *>(col)->elements.size() > 64) arr.clear();
		}
		if (!arr.empty()) out += I + "    static constexpr " + cppT(et) + " " + cc + "[" + std::to_string(static_cast<ListExpr *>(col)->elements.size()) + "] = {" + arr + "};\n";
		else if (!plainVar) out += I + "    " + (once ? "static const " : "") + cppK(c.k, c.ty) + " " + cc + " = " + c.c + ";\n";
		out += I + "    for (size_t " + ii + " = 0; " + ii + " < " + (arr.empty() ? ref + ".size()" : std::to_string(static_cast<ListExpr *>(col)->elements.size())) + "; ++" + ii + ") {\n";
		const bool hold = !once && kindOf(et) == K::T && !gSpawnTicks && !compBodies.count(f); // the list is a copy, or nothing changes it: its cells stay, and a tuple never changes
		out += I + "        " + (once || hold ? "const auto &" : cppT(et) + " ") + tt + " = " + (arr.empty() ? "ys::dr(" + ref + "[" + ii + "])" : ref + "[" + ii + "]") + ";\n";
		push();
		for (size_t i = 0; i < f->loopVars.size(); i++) {
			TypeP want = et->args[i];
			if (f->varStys[i] != want && cppT(f->varStys[i]) != cppT(want)) unsup("unpacking loop variable type", f->line, f->col);
			VarInfo &vi = declare(f->loopVars[i], kindOf(want), false, f->line, f->col, want);
			if (vi.boxed) unsup("loop variable that is put in a list", f->line, f->col);
			if (kindOf(et) == K::TO) out += I + "        " + cppT(want) + " " + vi.cpp + " = " + (kindOf(want) == K::O && loopMarks(f, want) ? markElem(col, "ys::tget<" + std::to_string(i) + ">(" + tt + ")") : "ys::tget<" + std::to_string(i) + ">(" + tt + ")") + ";\n";
			else {
				const bool part = (hold || once) && kindOf(want) == K::S && !vi.capBoxed && holdsPart(f, f->loopVars[i]);
				out += I + "        " + (part ? "const " + cppT(want) + " &" : cppT(want) + " ") + vi.cpp + " = std::get<" + std::to_string(i) + ">(" + tt + ");\n";
			}
		}
		loops.push_back({ii + " += "});
		bodyOf(f, out, d + 2);
		loops.pop_back();
		pop();
		out += I + "    }\n" + I + "}\n";
		return;
	}
	if (f->collections.size() == 1 && f->loopVars.size() == 1 && f->collections[0]->sty && kindOf(f->collections[0]->sty) == K::T) { // `for x in tuple`: the elements all have the loop variable's type
		// S24: the VM makes the variable of `for @v in <tuple>` a const copy: a read is a read, a write raises ConstError
		bool tupRef = !f->isRef.empty() && f->isRef[0];
		if (tupRef) {
			K ek = f->varStys.empty() ? K::X : kindOf(f->varStys[0]);
			if (!(ek == K::I || ek == K::F || ek == K::B) || bigT(f->varStys[0]) || (f->varStys[0] && f->varStys[0]->k == TK::Union) || isConstName(f->loopVars[0]) || !constRefUsesOk(f->loopVars[0], ek)) unsup("for with a reference variable", f->line, f->col);
		}
		Em c = ex(f->collections[0]);
		if (c.ty && c.ty->args.empty()) unsup("loop over an empty tuple", f->line, f->col); // LT2
		TypeP want = f->varStys.empty() ? nullptr : f->varStys[0];
		for (auto *a : c.ty->args) if (!want || cppT(a) != cppT(want)) unsup("loop over a tuple with elements of different types", f->line, f->col);
		std::string ii = tmp(), cc = tmp();
		out += I + "{\n" + I + "    auto " + cc + " = ys::tarr(" + c.c + ");\n";
		out += I + "    for (size_t " + ii + " = 0; " + ii + " < " + cc + ".size(); ++" + ii + ") {\n";
		push();
		VarInfo &vi = declare(f->loopVars[0], kindOf(want), false, f->line, f->col, want);
		if (vi.boxed) unsup("loop variable that is put in a list", f->line, f->col);
		if (tupRef) { vi.constRef = true; vi.constMsg = "Cannot assign to const variable"; }
		out += I + "        " + cppT(want) + " " + vi.cpp + " = " + cc + "[" + ii + "];\n";
		loops.push_back({ii + " += "});
		bodyOf(f, out, d + 2);
		loops.pop_back();
		pop();
		out += I + "    }\n" + I + "}\n";
		return;
	}
	if (f->collections.size() >= 2) {
		// `for a, b in xs, ys`: by index; the lengths of all collections are tested at EVERY step, so a body that changes one of them changes the count
		// of rounds (probed: docs/strict-mode-log-s13.md). Lists of scalars / strings / objects and strings; a list the body reassigns is refused.
		if (f->loopVars.size() != f->collections.size() || f->varStys.size() != f->loopVars.size()) unsup("for over several collections with another number of variables", f->line, f->col);
		// S20: `for @a, @b in xs, ys`: a reference variable over a local list of scalars that the body never mentions is the element itself
		std::set<std::string> refCols;
		for (size_t i = 0; i < f->isRef.size(); i++) if (f->isRef[i]) {
			Expr *rc = f->collections[i];
			K rk = rc->sty ? kindOf(rc->sty) : K::X;
			if (!(rc->type == ExprType::VAR || rc->type == ExprType::LIST) || !(rk == K::LI || rk == K::LF || rk == K::LB)) unsup("for with a reference variable", f->line, f->col);
			if (rc->type == ExprType::LIST) continue; // a literal list is a temporary of the loop: nothing else can see its elements
			const std::string &rn = static_cast<VarExpr *>(rc)->name;
			VarInfo *cv = find(rn);
			if (!cv || cv->global || cv->boxed || cv->isAlias || cv->eref || !cv->gcnt.empty()) unsup("reference loop over a global or shared list", f->line, f->col);
			bool mentioned = false;
			visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == rn) mentioned = true; });
			if (mentioned) unsup("reference loop over a list that the body mentions", f->line, f->col);
			if (!cur || !cur->f || reassigns(cur->f->body, rn)) unsup("reference loop over a list that is reassigned or passed by reference in the function", f->line, f->col);
			for (size_t j = 0; j < f->collections.size(); j++)
				if (j != i && f->collections[j]->type == ExprType::VAR && static_cast<VarExpr *>(f->collections[j])->name == rn) unsup("reference loop over a list that is another collection of the loop", f->line, f->col);
			refCols.insert(rn);
		}
		if (compBodies.count(f)) unsup("comprehension over several collections", f->line, f->col);
		std::string ii = tmp("pos");
		out += I + "{\n";
		std::vector<std::string> refs, elems;
		std::vector<K> ks;
		std::string cond;
		std::vector<std::string> condv, lazyFill; // condv: one test per collection; lazyFill[i]: the function that advances the iterator object of collection i (the VM advances every round, not before the loop)
		bool anyLazy = false;
		std::vector<TypeP> ets;
		std::vector<std::string> rngStart(f->collections.size()), rngStep(f->collections.size()); // LT1: a range among the collections: counted, never built
		for (size_t i = 0; i < f->collections.size(); i++) {
			Expr *col = f->collections[i];
			{
				Expr *ra = nullptr, *rb = nullptr, *rs = nullptr;
				bool isRng = false, incl = false;
				if (col->type == ExprType::RANGE) {
					auto *r = static_cast<RangeExpr *>(col);
					if (!r->startInclusive) unsup("range with an open start", f->line, f->col);
					ra = r->start; rb = r->end; rs = r->step; incl = r->endInclusive; isRng = true;
				} else if (col->type == ExprType::CALL && static_cast<CallExpr *>(col)->res && static_cast<CallExpr *>(col)->res->kind == Resolved::Builtin && static_cast<CallExpr *>(col)->name == "range" && !(static_cast<CallExpr *>(col)->args.size() == 1 && static_cast<CallExpr *>(col)->args[0]->sty && static_cast<CallExpr *>(col)->args[0]->sty->k == TK::Class)) { // (`range(obj)` runs its __to_range__: an ordinary range value)
					auto *c = static_cast<CallExpr *>(col);
					for (auto *x : c->args) if (x->type == ExprType::BINARY && static_cast<BinExpr *>(x)->op == TokenType::COLON) unsup("named range argument", f->line, f->col);
					if (c->args.size() == 1) rb = c->args[0];
					else if (c->args.size() == 2) { ra = c->args[0]; rb = c->args[1]; }
					else if (c->args.size() == 3) { ra = c->args[0]; rb = c->args[1]; rs = c->args[2]; }
					else unsup("range arguments", f->line, f->col);
					isRng = true;
				}
				if (isRng) {
					if (kindOf(f->varStys[i]) != K::I || bigT(f->varStys[i]) || (i < f->isRef.size() && f->isRef[i])) unsup("range loop variable type", f->line, f->col);
					Sink sk{"ys::S_RANGE", "", col->line, col->col};
					std::string A = ra ? convE(ra, K::I, sk) : "0LL", B = convE(rb, K::I, sk), S = rs ? convE(rs, K::I, sk) : "1LL";
					std::string ia = tmp("start"), ib = tmp("stop"), is = tmp("step"), cn = tmp("count");
					out += I + "    long long " + ia + " = " + A + ", " + ib + " = " + B + ", " + is + " = " + S + ";\n";
					out += I + "    ys::range_check(" + ia + ", " + ib + ", " + is + ", " + std::to_string(col->line) + ", " + std::to_string(col->col) + (col->type == ExprType::RANGE ? "" : ", true") + ");\n";
					out += I + "    const long long " + cn + " = ys::range_count(" + ia + ", " + ib + ", " + is + ", " + (incl ? "true" : "false") + ");\n";
					rngStart[i] = ia; rngStep[i] = is;
					refs.push_back(cn);
					ks.push_back(K::I);
					ets.push_back(nullptr);
					condv.push_back(std::string("(long long)") + ii + " < " + cn);
					lazyFill.push_back("");
					continue;
				}
			}

			Em c = ex(col);
			lazyFill.push_back("");

			bool plainVar = col->type == ExprType::VAR;
			if (plainVar && reassigns(f->body, static_cast<VarExpr *>(col)->name)) unsup("loop over a list the body reassigns", f->line, f->col);
			bool lazyIt = false;
			if (c.k == K::O) {
				if (travIter(col, f->line, f->col, I + "    ", out, c, &lazyFill.back())) lazyIt = anyLazy = true;
				else { // 8J: a __traverse__ that builds a fresh list: the loop runs over the list the call returns (evaluated once, here)
					const SType *ct = classOfType(col->sty);
					FuncStmt *tf = ct && classes.count(ct->name) ? findDunder(&classes[ct->name], "__traverse__") : nullptr;
					if (!tf || !fns.count(tf) || !tf->params.empty() || descDefines(&classes[ct->name], "__traverse__") || !freshListReturns(tf) || mayBeNull(col) || !tf->retSty) unsup("for over several collections of this type", f->line, f->col);
					K rk = kindOf(tf->retSty);
					if (!(isList(rk) || rk == K::G) || bigT(tf->retSty->args.empty() ? nullptr : tf->retSty->args[0])) unsup("__traverse__ result of this type", f->line, f->col);
					FnInfo &tfi = fns[tf];
					Em call = bindCall(tfi, {}, f->line, f->col, objRef(col), tfi.cpp, tfi.ret);
					std::string lv = tmp();
					out += I + "    " + cppT(tf->retSty) + " " + lv + " = " + call.c + ";\n";
					c = Em{lv, rk, false, tf->retSty};
				}
				plainVar = lazyIt; // the list an iterator object fills as the loop goes is read in place
			}
			if (c.k == K::S) {
				if (plainVar && mutatedNames(f->body).count(static_cast<VarExpr *>(col)->name) && !strPlainWrites(f->body, static_cast<VarExpr *>(col)->name)) unsup("loop over a string the body changes", f->line, f->col);
				plainVar = false;
			} else if (!(c.k == K::LI || c.k == K::LF || c.k == K::LB || c.k == K::LO || (c.k == K::G && !bigT(c.ty->args[0])))) unsup("for over several collections of this type", f->line, f->col);
			if (c.k != K::S && !lazyIt && !(i < f->isRef.size() && f->isRef[i]) && col->sty && kindOf(col->sty) != K::O && loopList(f, col, I + "    ", out, c)) plainVar = true;
			std::string ref = c.c;
			if (!plainVar) {
				ref = tmp();
				std::string lit = !(i < f->isRef.size() && f->isRef[i]) && (c.k == K::LI || c.k == K::LF) && col->type == ExprType::LIST ? litArray(c.c) : c.c; // sp12: a literal list of numbers walked once lives on the stack
				if (lit != c.c) out += I + "    const auto " + ref + " = " + lit + ";\n";
				else out += I + "    " + (c.k == K::S ? std::string(strLoopLive(f, col) ? "const std::string &" : "const std::string") : cppK(c.k, c.ty)) + " " + ref + " = " + c.c + ";\n";
			}
			refs.push_back(ref);
			ks.push_back(c.k);
			ets.push_back(c.k == K::G ? c.ty->args[0] : nullptr);
			condv.push_back(lazyIt ? lazyFill.back() + "(" + ii + ")" : ii + " < " + ref + ".size()");
		}
		if (!anyLazy) for (size_t i = 0; i < condv.size(); i++) cond += (i ? " && " : "") + condv[i];
		else { // the VM asks the collections in order each round: a list or range that has run out ends the round at once, an iterator object that has run out does not stop the ones after it
			cond = "[&]() { bool _v = true; ";
			for (size_t i = 0; i < condv.size(); i++) cond += lazyFill[i].empty() ? "if (!(" + condv[i] + ")) return false; " : "if (!" + condv[i] + ") _v = false; ";
			cond += "return _v; }()";
		}
		out += I + "    for (size_t " + ii + " = 0; " + cond + "; ++" + ii + ") {\n";
		push();
		for (size_t i = 0; i < f->loopVars.size(); i++) {
			K vk = kindOf(f->varStys[i]);
			const std::string ref = refs[i], at = ref + "[" + ii + "]";
			if (!rngStart[i].empty()) {
				VarInfo &vi = declare(f->loopVars[i], K::I, false, f->line, f->col, f->varStys[i]);
				if (vi.boxed) unsup("loop variable that is put in a list", f->line, f->col);
				out += I + "        long long " + vi.cpp + " = " + rngStart[i] + " + (long long)" + ii + " * " + rngStep[i] + ";\n";
				continue;
			}
			K want = ks[i] == K::S ? K::S : ks[i] == K::LO ? K::O : ks[i] == K::G ? kindOf(ets[i]) : elemOf(ks[i]);
			if (vk != want) unsup("list loop variable type", f->line, f->col);
			VarInfo &vi = declare(f->loopVars[i], vk, false, f->line, f->col, ks[i] == K::G ? ets[i] : ks[i] == K::LO ? f->varStys[i] : nullptr);
			if (vi.boxed) unsup("loop variable that is put in a list", f->line, f->col);
			if (ks[i] == K::S) out += I + "        std::string " + vi.cpp + "(1, " + at + ");\n";
			else if (ks[i] == K::G) out += I + "        " + cppT(ets[i]) + " " + vi.cpp + " = ys::dr(" + at + ");\n";
			else if (ks[i] == K::LO) out += I + "        " + cppT(f->varStys[i]) + " " + vi.cpp + " = " + (loopMarks(f, f->varStys[i]) ? markElem(f->collections[i], at) : at) + ";\n";
			else if (i < f->isRef.size() && f->isRef[i]) { vi.refElem = true; out += I + "        " + (vk == K::B ? std::string("ys::B8") : cppOf(vk)) + " &" + vi.cpp + " = " + at + ";\n"; }
			else out += I + "        " + cppOf(vk) + " " + vi.cpp + " = " + (vk == K::B ? "(bool)" : "") + at + ";\n";
		}
		loops.push_back({ii + " += "});
		bodyOf(f, out, d + 2);
		loops.pop_back();
		pop();
		out += I + "    }\n" + I + "}\n";
		return;
	}
	if (f->loopVars.size() != 1 || f->collections.size() != 1) unsup("for over several collections", f->line, f->col);
	// (a reference loop that is not the list shape was refused at the top)
	Expr *col = f->collections[0];
	K vk = kindOf(f->varStys.empty() ? nullptr : f->varStys[0]);
	const std::string &name = f->loopVars[0];
	Expr *a = nullptr, *b = nullptr, *st = nullptr;
	bool inclusive = false;
	if (col->type == ExprType::RANGE) {
		auto *r = static_cast<RangeExpr *>(col);
		if (!r->startInclusive) unsup("range with an open start", f->line, f->col);
		a = r->start; b = r->end; st = r->step; inclusive = r->endInclusive;
	} else if (col->type == ExprType::CALL && static_cast<CallExpr *>(col)->res && static_cast<CallExpr *>(col)->res->kind == Resolved::Builtin && static_cast<CallExpr *>(col)->name == "range" && !(static_cast<CallExpr *>(col)->args.size() == 1 && static_cast<CallExpr *>(col)->args[0]->sty && static_cast<CallExpr *>(col)->args[0]->sty->k == TK::Class)) { // (`range(obj)` runs its __to_range__: an ordinary range value)
		auto *c = static_cast<CallExpr *>(col);
		for (auto *x : c->args) if (x->type == ExprType::BINARY && static_cast<BinExpr *>(x)->op == TokenType::COLON) unsup("named range argument", f->line, f->col);
		if (c->args.size() == 1) b = c->args[0];
		else if (c->args.size() == 2) { a = c->args[0]; b = c->args[1]; }
		else if (c->args.size() == 3) { a = c->args[0]; b = c->args[1]; st = c->args[2]; }
		else unsup("range arguments", f->line, f->col);
	}
	// B8: lists and texts indexed by the loop variable itself, proved against the bounds once in front of the loop
	auto versionLists = [&](const std::string &lo, const std::string &hi, const std::string &ind, std::vector<const void *> &versioned) {
		if (!proofsOn) return;
		std::map<std::string, std::string> flagOf;
		visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) {
			auto it = rf.cand.find(x);
			if (x->type != ExprType::INDEX || it == rf.cand.end() || it->second.second != name) return;
			const std::string &ln = it->second.first;
			if (!flagOf.count(ln)) {
				VarInfo *lv = find(ln);
				if (!lv || lv->boxed || lv->dyn || lv->viaRef || lv->refElem || lv->borrowed || lv->eref || lv->isAlias || lv->cpp.empty() || !(lv->k == K::LI || lv->k == K::LF || lv->k == K::LB || lv->k == K::S)) { flagOf[ln] = ""; return; }
				std::string fl = tmp("fits");
				out += ind + "const bool " + fl + " = " + lo + " >= 0 && " + hi + " <= (long long)" + lv->cpp + ".size();\n";
				flagOf[ln] = fl;
			}
			if (flagOf[ln].empty()) return;
			verFlags[x] = flagOf[ln];
			versioned.push_back(x);
		});
	};
	if (b && vk != K::F) {
		if (vk != K::I) unsup("range loop variable type", f->line, f->col);
		Sink sk{"ys::S_RANGE", "", col->line, col->col};
		std::string A = a ? convE(a, K::I, sk) : "0LL", B = convE(b, K::I, sk), S = st ? convE(st, K::I, sk) : "1LL";
		bool shadowed = false; // `skip` moves the variable by hand; an inner binding of the same name is another variable
		visitStmts(f->body, [&](Stmt *inner) {
			if (inner->type == StmtType::SKIP && !sw::plainSkip(inner)) shadowed = true;
			if (inner->type == StmtType::LET && static_cast<LetStmt *>(inner)->name == name) shadowed = true;
			if (inner->type == StmtType::MULTI_LET) for (auto &n : static_cast<MultiLetStmt *>(inner)->names) if (n == name) shadowed = true;
			if (inner->type == StmtType::FOR_EACH) for (auto &n : static_cast<ForEachStmt *>(inner)->loopVars) if (n == name) shadowed = true;
			if (inner->type == StmtType::TRY) for (auto &c : static_cast<TryStmt *>(inner)->catches) if (c.binding == name) shadowed = true;
			if (inner->type == StmtType::FUNC) shadowed = true;
		}, [&](Expr *x) { if (x->type == ExprType::LAMBDA || x->type == ExprType::COMPREHENSION) shadowed = true; });
		// Readable form: `for (int64_t i = 0; i < n; ++i)` when nothing can change the bounds, the step is a literal and the body leaves the variable alone
		if (!shadowed && !reassigns(f->body, name) && !mutatedNames(f->body).count(name) && !boxedNames.count(name)) {
			double av = 0, bv = 0, sv = 1;
			bool aLit = litNum(a, av), bLit = litNum(b, bv), sLit = !st || litNum(st, sv);
			bool bVar = false;
			std::string bTxt;
			if (!bLit && b->type == ExprType::VAR && static_cast<VarExpr *>(b)->name != name && aLit) { // an int local nothing in the loop can change (refNames: a closure or a reference holds it)
				const std::string &bn = static_cast<VarExpr *>(b)->name;
				VarInfo *bi = find(bn);
				if (bi && bi->k == K::I && !bi->boxed && !bi->global && !bi->dyn && !bi->typedBig && !bi->viaRef && !bi->isAlias && !bi->eref && !bi->vref && !bi->capBoxed && !bi->borrowed && !bi->refElem && bi->alive.empty() && bi->gcnt.empty() && !bigT(bi->ty) && !bi->cpp.empty() && !refNames.count(bn) && !reassigns(f->body, bn) && !mutatedNames(f->body).count(bn)) { bVar = true; bTxt = bi->cpp; }
			}
			if (aLit && sLit && sv != 0 && (bLit || bVar)) {
				auto lit = [](double v) { return std::to_string((long long)v) + (v >= 2147483648.0 || v < -2147483648.0 ? "LL" : ""); };
				std::string Ai = lit(av), Bi = bLit ? lit(bv) : bTxt, Si = lit(std::fabs(sv));
				bool up = sv > 0;
				std::string cmp = up ? (inclusive ? " <= " : " < ") : (inclusive ? " >= " : " > ");
				std::string step = std::fabs(sv) == 1 ? (up ? "++" + std::string("$L$") : "--" + std::string("$L$")) : "$L$" + std::string(up ? " += " : " -= ") + Si;
				if (!bLit) { // a variable bound: the check can fail at run time
					out += I + "ys::range_check(" + Ai + ", " + Bi + ", " + (up ? "" : "-") + Si + ", " + std::to_string(col->line) + ", " + std::to_string(col->col) + (col->type == ExprType::RANGE ? "" : ", true") + ");\n";
				}
				std::vector<const void *> versioned;
				if (!st && !inclusive) versionLists(Ai, Bi, I, versioned);
				push();
				VarInfo &vi = declare(name, K::I, true, f->line, f->col);
				vi.bound = 9007199254740992.0;
				if (aLit && bLit) vi.bound = std::max(std::fabs(av), std::fabs(bv));
				std::string v = vi.cpp;
				const Room room = roomFor(f, "ys::range_count(" + Ai + ", " + Bi + ", " + (up ? "" : "-") + Si + ", " + (inclusive ? "true" : "false") + ")", literalTurns(f), Ai + ", " + v + ", " + Bi);
				for (const std::string &l : room.front) out += I + l;
				if (proofsOn) out += I + "#pragma GCC unroll 4\n";
				auto put = [&](std::string t) { for (size_t at; (at = t.find("$L$")) != std::string::npos;) t.replace(at, 3, v); return t; };
				out += I + "for (long long " + v + " = " + Ai + "; " + v + cmp + Bi + "; " + put(step) + ") {\n";
				loops.push_back({"", false, "", ""});
				bodyWithRoom(f, room, out, d + 1);
				loops.pop_back();
				for (const void *x : versioned) verFlags.erase(x);
				pop();
				out += I + "}\n";
				return;
			}
		}
		std::string ia = tmp("start"), ib = tmp("stop"), is = tmp("step"), ii = tmp("pos");
		out += I + "{\n";
		out += I + "    long long " + ia + " = " + A + ", " + ib + " = " + B + ", " + is + " = " + S + ";\n";
		out += I + "    ys::range_check(" + ia + ", " + ib + ", " + is + ", " + std::to_string(col->line) + ", " + std::to_string(col->col) + (col->type == ExprType::RANGE ? "" : ", true") + ");\n";
		const Room room = roomFor(f, "ys::range_count(" + ia + ", " + ib + ", " + is + ", " + (inclusive ? "true" : "false") + ")", HUGE_VAL, ia + ", " + ii + ", " + ib); // B7
		for (const std::string &l : room.front) out += I + "    " + l;
		std::string cmpPos = inclusive ? " <= " : " < ", cmpNeg = inclusive ? " >= " : " > ";
		std::string cond;
		auto *sn = st && st->type == ExprType::NUMBER ? static_cast<NumberExpr *>(st) : nullptr;
		if (!st || (sn && !sn->isFloat && sn->val > 0)) cond = ii + cmpPos + ib;
		else cond = "(" + is + " > 0 ? " + ii + cmpPos + ib + " : " + ii + cmpNeg + ib + ")";
		std::vector<const void *> versioned;
		if (!st && !inclusive && !shadowed && !reassigns(f->body, name)) versionLists(ia, ib, I + "    ", versioned);
		if (proofsOn) out += I + "    #pragma GCC unroll 4\n"; // 3b: measured -10..-27% instructions on counted loops with a small body, never a loss (docs/longtail.md)
		out += I + "    for (long long " + ii + " = " + ia + "; " + cond + "; " + ii + " += " + is + ") {\n";
		push();
		VarInfo &vi = declare(name, K::I, true, f->line, f->col);
		if (!reassigns(f->body, name)) {
			vi.bound = 9007199254740992.0;
			auto lit = [&](Expr *x, double dflt) { return !x ? dflt : (x->type == ExprType::NUMBER && !static_cast<NumberExpr *>(x)->isFloat) ? std::fabs(static_cast<NumberExpr *>(x)->val) : HUGE_VAL; };
			double lb = lit(a, 0), hb = lit(b, 0);
			if (std::isfinite(lb) && std::isfinite(hb)) vi.bound = std::max(lb, hb); // a literal range: the variable stays between its bounds
		}
		out += I + "        long long " + vi.cpp + " = " + ii + ";\n";
		loops.push_back({ii + " += " + is + " * ", false, "", ii + ", " + ia + ", " + is});
		bodyWithRoom(f, room, out, d + 2);
		loops.pop_back();
		for (const void *x : versioned) verFlags.erase(x);
		pop();
		out += I + "    }\n" + I + "}\n";
		return;
	}

	Em c = ex(col);

	if (jsonT(col->sty) && col->sty->k != TK::Json) { // for over a list[json] (the elements by position) or a dict[str, json] (its keys), read from the VM's value
		if (c.k != K::RG || refLoop || f->loopVars.size() != 1 || f->varStys.size() != 1) unsup("this loop over a json collection", f->line, f->col);
		const std::string li = tmp(), lc = tmp();
		const bool isD = col->sty->k == TK::Dict;
		out += I + "{\n" + I + "    const ys::V " + lc + " = " + (isD ? "ys::V::dict_keys(" + c.c + ")" : c.c) + ";\n";
		out += I + "    for (size_t " + li + " = 0; " + li + " < ys::V::len(" + lc + "); ++" + li + ") {\n";
		push();
		VarInfo &vi = declare(f->loopVars[0], isD ? K::S : K::RG, false, f->line, f->col, f->varStys[0]);
		out += I + "        " + (isD ? "std::string " : "ys::V ") + vi.cpp + " = " + (isD ? "ys::as_s(ys::V::at(" + lc + ", " + li + "))" : "ys::V::at(" + lc + ", " + li + ")") + ";\n";
		loops.push_back({li + " += "});
		bodyOf(f, out, d + 2);
		loops.pop_back();
		pop();
		out += I + "    }\n" + I + "}\n";
		return;
	}
	if (c.k == K::RG && col->sty && col->sty->k == TK::Class && col->sty->name == "file" && !refLoop && f->loopVars.size() == 1 && f->varStys.size() == 1 && kindOf(f->varStys[0]) == K::S) { // N3: `for line in f`: the VM's own fileLines (the rest of the file from the position, read at once)
		const std::string li = tmp(), lc = tmp();
		out += I + "{\n" + I + "    const ys::V " + lc + " = ys::file_lines(" + c.c + ", " + std::to_string(f->line) + ", " + std::to_string(f->col) + ");\n";
		out += I + "    for (size_t " + li + " = 0; " + li + " < ys::V::len(" + lc + "); ++" + li + ") {\n";
		push();
		VarInfo &vi = declare(f->loopVars[0], K::S, false, f->line, f->col, f->varStys[0]);
		out += I + "        std::string " + vi.cpp + " = ys::as_s(ys::V::at(" + lc + ", " + li + "));\n";
		loops.push_back({li + " += "});
		bodyOf(f, out, d + 2);
		loops.pop_back();
		pop();
		out += I + "    }\n" + I + "}\n";
		return;
	}
	if (libList(col->sty) && c.k == K::RG && !refLoop && f->loopVars.size() == 1 && f->varStys.size() == 1 && (libClassType(f->varStys[0]) || libValT(f->varStys[0]))) { // for over a list of library objects: the elements by position, as the VM reads them
		const std::string li = tmp(), lc = tmp();
		out += I + "{\n" + I + "    const ys::V " + lc + " = " + c.c + ";\n";
		out += I + "    for (size_t " + li + " = 0; " + li + " < ys::V::len(" + lc + "); ++" + li + ") {\n";
		push();
		VarInfo &vi = declare(f->loopVars[0], K::RG, false, f->line, f->col, f->varStys[0]);
		out += I + "        ys::V " + vi.cpp + " = ys::V::at(" + lc + ", " + li + ");\n";
		if (((!f->isConst.empty() && f->isConst[0]) || (gConstSrc.count(col) && !gConstMay.count(col))) && libClassType(f->varStys[0])) out += I + "        ys::set_const(" + vi.cpp + ");\n";
		loops.push_back({li + " += "});
		bodyOf(f, out, d + 2);
		loops.pop_back();
		pop();
		out += I + "    }\n" + I + "}\n";
		return;
	}
	if (c.k == K::RG && c.ty && c.ty->k == TK::Tuple && c.ty->flex && !refLoop) c = fromV("ys::call_func(\"list\", {" + c.c + "}, " + loc(col) + ")", tList(c.ty->args[0]), f->line, f->col); // a tuple never changes: the loop runs over its list
	std::string ii = tmp(), cc = tmp();
	std::string lazyDecl, lazyFill; // an iterator object (__traverse__ gives an object with __advance__): the loop advances it each round; lazyDecl goes in front of the loop
	bool lazyIt = false;
	bool livePlain = false; // the list is a field the loop reads in place (the VM iterates the list __traverse__ returned, which is that field's list)
	if (c.k == K::O) {
		// `for x in obj`: __traverse__ runs once; native only when its whole body is `return self.<field>` (a list field), with no effects and nobody overriding it
		const SType *ct = classOfType(col->sty);
		FuncStmt *tf = ct && classes.count(ct->name) ? findDunder(&classes[ct->name], "__traverse__") : nullptr;
		bool simpleTrav = tf && tf->params.empty() && tf->body.size() == 1 && tf->body[0]->type == StmtType::RETURN && !descDefines(&classes[ct->name], "__traverse__");
		if (simpleTrav) { Expr *r0 = static_cast<ReturnStmt *>(tf->body[0])->value; simpleTrav = r0 && r0->type == ExprType::GET && static_cast<GetExpr *>(r0)->object->type == ExprType::VAR && static_cast<VarExpr *>(static_cast<GetExpr *>(r0)->object)->name == "self"; }
		if (!simpleTrav && travIter(col, f->line, f->col, I + "    ", lazyDecl, c, &lazyFill)) { lazyIt = livePlain = true; goto travDone; }
		if (!simpleTrav) { // a body that builds a fresh list: the loop runs over the list the call returns (a copy nobody else holds), as the VM runs over its fresh list
			if (!tf|| !fns.count(tf) || !tf->params.empty() || !freshListReturns(tf) || mayBeNull(col)) unsup("loop over an object whose __traverse__ is not `return self.field` or a body that returns a fresh list", f->line, f->col);
			FnInfo &tfi = fns[tf];
			K rk = kindOf(tf->retSty);
			if (!tf->retSty || !(isList(rk) || rk == K::G || rk == K::LO || rk == K::LX) || bigT(tf->retSty->args.empty() ? nullptr : tf->retSty->args[0]) || !col->sty) unsup("__traverse__ result of this type", f->line, f->col);
			Em call = bindCall(tfi, {}, f->line, f->col, objRef(col), tfi.cpp, tfi.ret);
			std::string lv = tmp();
			out += I + cppT(tf->retSty) + " " + lv + " = " + call.c + ";\n"; // evaluated once, before the loop
			c = Em{lv, rk, false, tf->retSty};
			goto travDone;
		}
		{
		Expr *rv = static_cast<ReturnStmt *>(tf->body[0])->value;
		if (!rv || rv->type != ExprType::GET || static_cast<GetExpr *>(rv)->object->type != ExprType::VAR || static_cast<VarExpr *>(static_cast<GetExpr *>(rv)->object)->name != "self") unsup("loop over an object whose __traverse__ is not `return self.field`", f->line, f->col);
		const std::string fld = static_cast<GetExpr *>(rv)->name;
		if (mayBeNull(col)) unsup("loop over an object that may be None", f->line, f->col);
		bool wrote = false; // a body that assigns the field would leave the VM on the old list
		visitStmts(f->body, [&](Stmt *st2) { if (st2->type == StmtType::ASSIGN && static_cast<AssignStmt *>(st2)->target->type == ExprType::GET && static_cast<GetExpr *>(static_cast<AssignStmt *>(st2)->target)->name == fld) wrote = true; if (st2->type == StmtType::MULTI_ASSIGN) wrote = true; }, [&](Expr *) {});
		if (wrote) unsup("loop body that assigns the traversed field", f->line, f->col);
		K fk = kindOf(rv->sty);
		if (!(isList(fk) || fk == K::G)) unsup("__traverse__ field of this type", f->line, f->col);
		std::string objv = tmp();
		out += I + "auto " + objv + " = " + c.c + ";\n";
		if (trackedName(fld)) unsup("loop over a field that may be missing (constructor without super().__construct__)", f->line, f->col);
		c = Em{objv + "->" + FLD(fld) + fsfx(fld, rv->sty), fk, false, rv->sty};
		if (rebinds(bodyEff(f), rv, false) && pinsOn()) { // a call in the body gives the field a new list
			const std::string held = tmp("held");
			out += I + "ys::Pin " + held + "(" + c.c + ");\n";
			c.c = held + ".r()";
		}
		livePlain = true;
		}
		travDone:;
	}
	if (!livePlain && !rebindLoop) livePlain = loopList(f, col, I, out, c);
	// `for x in l` whose body only ever gives l a new value (`l = ...; break`): the VM stays on the list l held, which nothing changes: a copy of it
	const bool snap = [&] {
		if (col->type != ExprType::VAR || refLoop || rebindLoop) return false;
		const std::string &n = static_cast<VarExpr *>(col)->name;
		VarInfo *lv = find(n);
		if (!lv || lv->global || lv->boxed || lv->isAlias || lv->dyn || lv->eref || lv->capBoxed || lv->viaRef || lv->refElem || refNames.count(n) || !reassigns(f->body, n) || !strPlainWrites(f->body, n)) return false;
		bool plain = true;
		visitStmts(f->body, [&](Stmt *sub) { if (sub->type == StmtType::ASSIGN) { auto *asg = static_cast<AssignStmt *>(sub); if (asg->op != TokenType::ASSIGN && asg->target->type == ExprType::VAR && static_cast<VarExpr *>(asg->target)->name == n) plain = false; } }, [](Expr *) {});
		return plain;
	}();
	if (c.k == K::LO) {
		if (vk != K::O) unsup("list loop variable type", f->line, f->col);
		bool plainVar = (col->type == ExprType::VAR && !snap) || livePlain;
		if (col->type == ExprType::VAR && !snap && reassigns(f->body, static_cast<VarExpr *>(col)->name)) unsup("loop over a list the body reassigns", f->line, f->col);
		out += I + "{\n";
		std::string ref = plainVar ? c.c : cc;
		if (!plainVar) out += I + "    " + cppT(c.ty) + " " + cc + " = " + c.c + ";\n";
		const Room room = roomFor(f, "(int64_t)" + ref + ".size()", literalTurns(f), "0, " + ii + ", " + ref + ".size()", ref);
		for (const std::string &l : room.front) out += I + "    " + l;
		out += I + "    for (size_t " + ii + " = 0; " + ii + " < " + ref + ".size(); ++" + ii + ") {\n";
		push();
		VarInfo &vi = declare(name, vk, false, f->line, f->col, f->varStys[0]);
		{ auto hk = hookAt.find(col); const bool hooked = hk != hookAt.end() && hk->second == 3; // __copy__: the loop variable binds with the hook
		// a body that runs only handle-pure code leaves the list as it is, so the element stays alive and the loop variable can be a raw pointer
		bool walk = false;
		const bool marks = mayBeConst(f->varStys[0]) && (compBodies.count(f) || !loopReads(f)); // 27 Dec 2026: the variable keeps the element's const bit
		if (plainVar && !refLoop && !hooked && !marks && !compBodies.count(f) && cur && cur->f && cppT(f->varStys[0]).compare(0, 9, "ys::op<$c") == 0) {
			computePure();
			VarInfo *lv = find(static_cast<VarExpr *>(col)->name);
			std::set<std::string> noRefs;
			walk = lv && lv->k == K::LO && !lv->boxed && !lv->capBoxed && !lv->isAlias && pBlockOk && pBlockOk(f->body, cur->f, noRefs) && onlyWalkUses(f->body, name);
		}
		std::string elem = ref + "[" + ii + "]";
		if (marks && !refLoop) elem = gConstSrc.count(col) && !gConstMay.count(col) ? "ys::ctag(" + elem + ")" : ctagHeld(col, elem);
		if (walk) { vi.borrowed = true; std::string T = cppT(f->varStys[0]); out += I + "        " + T.substr(7, T.size() - 8) + " *" + vi.cpp + " = " + ref + "[" + ii + "].get();\n"; }
		else if (plainVar && !refLoop && !hooked && !marks && loopElemStable(f, col))
		out += I + "        const " + cppT(f->varStys[0]) + " &" + vi.cpp + " = " + elem + ";\n"; // speed/objects 2b: the slot itself, nothing in the body can change the list
		else
		out += I + "        " + cppT(f->varStys[0]) + (refLoop ? " &" : " ") + vi.cpp + " = " + (hooked ? "ys::hk_held(" + elem + ")" : elem) + ";\n"; } // a reference variable is the slot of the list
		loops.push_back({ii + " += "});
		bodyWithRoom(f, room, out, d + 2);
		loops.pop_back();
		pop();
		out += I + "    }\n" + I + "}\n";
		return;
	}
	if (c.k == K::LX) {
		TypeP et = c.ty->args[0];
		if (vk != K::FX || !f->varStys[0] || cppT(f->varStys[0]) != cppT(et)) unsup("list loop variable type", f->line, f->col);
		if (refLoop) unsup("reference loop over a list of fixed-width numbers", f->line, f->col);
		bool plainVar = col->type == ExprType::VAR;
		if (plainVar && (reassigns(f->body, static_cast<VarExpr *>(col)->name) || mutatedNames(f->body).count(static_cast<VarExpr *>(col)->name))) unsup("loop over a list the body changes", f->line, f->col);
		out += I + "{\n";
		std::string ref = plainVar ? c.c : cc;
		if (!plainVar) out += I + "    " + cppT(c.ty) + " " + cc + " = " + c.c + ";\n";
		out += I + "    for (size_t " + ii + " = 0; " + ii + " < " + ref + ".size(); ++" + ii + ") {\n";
		push();
		VarInfo &vi = declare(name, K::FX, false, f->line, f->col, et);
		out += I + "        " + cppT(et) + " " + vi.cpp + " = (" + cppT(et) + ")" + ref + "[" + ii + "];\n";
		loops.push_back({ii + " += "});
		bodyOf(f, out, d + 2);
		loops.pop_back();
		pop();
		out += I + "    }\n" + I + "}\n";
		return;
	}
	if (isList(c.k) || c.k == K::G) {
		TypeP elTy = c.k == K::G ? c.ty->args[0] : nullptr;
		if (vk != (c.k == K::G ? kindOf(elTy) : elemOf(c.k))) unsup("list loop variable type", f->line, f->col);
		bool plainVar = (col->type == ExprType::VAR && !snap) || livePlain;
		if (col->type == ExprType::VAR && plainVar && !rebindLoop && !lazyIt && reassigns(f->body, static_cast<VarExpr *>(col)->name)) unsup("loop over a list the body reassigns", f->line, f->col);
		out += I + "{\n" + lazyDecl;
		if (const std::string &t = tableOf(c, col); plainVar && !refLoop && !rebindLoop && !t.empty()) c.c = t;
		std::string ref = plainVar ? c.c : cc;
		if (rebindLoop) { // 8D: the loop runs over `*cur`; the first `l = ...` moves the old core into `holds` and cur follows it
			holdN = tmp(); curN = tmp();
			std::string V = "std::decay_t<decltype(" + c.c + ")>";
			out += I + "    std::vector<std::shared_ptr<" + V + ">> " + holdN + ";\n" + I + "    " + V + " *" + curN + " = &" + c.c + ";\n";
			for (Stmt *rs : rebindStmts) rebindHold[rs] = {holdN, curN, c.c, V};
			ref = "(*" + curN + ")";
		}
		std::string lit = !plainVar && !refLoop && !rebindLoop && (c.k == K::LI || c.k == K::LF) && col->type == ExprType::LIST ? litArray(c.c) : c.c; // sp12: a literal list of numbers walked once lives on the stack
		// a literal list of constants whose elements the body only reads: built once, and the variable names its element
		const bool once = !plainVar && !refLoop && !rebindLoop && !compBodies.count(f) && c.k == K::G && constCellList(col) && !boxedNames.count(name) && !reassigns(f->body, name) && !mutatedNames(f->body).count(name) && !refCaptured(name);
		if (!plainVar && lit != c.c) out += I + "    const auto " + cc + " = " + lit + ";\n";
		else if (!plainVar) out += I + "    " + (once ? "static const " : "") + cppK(c.k, c.ty) + " " + cc + " = " + c.c + ";\n";
		const Room room = lazyIt || rebindLoop || growLoop ? Room() : roomFor(f, "(int64_t)" + ref + ".size()", literalTurns(f), "0, " + ii + ", " + ref + ".size()", ref);
		for (const std::string &l : room.front) out += I + "    " + l;
		out += I + "    for (size_t " + ii + " = 0; " + (lazyIt ? lazyFill + "(" + ii + ")" : ii + " < " + ref + ".size()") + "; ++" + ii + ") {\n";
		push();
		VarInfo &vi = declare(name, vk, false, f->line, f->col, c.k == K::G ? elTy : nullptr);
		if (refLoop && c.k != K::G) vi.refElem = true;
		if (col->type == ExprType::LIST && vk == K::I && !reassigns(f->body, name)) { // a loop over a literal list of numbers: the variable stays within them
			double mx = 0;
			for (Expr *x : static_cast<ListExpr *>(col)->elements) mx = std::max(mx, x->type == ExprType::NUMBER ? std::fabs(static_cast<NumberExpr *>(x)->val) : (double)HUGE_VAL);
			vi.bound = mx;
		}
		if (c.k == K::G && bigT(elTy)) { // a bigint element: the variable holds a copy
			vi.dyn = true; vi.typedBig = true;
			if (vi.boxed) unsup("bigint loop variable that is put in a list", f->line, f->col);
			out += I + "        ys::IOwn " + vi.cpp + "(ys::num_I(*" + ref + "[" + ii + "]));\n";
			if (refLoop) out += I + "        ys::BigWB<std::decay_t<decltype(" + ref + ")>> " + vi.cpp + "_wb(" + ref + ", " + ii + ", " + vi.cpp + ");\n"; // the slot takes the variable's value when the round ends (skip, stop and errors too)
		} else if (c.k == K::G) {
			// the loop variable is a copy of the element (shallow for a list of lists)
			std::string T = cppT(elTy), val = "ys::dr(" + ref + "[" + ii + "])";
			if (refLoop) { // the variable is the slot of the list: `v = [..]` replaces the element, a change of the cell shows in the list
				vi.boxed = true;
				vi.isAlias = true;
				out += I + "        auto &" + vi.cpp + " = " + ref + "[" + ii + "];\n";
			} else
			if (compBodies.count(f)) { // a comprehension variable is the element itself (shared with the list)
				std::vector<Stmt *> parts;
				for (Expr *x : compParts[f]) if (x) parts.push_back(new ExprStmt(x));
				const bool calls = !readOnlyBody(parts);
				for (Stmt *p : parts) delete p;
				if (!vi.boxed && calls) { // a call may take the element out of the list: the round holds it
					const std::string held = tmp("held");
					out += I + "        auto " + held + " = " + ref + "[" + ii + "];\n" + I + "        auto &" + vi.cpp + " = ys::dr(" + held + ");\n";
				} else
				out += I + "        " + (vi.boxed ? "auto " + vi.cpp + " = " + ref + "[" + ii + "]" : "auto &" + vi.cpp + " = " + val) + ";\n";
			}
			else if (!vi.boxed && (once || (!reassigns(f->body, name) && (readsOnly(f) || (proofsOn && !refLoop && cellsStay(f, name, elTy, col->sty)))))) // nothing changes the list or the element while the body runs: the variable names the element
				out += I + "        auto &" + vi.cpp + " = " + val + ";\n";
			else if (!vi.boxed && !vi.capBoxed && holdsCell(f, name, elTy)) {
				const std::string held = tmp("held");
				out += I + "        const auto " + held + " = " + ref + "[" + ii + "];\n" + I + "        auto &" + vi.cpp + " = ys::dr(" + held + ");\n";
			} else
			out += I + "        " + (vi.boxed ? "auto " + vi.cpp + " = ys::mkc<" + T + ">(" + val + ")" : T + " " + vi.cpp + " = " + val) + ";\n";
		} else if (ergLoop) {
			vi.eref = true; vi.aliasOk = false; vi.refElem = false;
			const std::string &gc = find(static_cast<VarExpr *>(col)->name)->gcnt;
			out += I + "        ys::ERef<std::decay_t<decltype(" + ref + ")>> " + vi.cpp + "{" + gc + ", " + ii + ", " + gc + "->g};\n";
		} else if (growLoop) { // S24: the list may grow in the body (a C++ reference would dangle): the variable is the slot expression
			vi.cpp = "(" + ref + "[" + ii + "])";
		} else if (refLoop) { // the variable IS the element: a store writes the list (an int store that grows into a BigInt raises the list's TypeError)
			out += I + "        " + (vk == K::B ? "ys::B8" : cppOf(vk)) + " &" + vi.cpp + " = " + ref + "[" + ii + "];\n";
		} else
		out += I + "        " + cppOf(vk) + " " + vi.cpp + " = " + (vk == K::B ? "(bool)" : "") + ref + "[" + ii + "];\n";
		loops.push_back({ii + " += "});
		bodyWithRoom(f, room, out, d + 2);
		loops.pop_back();
		pop();
		out += I + "    }\n" + I + "}\n";
		return;
	}
	if (c.k == K::RG && c.ty && c.ty->k == TK::Bytes) { // a bytes: the loop reads the live object by position like the VM (the body may append)
		if (refLoop) unsup("reference loop over a bytes", f->line, f->col);
		if (vk != K::FX || !f->varStys[0]) unsup("bytes loop variable type", f->line, f->col);
		const bool u8 = cppT(f->varStys[0]) == "uint8_t";
		out += I + "{\n" + I + "    ys::V " + cc + " = " + c.c + ";\n";
		if (u8) out += I + "    const std::vector<uint8_t> *" + cc + "_d = ys::bytes_vp(" + cc + "); // (the object stays alive and is read by position, as the VM does; the body may append)\n";
		out += I + "    for (long long " + ii + " = 0; " + ii + " < " + (u8 ? "(long long)" + cc + "_d->size()" : "ys::bytes_len(" + cc + ")") + "; ++" + ii + ") {\n";
		push();
		VarInfo &vi = declare(name, K::FX, false, f->line, f->col, f->varStys[0]);
		out += I + "        " + cppT(f->varStys[0]) + " " + vi.cpp + " = " + (u8 ? "(*" + cc + "_d)[" + ii + "]" : "ys::fx::from_v<" + cppT(f->varStys[0]) + ">(ys::bytes_at(" + cc + ", " + ii + "))") + ";\n";
		loops.push_back({ii + " += "});
		bodyOf(f, out, d + 2);
		loops.pop_back();
		pop();
		out += I + "    }\n" + I + "}\n";
		return;
	}
	if (c.k == K::S) {
		if (vk != K::S) unsup("string loop variable type", f->line, f->col);
		if (col->type == ExprType::VAR && (reassigns(f->body, static_cast<VarExpr *>(col)->name) || mutatedNames(f->body).count(static_cast<VarExpr *>(col)->name)) && !strPlainWrites(f->body, static_cast<VarExpr *>(col)->name))
			unsup("loop over a string the body changes", f->line, f->col);
		out += I + "{\n";
		TempObj owner(*this, col);
		if (owner.obj) c.c = ex(col).c;
		out += I + "    " + owner.pre + "const std::string " + (strLoopLive(f, col) ? "&" : "") + cc + " = " + c.c + ";\n";
		out += I + "    for (size_t " + ii + " = 0; " + ii + " < " + cc + ".size(); ++" + ii + ") {\n";
		push();
		VarInfo &vi = declare(name, K::S, false, f->line, f->col);
		std::vector<Stmt *> seen = f->body;
		if (auto cp = compParts.find(f); cp != compParts.end()) for (Expr *x : cp->second) if (x) seen.push_back(new ExprStmt(x)); // `[c.upper() for c in s]` changes c
		if (vi.boxed) out += I + "        auto " + vi.cpp + " = ys::mkc<std::string>(std::string(1, " + cc + "[" + ii + "]));\n";
		else if (!vi.dyn && letterStays(seen, name) && staysInFrame(seen)) { // only the byte is kept; the text of it is made where one is needed
			out += I + "        const char " + vi.cpp + " = " + cc + "[" + ii + "];\n";
			vi.cpp = "ys::str_at1(" + vi.cpp + ")";
			vi.aliasOk = false;
		} else if (!vi.dyn && letterStays(seen, name)) out += I + "        const std::string &" + vi.cpp + " = ys::letter(" + cc + "[" + ii + "]);\n";
		else out += I + "        std::string " + vi.cpp + "(1, " + cc + "[" + ii + "]);\n";
		loops.push_back({ii + " += "});
		bodyOf(f, out, d + 2);
		loops.pop_back();
		pop();
		out += I + "    }\n" + I + "}\n";
		return;
	}
	if (c.k == K::RG && vk == K::NM && !refLoop && f->loopVars.size() == 1 && f->varStys.size() == 1 && col->type == ExprType::CALL && static_cast<CallExpr *>(col)->name == "range" && static_cast<CallExpr *>(col)->args.size() == 1
		&& static_cast<CallExpr *>(col)->args[0]->sty && static_cast<CallExpr *>(col)->args[0]->sty->k == TK::Class) { // D229: `for i in range(obj)`: the range comes from `__to_range__`, so int or float is known only at run time and the loop variable is `int | float`
		out += I + "{\n" + I + "    ys::RngInfo " + cc + " = ys::range_info(" + c.c + ");\n";
		out += I + "    for (size_t " + ii + " = 0;; ++" + ii + ") {\n";
		out += I + "        double " + cc + "c = " + cc + ".s + " + cc + ".st * (double)" + ii + ";\n";
		out += I + "        if (!(" + cc + ".st > 0 ? (" + cc + ".incl ? " + cc + "c <= " + cc + ".e : " + cc + "c < " + cc + ".e) : (" + cc + ".incl ? " + cc + "c >= " + cc + ".e : " + cc + "c > " + cc + ".e))) break;\n";
		push();
		VarInfo &vi = declare(name, K::NM, false, f->line, f->col, f->varStys[0]);
		out += I + "        ys::Num " + vi.cpp + " = " + cc + ".isF ? ys::Num(" + cc + "c) : ys::Num((int64_t)" + cc + "c);\n";
		loops.push_back({ii + " += "});
		bodyOf(f, out, d + 2);
		loops.pop_back();
		pop();
		out += I + "    }\n" + I + "}\n";
		return;
	}
	if (c.k == K::RG && (vk == K::I || vk == K::F) && !bigT(f->varStys[0]) && !(!f->isRef.empty() && f->isRef[0]) && rangeKnown(col)) {
		// LT2: a range held in a variable, or a range with a float in it (`range(0, 1, 0.25)`): the VM's own range value; round k has start + step * k (the VM's formula,
		// not a running sum) and the loop ends at the first value outside the bounds
		out += I + "{\n" + I + "    ys::RngInfo " + cc + " = ys::range_info(" + c.c + ");\n";
		out += I + "    for (size_t " + ii + " = 0;; ++" + ii + ") {\n";
		out += I + "        double " + cc + "c = " + cc + ".s + " + cc + ".st * (double)" + ii + ";\n";
		out += I + "        if (!(" + cc + ".st > 0 ? (" + cc + ".incl ? " + cc + "c <= " + cc + ".e : " + cc + "c < " + cc + ".e) : (" + cc + ".incl ? " + cc + "c >= " + cc + ".e : " + cc + "c > " + cc + ".e))) break;\n";
		push();
		VarInfo &vi = declare(name, vk, vk == K::I, f->line, f->col);
		out += I + "        " + (vk == K::I ? "long long " : "double ") + vi.cpp + " = " + (vk == K::I ? "(long long)" : "") + cc + "c;\n";
		loops.push_back({ii + " += "});
		bodyOf(f, out, d + 2);
		loops.pop_back();
		pop();
		out += I + "    }\n" + I + "}\n";
		return;
	}
	if (c.k == K::M && !refLoop && f->loopVars.size() == 1 && f->varStys.size() == 1) { // a matrix (D191): the variable is a copy of the row, the matrix is read live (its size cannot change)
		TypeP rt = c.ty->args[0];
		if (vk != kindOf(rt)) unsup("matrix loop variable type", f->line, f->col);
		TempObj owner(*this, col);
		if (owner.obj) c.c = ex(col).c;
		out += I + "{\n" + I + "    " + owner.pre + "auto &&" + cc + " = " + c.c + ";\n";
		out += I + "    for (size_t " + ii + " = 0; " + ii + " < " + cc + ".size(); ++" + ii + ") {\n";
		push();
		VarInfo &vi = declare(name, vk, false, f->line, f->col, rt);
		out += I + "        " + cppT(rt) + " " + vi.cpp + " = " + cc + "[" + ii + "];\n";
		loops.push_back({ii + " += "});
		bodyOf(f, out, d + 2);
		loops.pop_back();
		pop();
		out += I + "    }\n" + I + "}\n";
		return;
	}
	unsup("for over this type", f->line, f->col);
}

} // namespace ysemit
