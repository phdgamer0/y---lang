// Emitter calls: comprehensions, argument binding, class / function / lambda values, library calls, method calls.
// Part of the native backend emitter for `#mode=strict` files (see strict_emit_internal.hpp for the split).
#include "strict_emit_internal.hpp"

namespace ysemit {

// the text is one `ys::str_at1(...)` call and nothing else
bool isOneStrAt(const std::string &c) {
	static const char at[] = "ys::str_at1(";
	if (c.compare(0, sizeof at - 1, at) != 0 || c.back() != ')') return false;
	int depth = 0;
	for (size_t k = sizeof at - 2; k < c.size(); k++) {
		char ch = c[k];
		if (ch == '"' || ch == '\'') { char q = ch; for (k++; k < c.size() && c[k] != q; k++) if (c[k] == '\\') k++; continue; }
		if (ch == '(') depth++;
		else if (ch == ')' && --depth == 0) return k + 1 == c.size();
	}
	return false;
}
std::string oneCh(const std::string &c) { return isOneStrAt(c) ? "ys::str_ch(" + c.substr(sizeof "ys::str_at1(" - 1) : std::string(); }

Em Emitter::compExpr(CompExpr *c) {
	const bool jn0 = joinSepOn; // taken here: a comprehension inside this one's expressions is a plain list
	const std::string jsep = joinSepC;
	joinSepOn = false;
	joinSepC.clear();
	if (c->typeToken == TokenType::LPAREN && !c->valueExpr && c->sty && c->sty->k == TK::Tuple && c->sty->flex && c->sty->args.size() == 1) { // `(x for ...)`: a tuple of any length, built as the list and held as the VM's tuple
		TypeP el = c->sty->args[0];
		if (!(el->k == TK::Int || el->k == TK::Float || el->k == TK::Bool || el->k == TK::Str) || bigT(el)) unsup("comprehension of type " + c->sty->str(), c->line, c->col);
		TypeP saved = c->sty;
		c->typeToken = TokenType::LBRACKET;
		c->sty = tList(el);
		Em r = compExpr(c);
		c->typeToken = TokenType::LPAREN;
		c->sty = saved;
		return Em{"ys::tup_from(" + r.c + ")", K::RG, false, saved};
	}
	if (c->typeToken != TokenType::LBRACKET && c->typeToken != TokenType::LBRACE) unsup("comprehension that is not a list, set or dict", c->line, c->col);
	K rk = kindOf(c->sty);
	const bool vmList = rk == K::RG && c->sty->k == TK::List && (jsonT(c->sty) || libList(c->sty)); // a list of json values or library objects: the VM's list, as for a literal
	if (c->typeToken == TokenType::LBRACE) { // `{k: v for ...}` is a dict, `{x for ...}` a set: both fill in iteration order (probed in docs/strict-mode-log-s8.md)
		if (rk != (c->valueExpr ? K::D : K::SE) || (rk == K::D && (bigT(c->sty->args[1]) || dictCell(c->sty->args[1]) || kindOf(c->sty->args[1]) == K::NM || kindOf(c->sty->args[1]) == K::U))) unsup("comprehension of type " + c->sty->str(), c->line, c->col);
	} else if (c->valueExpr || !(isList(rk) || rk == K::G || rk == K::LO || rk == K::LX || vmList)) unsup("comprehension of type " + c->sty->str(), c->line, c->col);
	struct Cl { std::string var; Expr *it; Expr *cond; };
	std::vector<Cl> cls;
	auto names = [](const std::string &v) {
		std::vector<std::string> r;
		std::string cur;
		for (char ch : v + ",") {
			if (ch == ',') { if (!cur.empty()) r.push_back(cur); cur.clear(); }
			else if (ch != ' ') cur += ch;
		}
		return r;
	};
	cls.push_back({c->varName, c->iterable, nullptr});
	if (c->filter) cls.push_back({"", nullptr, c->filter});
	for (auto &cl : c->rest) cls.push_back({cl.var, cl.iterable, cl.cond});
	size_t nv = 0;
	for (auto &cl : cls) if (!cl.var.empty()) nv += names(cl.var).size();
	if (c->varStys.size() != nv) unsup("comprehension variable types", c->line, c->col);
	std::string r = tmp();
	const bool jn = jn0 && rk == K::G && !c->valueExpr && c->typeToken == TokenType::LBRACKET && c->sty->args.size() == 1 && c->sty->args[0]->k == TK::Str && !bigT(c->sty->args[0]);
	std::string out = jn ? "\001 std::string " + r + "; bool " + r + "_f = true;\n" : vmList ? "\001 ys::V " + r + " = ys::V::newlist();\n" : "\001 " + (rk == K::LX ? cppT(c->sty) : cppK(rk, c->sty)) + " " + r + ";\n";
	bool ovf = false;
	std::string fill = tmp("fill");
	auto filled = [&](const std::string &list, const std::string &loops) { const std::string n = compSize(c); return "    {\n        ys::Filler " + fill + "(" + list + ", " + (n.empty() ? "0" : n) + ");\n" + loops + "    }\n"; };
	Sink dsk{"ys::S_TYPED", "", c->line, c->col};
	// the loops, from the outside in; the innermost body pushes the element
	std::function<void(size_t, size_t, std::string &, int)> gen = [&](size_t i, size_t vi, std::string &o, int d) {
		if (i == cls.size()) {
			if (rk == K::D) { // the key is evaluated first, then the value; the store is `d[k] = v`
				TypeP kt = c->sty->args[0], vt = c->sty->args[1];
				keyKeepsText(c->expression, {c->valueExpr});
				Em k = ex(c->expression), v = ex(c->valueExpr);
				if ((k.big && !safeInt(c->expression)) || (v.big && !safeInt(c->valueExpr))) unsup("dict comprehension with an int expression that can overflow", c->line, c->col);
				std::string tk = tmp(), tv = tmp();
				o += ind(d) + "{ " + cppT(kt) + " " + tk + " = " + conv(k, kindOf(kt), dsk, c->line, c->col) + "; " + cppT(vt) + " " + tv + " = " + ctagIf(c->valueExpr, conv(v, kindOf(vt), dsk, c->line, c->col)) + "; " + r + "[std::move(" + tk + ")] = std::move(" + tv + "); }\n";
			} else if (rk == K::SE) {
				Em k = ex(c->expression);
				if (k.big && !safeInt(c->expression)) unsup("set comprehension with an int expression that can overflow", c->line, c->col);
				o += ind(d) + r + ".insert(" + conv(k, kindOf(c->sty->args[0]), dsk, c->line, c->col) + ");\n";
			} else if (vmList) {
				Em v = ex(c->expression);
				if (v.big && !safeInt(c->expression)) unsup("list comprehension of json with an int expression that can overflow", c->line, c->col);
				o += ind(d) + "ys::V::push(" + r + ", " + vOf(v, c->line, c->col) + ");\n";
			} else if (rk == K::LO) {
				Sink sk{"ys::S_ELEM", "", c->line, c->col};
				o += ind(d) + fill + ".put(" + convO(c->expression, sk) + ");\n"; // D190: with its const mark
			} else if (jn) {
				Sink sk{"ys::S_ELEM", "", c->line, c->col};
				std::string v = convE(c->expression, K::S, sk);
				const std::string tw = wrTwin(c->expression, v, r + "_w");
				o += ind(d) + "{ if (!" + r + "_f) " + r + "_w.put(" + jsep + "); " + r + "_f = false; " + (tw.empty() ? wrAppend(r + "_w", v) : tw) + "; }\n"; // (v runs after the separator is added: only an error can tell, and then the string is dropped)
			} else if (rk == K::G) {
				o += ind(d) + fill + ".put(" + handle(c->expression, c->sty->args[0]) + ");\n";
			} else if (rk == K::LX) {
				Sink sk{"ys::S_ELEM", "", c->line, c->col};
				o += ind(d) + fill + ".put(" + convE(c->expression, K::FX, sk, c->sty->args[0]) + ");\n";
			} else {
				K ek = elemOf(rk);
				Sink sk{"ys::S_ELEM", "", c->line, c->col};
				if (ek == K::I) {
					Em ee = ex(c->expression);
					if (ee.big && !safeInt(c->expression)) {
						if (compFast) { // typed fast pass: an overflow throws ys::CompOvf and the whole comprehension is redone with BigInts
							Sink fsk{"ys::S_COMP", "", c->line, c->col};
							o += ind(d) + fill + ".put(" + convE(c->expression, K::I, fsk) + ");\n";
							return;
						}
						if (c != compSinkExpr) unsup("comprehension with an int expression that can overflow (the VM keeps the BigInt in an untyped list)", c->expression->line, c->expression->col);
						ovf = true; // the list holds ys::I: patched in where it is declared and returned
						o += ind(d) + r + ".push_back(" + ee.c + ");\n";
						return;
					}
				}
				std::string v = convE(c->expression, ek, sk);
				o += ind(d) + fill + ".put(" + (ek == K::B ? "(ys::B8)(" + v + ")" : v) + ");\n";
			}
			return;
		}
		if (cls[i].var.empty()) {
			o += ind(d) + "if (" + condOf(cls[i].cond) + ") {\n";
			gen(i + 1, vi, o, d + 1);
			o += ind(d) + "}\n";
			return;
		}
		std::vector<std::string> vn = names(cls[i].var);
		auto *f = new ForEachStmt(vn, {cls[i].it}, {});
		f->line = c->line; f->col = c->col;
		f->varStys.assign(c->varStys.begin() + vi, c->varStys.begin() + vi + vn.size());
		size_t nvn = vn.size();
		compBodies[f] = [&, i, vi, nvn](std::string &o2, int d2) { gen(i + 1, vi + nvn, o2, d2); };
		{ // what runs inside this loop
			std::vector<Expr *> &in = compParts[f];
			in = {c->expression, c->valueExpr};
			for (size_t j = i + 1; j < cls.size(); j++) { in.push_back(cls[j].it); in.push_back(cls[j].cond); }
		}
		forEach(f, o, d);
		compParts.erase(f);
		compBodies.erase(f);
		delete f;
	};
	gen(0, 0, out, 1);
	if (ovf && !compSinkPrint && !compSinkSum && !getenv("YS_NO_PROOFS") && compPure(c)) {
		// Perf 1: the typed vector<i64> is filled with checked arithmetic (reserved when the size is known); the first overflow throws ys::CompOvf
		// and the same loops run again with BigInts (the old code), so the error text of the VM is kept. The expressions have no calls, so running them twice is invisible.
		std::string decl = "\001 " + cppK(rk, c->sty) + " " + r + ";\n";
		std::string slowBody = out.substr(decl.size()), slowVar = r;
		std::string fv = tmp(), fo;
		r = fv;
		compFast = true;
		gen(0, 0, fo, 2);
		compFast = false;
		return Em{"\001 std::vector<long long> " + fv + ";\n    try {\n" + filled(fv, fo) + "    } catch (const ys::CompOvf &) {\n        std::vector<ys::I> " + slowVar + ";\n" + slowBody + "        return ys::comp_li(std::move(" + slowVar + "), " + quote(compSinkPre) + ", " + std::to_string(compSinkLine) + ", " + std::to_string(compSinkCol) + ");\n    }\n    " + fv + "; })", rk, false, c->sty};
	}
	if (ovf) {
		std::string decl = "\001 " + cppK(rk, c->sty) + " " + r + ";\n";
		out = "\001 std::vector<ys::I> " + r + ";\n" + out.substr(decl.size());
		if (compSinkSum) { compSumDone = true; return Em{out + "ys::sum_vi(" + r + "); })", K::I, true}; }
		if (compSinkPrint) return Em{out + "ys::fmt_vi(" + r + "); })", K::S};
		return Em{out + "ys::comp_li(std::move(" + r + "), " + quote(compSinkPre) + ", " + std::to_string(compSinkLine) + ", " + std::to_string(compSinkCol) + "); })", rk, false, c->sty};
	}
	if (jn) {
		const std::string n = compSize(c); // (every element adds the separator and, mostly, a character or more)
		out.insert(out.find('\n') + 1, "    ys::Wr " + r + "_w(" + r + ", " + (n.empty() ? "0" : n + " * " + std::to_string(std::stoul(jsep.substr(jsep.rfind(' ') + 1)) + 1)) + ");\n");
		out += r + "_w.finish(); })";
		joinUsed = true;
		return Em{out, K::S, false, nullptr};
	}
	if ((isList(rk) || rk == K::G || rk == K::LO || rk == K::LX) && !c->valueExpr) {
		const size_t decl = out.find('\n') + 1;
		out = out.substr(0, decl) + filled(r, out.substr(decl));
	}
	out += r + "; })";
	return Em{out, rk, false, c->sty};
}

// a list of library objects or json values is the VM's own list and every native copy of the variable is the same list. It may grow in place when the variable is
// the only one that has it: a local that starts as a literal or a comprehension and is only read, looped over, given to a library or returned afterwards
bool Emitter::ownVmList(Expr *obj) {
	if (obj->type != ExprType::VAR || !cur || !cur->f) return false;
	const std::string &n = static_cast<VarExpr *>(obj)->name;
	auto is = [&](Expr *x) { return x && x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == n; };
	int lets = 0, seen = 0, fine = 0;
	bool ok = true;
	for (auto &p : cur->f->params) if (p.name == n) ok = false;
	std::set<const Expr *> lastUse; // the list is put into a literal of a `let` of the function's top level, and nothing mentions it after that statement: the VM's sharing cannot show
	{
		const auto &body = cur->f->body;
		auto mentions = [&](Stmt *st) { bool m = false; visitStmts({st}, [](Stmt *) {}, [&](Expr *x) { if (is(x)) m = true; }); return m; };
		size_t last = 0;
		for (size_t i = 0; i < body.size(); i++) if (mentions(body[i])) last = i;
		if (!body.empty() && body[last]->type == StmtType::LET && static_cast<LetStmt *>(body[last])->value) {
			Expr *v = static_cast<LetStmt *>(body[last])->value;
			if (v->type == ExprType::DICT) { for (auto &kv : static_cast<DictExpr *>(v)->items) if (is(kv.second)) lastUse.insert(kv.second); }
			else if (v->type == ExprType::LIST) { for (Expr *e : static_cast<ListExpr *>(v)->elements) if (is(e)) lastUse.insert(e); }
		}
	}
	visitStmts(cur->f->body, [&](Stmt *s) {
		if (s->type == StmtType::LET && static_cast<LetStmt *>(s)->name == n) {
			Expr *v = static_cast<LetStmt *>(s)->value;
			lets++;
			if (!v || (v->type != ExprType::LIST && v->type != ExprType::COMPREHENSION)) ok = false;
		} else if (s->type == StmtType::MULTI_LET) { for (auto &m : static_cast<MultiLetStmt *>(s)->names) if (m == n) ok = false; }
		else if (s->type == StmtType::FUNC) ok = false;
		else if (s->type == StmtType::RETURN && is(static_cast<ReturnStmt *>(s)->value)) fine++;
		else if (s->type == StmtType::FOR_EACH) {
			auto *fe = static_cast<ForEachStmt *>(s);
			for (auto &v : fe->loopVars) if (v == n) ok = false;
			for (Expr *c : fe->collections) if (is(c)) { fine++; if (mutatedNames(fe->body).count(n)) ok = false; }
		}
	}, [&](Expr *x) {
		if (is(x)) { seen++; if (lastUse.count(x)) fine++; }
		else if (x->type == ExprType::LAMBDA) ok = false;
		else if (x->type == ExprType::INDEX) fine += is(static_cast<IndexExpr *>(x)->base);
		else if (x->type == ExprType::CALL) { // (a function of the program may keep or return its parameter, which is a copy on the VM)
			if (x->res && x->res->kind == Resolved::Builtin) for (Expr *a : static_cast<CallExpr *>(x)->args) fine += is(a);
		}
		else if (x->type == ExprType::METHOD_CALL) {
			fine += is(static_cast<MethodCallExpr *>(x)->object);
			const TypeP o = static_cast<MethodCallExpr *>(x)->object->sty;
			if (o && ((o->k == TK::Module && o->name.compare(0, 5, "file:") != 0) || (o->k == TK::ClassObj && !classes.count(o->name)) || libClassType(o))) for (Expr *a : static_cast<MethodCallExpr *>(x)->args) fine += is(a); // (`ys.append(xs)` would share it)
		}
	});
	return ok && lets == 1 && seen == fine;
}

// a function that computes a value from its arguments and its own locals: no output, no throw, no call of a user function, no change of a global or of what an argument holds. Its call can be
// made where its result is needed (a default value `= empty_grid()`) with the same result and the same effects as the VM's call at that point
bool Emitter::onlyOwnWork(const FuncStmt *f) {
	if (!f || f->hasCaptures || !f->captures.empty() || f->isCached) return false;
	for (auto &p : f->params) if (p.mode != CopyMode::SHALLOW || p.isVariadic || p.isKwargs) return false;
	static const std::set<std::string> okFn = {"range", "length", "abs", "min", "max", "sum", "string", "int", "float", "bool"};
	std::set<std::string> locals;
	for (auto &p : f->params) locals.insert(p.name);
	bool ok = true;
	auto local = [&](Expr *x) { return x && x->type == ExprType::VAR && locals.count(static_cast<VarExpr *>(x)->name) > 0; };
	visitStmts(f->body, [&](Stmt *st) {
		switch (st->type) {
		case StmtType::LET: locals.insert(static_cast<LetStmt *>(st)->name); break;
		case StmtType::MULTI_LET: for (auto &n : static_cast<MultiLetStmt *>(st)->names) locals.insert(n); break;
		case StmtType::FOR_EACH: for (auto &n : static_cast<ForEachStmt *>(st)->loopVars) locals.insert(n); break;
		case StmtType::RETURN: case StmtType::IF: case StmtType::FOR: case StmtType::WHILE: case StmtType::ASSIGN: case StmtType::EXPR: case StmtType::BREAK: case StmtType::CONTINUE: break;
		default: ok = false;
		}
	}, [&](Expr *x) {
		switch (x->type) {
		case ExprType::LAMBDA: case ExprType::SPREAD: ok = false; break;
		case ExprType::CALL: { auto *c = static_cast<CallExpr *>(x); if (c->callee || !c->res || c->res->kind != Resolved::Builtin || !okFn.count(c->res->name)) ok = false; break; }
		case ExprType::METHOD_CALL: { auto *m = static_cast<MethodCallExpr *>(x); if (!m->res || m->res->kind != Resolved::BuiltinMethod || !local(m->object)) ok = false; break; }
		case ExprType::INC_DEC: if (!local(static_cast<IncDecExpr *>(x)->expr)) ok = false; break;
		default: break;
		}
	});
	if (!ok) return false;
	visitStmts(f->body, [&](Stmt *st) {
		if (st->type == StmtType::ASSIGN) { Expr *t = static_cast<AssignStmt *>(st)->target; while (t && t->type == ExprType::INDEX) t = static_cast<IndexExpr *>(t)->base; if (!local(t)) ok = false; }
	}, [](Expr *) {});
	return ok;
}


Em Emitter::bindCall(FnInfo &fi, const std::vector<Expr *> &cargs, int line, int col, const std::string &recv, const std::string &name, K retK) {
		auto named = [&](Expr *a) { return a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON; };
		Guard gd = guard; // taken before the arguments are emitted: they may be calls themselves
		guard = Guard();
		int borrow = gd.on ? 0 : recvBorrow;
		recvBorrow = 0;
		Expr *const csx = csRecv;
		csRecv = nullptr;
		FuncStmt *fd = fi.f;
		size_t np = fd->params.size();
		std::vector<Expr *> bound(np, nullptr);
		std::vector<size_t> evalOrder; // parameters in the order their arguments are written
		size_t pos = 0;
		size_t vIdx = np; // the variadic parameter (always the last one natively)
		for (size_t k = 0; k < np; k++) if (fd->params[k].isVariadic) vIdx = k;
		size_t kIdx = np; // the keyword-collecting parameter
		for (size_t k = 0; k < np; k++) if (fd->params[k].isKwargs) kIdx = k;
		size_t nfix = vIdx < np ? vIdx : kIdx < np ? kIdx : np;
		std::vector<Expr *> extras;
		struct Kw { std::string name; Expr *e; bool spread; };
		std::vector<Kw> kwNamed; // the keywords of the call in the order written; a `**{literal}` stands for its entries
		std::set<std::string> kwSeen;
		std::set<std::string> fixedNames, namedFixed;
		Expr *rtSpread = nullptr; // a `**dict` bound at run time
		for (size_t k = 0; k < np; k++) if (!fd->params[k].isKwargs && !fd->params[k].isVariadic) fixedNames.insert(fd->params[k].name);
		for (Expr *a : cargs) {
			if (a->type == ExprType::SPREAD && static_cast<SpreadExpr *>(a)->isDict) {
				// a dict literal with string-literal keys that name no parameter and do not repeat is bound now; any other `**dict` is bound at run time (8M)
				Expr *de = static_cast<SpreadExpr *>(a)->expr;
				bool known = kIdx < np && de->type == ExprType::DICT;
				if (known) {
					std::set<std::string> tmpSeen = kwSeen;
					for (auto &it : static_cast<DictExpr *>(de)->items) {
						if (it.first->type != ExprType::STRING) { known = false; break; }
						const std::string &kn = static_cast<StringExpr *>(it.first)->val;
						if (fixedNames.count(kn) || !tmpSeen.insert(kn).second) { known = false; break; }
					}
				}
				if (!known) {
					if (rtSpread || vIdx < np || fi.cls) unsup("spread argument", line, col);
					rtSpread = de;
					continue;
				}
				for (auto &it : static_cast<DictExpr *>(de)->items) kwSeen.insert(static_cast<StringExpr *>(it.first)->val);
				if (kwNamed.empty()) evalOrder.push_back(kIdx);
				kwNamed.push_back({"", de, true});
				continue;
			}
			if (a->type == ExprType::SPREAD && vIdx == np) unsup("spread argument", line, col);
			if (named(a)) {
				auto *bn = static_cast<BinExpr *>(a);
				if (bn->left->type != ExprType::STRING) unsup("named argument", line, col);
				const std::string &pn = static_cast<StringExpr *>(bn->left)->val;
				size_t k = 0;
				for (; k < np; k++) if (fd->params[k].name == pn) break;
				if (bn->right->type == ExprType::OMIT_MARKER_EXPR) unsup("omit as a named argument", line, col);
				if (k == np || k == vIdx || k == kIdx) {
					if (kIdx == np || (k < np && (k == vIdx || k == kIdx))) unsup("unknown parameter name", line, col);
					if (!kwSeen.insert(pn).second) unsup("argument given twice", line, col);
					if (rtSpread) unsup("a named argument after a spread dict", line, col);
					if (kwNamed.empty()) evalOrder.push_back(kIdx);
					kwNamed.push_back({pn, bn->right, false});
					continue;
				}
				if (bound[k]) unsup("argument given twice", line, col);
				if (rtSpread) unsup("a named argument after a spread dict", line, col);
				namedFixed.insert(pn);
				bound[k] = bn->right;
				evalOrder.push_back(k);
			} else {
				if (a->type == ExprType::SPREAD && pos < nfix) unsup("spread argument", line, col);
				if (pos >= nfix) {
					if (vIdx == np) unsup("too many arguments", line, col);
					if (extras.empty()) evalOrder.push_back(vIdx);
					extras.push_back(a);
					continue;
				}
				if (a->type == ExprType::OMIT_MARKER_EXPR) { pos++; continue; } // `omit`: the parameter takes its default
				evalOrder.push_back(pos);
				bound[pos++] = a;
			}
		}
		std::string kwPre, kwD, kwFixed; // 8M: the run-time binding of a `**dict` (VM order: repeated / unknown keys, then each parameter in turn)
		if (rtSpread) {
			for (Expr *a : cargs) if (a->type == ExprType::OMIT_MARKER_EXPR) unsup("omit next to a spread dict", line, col);
			Em de = ex(rtSpread);
			if (de.k != K::D || !de.ty || de.ty->k != TK::Dict || de.ty->args.size() != 2 || de.ty->args[0]->k != TK::Str) unsup("spread dict of another type", line, col);
			K vk = kindOf(de.ty->args[1]);
			std::string vt = cppT(de.ty->args[1]), dt = cppT(de.ty);
			if (!(vk == K::I || vk == K::F || vk == K::B || vk == K::S) || bigT(de.ty->args[1])) unsup("spread dict of another type", line, col);
			for (size_t q = 0; q < np; q++) {
				const ParamSpec &pq = fd->params[q];
				if (bound[q] && effectful(bound[q])) unsup("a spread dict next to an argument with effects", line, col);
				if (q == kIdx) { TypeP kd = kwargsDict(pq); if (!kd || cppT(kd) != dt) unsup("spread dict of another type", line, col); continue; }
				if (!pq.sty || pq.mode != CopyMode::SHALLOW || cppT(pq.sty) != vt || bigT(pq.sty)) unsup("spread dict of another type", line, col);
				kwFixed += (kwFixed.empty() ? "" : ", ") + quote(pq.name);
			}
			if (effectful(rtSpread)) unsup("a spread dict with effects", line, col);
			std::string loc = std::to_string(line) + ", " + std::to_string(col);
			kwD = tmp();
			kwPre = "auto " + kwD + " = " + de.c + "; ";
			std::string byArgName;
			for (auto &pn : namedFixed) byArgName += (byArgName.empty() ? "" : ", ") + quote(pn);
			for (auto &kn : kwNamed) byArgName += (byArgName.empty() ? "" : ", ") + quote(kn.name);
			kwPre += "ys::kw_check(" + kwD + ", " + quote(dn(fd->name)) + ", {" + kwFixed + "}, {" + byArgName + "}, " + (kIdx < np ? "true" : "false") + ", " + loc + "); ";
			for (size_t q = 0; q < np; q++) {
				const ParamSpec &pq = fd->params[q];
				if (q == kIdx) continue;
				if (bound[q]) { if (!namedFixed.count(pq.name)) kwPre += "ys::kw_nodup(" + kwD + ", " + quote(pq.name) + ", " + loc + "); "; continue; }
				std::string pv = tmp();
				kwPre += "const " + vt + " *" + pv + " = ys::kw_find(" + kwD + ", " + quote(pq.name) + "); ";
				std::string dflt;
				if (pq.defaultValue) {
					Expr *dv = pq.defaultValue;
					if (dv->type != ExprType::NUMBER && dv->type != ExprType::STRING && dv->type != ExprType::BOOL) unsup("a spread dict next to a default that is not a literal", line, col);
					Em dm = ex(dv);
					if (dm.k != vk || dm.big) unsup("a spread dict next to a default of another kind", line, col);
					dflt = conv(dm, vk, Sink{"ys::S_PARAM", pq.name, line, col}, line, col, pq.sty);
				} else
					kwPre += "if (!" + pv + ") ys::raise(\"MissingArgumentError\", " + quote("Missing required argument '" + pq.name + "'") + ", " + loc + "); ";
				auto *sv = new VarExpr("_kv" + pv);
				sv->sty = pq.sty; sv->line = line; sv->col = col;
				rawEm[sv] = Em{pq.defaultValue ? "(" + pv + " ? *" + pv + " : (" + vt + ")(" + dflt + "))" : "(*" + pv + ")", vk, false, pq.sty};
				bound[q] = sv;
				evalOrder.push_back(q);
			}
		}
		if (kIdx < np) {
			// the keywords that name no other parameter, in the order written (the VM inserts them in that order into a fresh dict)
			std::vector<Expr *> kvals;
			kvals.reserve(kwNamed.size());
			for (auto &kn : kwNamed) kvals.push_back(kn.e);
			auto *le = new ListExpr(kvals);
			le->line = line; le->col = col;
			bound[kIdx] = le; // stands for the values: effects and order
		}
		bool spreadV = false;
		if (vIdx < np) {
			TypeP lt = variadicList(fd->params[vIdx]);
			if (!lt) unsup("variadic parameter", line, col);
			bool spread = false;
			for (Expr *a : extras) spread |= a->type == ExprType::SPREAD;
			if (spread) {
				K lk = kindOf(lt);
				if (extras.size() != 1 || static_cast<SpreadExpr *>(extras[0])->isDict || !(lk == K::LI || lk == K::LF || lk == K::LB || lk == K::LO || (lk == K::G && lt->args.size() == 1 && lt->args[0]->k == TK::Str))) unsup("spread argument", line, col);
				bound[vIdx] = static_cast<SpreadExpr *>(extras[0])->expr;
				spreadV = true;
			} else {
				auto *le = new ListExpr(extras);
				le->line = line; le->col = col; le->sty = lt;
				bound[vIdx] = le;
			}
		}
struct Arg { Em e; K want = K::X; TypeP wantTy = nullptr; Sink sk; bool ref = false; std::string refName; std::string refDecl; bool keep = false, cp = false, asIs = false; }; // keep: bound as it is (no temporary copy); cp: copied before the call; asIs: a place the call can bind once the other arguments ran
		std::vector<Arg> args(np);
		for (size_t i = 0; i < np; i++) {
			const ParamSpec &p = fd->params[i];
			Arg &ar = args[i];
			ar.want = kindOf(p.sty);
			ar.wantTy = p.sty;
			if (i == vIdx) { ar.wantTy = variadicList(p); ar.want = kindOf(ar.wantTy); }
			if (i == kIdx) { ar.wantTy = kwargsDict(p); ar.want = kindOf(ar.wantTy); }
			ar.sk = Sink{"ys::S_PARAM", p.name, line, col};
			bool dyn = false; // the default comes from the run-time class (ar.e is set)
			if (!bound[i]) {
				if (!p.defaultValue) unsup("missing argument", line, col);
				if (fi.cls && !fi.isCtor) { // the VM takes the default of the method that runs: an override with another default is not matched through the static type (S15 n04)
					auto same = [](Expr *a, Expr *b) {
						if (!a || !b) return a == b;
						if (a->type != b->type) return false;
						if (a->type == ExprType::STRING) return static_cast<StringExpr *>(a)->val == static_cast<StringExpr *>(b)->val;
						if (a->type == ExprType::NUMBER) return static_cast<NumberExpr *>(a)->raw == static_cast<NumberExpr *>(b)->raw && static_cast<NumberExpr *>(a)->val == static_cast<NumberExpr *>(b)->val;
						if (a->type == ExprType::BOOL) return static_cast<BoolExpr *>(a)->value == static_cast<BoolExpr *>(b)->value;
						if (a->type == ExprType::VAR) return static_cast<VarExpr *>(a)->name == static_cast<VarExpr *>(b)->name;
						return false;
					};
					const CInfo *fdOwner = nullptr; // only the classes of one family matter
					for (CInfo *oc : classOrder) for (FuncStmt *g : oc->methods) if (g == fd) fdOwner = oc;
					for (CInfo *oc : classOrder)
						for (FuncStmt *g : oc->methods)
							if (g != fd && (!fdOwner || classRelated(oc->name, fdOwner->name)) && g->name == fd->name && g->params.size() == fd->params.size() && !same(g->params[i].defaultValue, p.defaultValue)) {
								const bool superCall = recv.empty() && name.find("::") != std::string::npos;
								bool simpleRecv = !recv.empty() && recv != "this" && recv.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_$()>.-") == std::string::npos;
								if (!dfltDiff(fd, i) || (!simpleRecv && recv != "this" && !superCall)) unsup("a method whose override has another default value for a parameter", line, col);
								std::string rc = superCall ? "this" : gd.on ? "ys::nn_call(" + recv + ", " + quote(gd.name) + ", " + std::to_string(gd.line) + ", " + std::to_string(gd.col) + ")" : recv;
								size_t qq = name.rfind("::"); // a super().m() call is bound to its class: that class's default
								ar.e = Em{rc + "->" + (qq == std::string::npos ? std::string() : name.substr(0, qq + 2)) + "ys_dflt_" + fd->name + "_" + std::to_string(i) + "()", ar.want, false, p.sty};
								dyn = true;
							}
				}
				bool notConst = false;
				visit(p.defaultValue, [&](Expr *x) {
					if ((x->type == ExprType::VAR && !(static_cast<VarExpr *>(x)->name == "None" && x->sty && x->sty->k == TK::None)) || x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL) notConst = true;
				});
				if (notConst) {
					// LT1: a default that reads earlier parameters or globals (evaluated at the call, in the callee): the expression is rebuilt over the call's own arguments and the
					// global names. Only pure trees (literals, names, operators), no effect anywhere in the arguments, no name that is also a parameter of the callee except an earlier one
					std::function<bool(Expr *)> pure = [&](Expr *x) -> bool {
						if (!x) return false;
						switch (x->type) {
						case ExprType::NUMBER: case ExprType::STRING: case ExprType::BOOL: case ExprType::VAR: return true;
						case ExprType::LIST: { for (Expr *el : static_cast<ListExpr *>(x)->elements) if (!pure(el)) return false; return true; }
						case ExprType::SET: { for (Expr *el : static_cast<SetExpr *>(x)->elements) if (!pure(el)) return false; return true; }
						case ExprType::DICT: { for (auto &kv : static_cast<DictExpr *>(x)->items) if (!pure(kv.first) || !pure(kv.second)) return false; return true; }
						case ExprType::GET: return x->res && x->res->kind == Resolved::EnumMember && static_cast<GetExpr *>(x)->object->type == ExprType::VAR;
						case ExprType::BINARY: return pure(static_cast<BinExpr *>(x)->left) && pure(static_cast<BinExpr *>(x)->right);
						default: return false;
						}
					};
					for (size_t q = 0; q < np; q++) if (bound[q] && q != i && !pure(bound[q])) unsup("default value that is not a constant (an argument with effects)", line, col);
					std::function<Expr *(Expr *)> sub = [&](Expr *x) -> Expr * {
						if (x->type == ExprType::NUMBER || x->type == ExprType::STRING || x->type == ExprType::BOOL) return x;
						if (x->type == ExprType::BINARY) {
							auto *b = static_cast<BinExpr *>(x);
							auto *nb = new BinExpr(sub(b->left), sub(b->right), b->op);
							nb->unary = b->unary; nb->line = b->line; nb->col = b->col; nb->sty = b->sty; nb->res = b->res;
							return nb;
						}
						if (x->type == ExprType::CALL) { // a call of a function with no effect on anything, with literal arguments: evaluated at the call as the VM does
							auto *cx = static_cast<CallExpr *>(x);
							bool lit = !cx->callee && cx->res && userFn(cx->res) && cx->res->decl && onlyOwnWork(cx->res->decl);
							for (Expr *ca : cx->args) lit = lit && (ca->type == ExprType::NUMBER || ca->type == ExprType::STRING || ca->type == ExprType::BOOL);
							if (lit) return x;
						}
						if ((x->type == ExprType::LIST && static_cast<ListExpr *>(x)->elements.empty()) || (x->type == ExprType::SET && static_cast<SetExpr *>(x)->elements.empty()) || (x->type == ExprType::DICT && static_cast<DictExpr *>(x)->items.empty())) return x; // `= []` / `= {}`: a new empty value at every call, as the VM makes one
						if (x->type == ExprType::GET && x->res && x->res->kind == Resolved::EnumMember && static_cast<GetExpr *>(x)->object->type == ExprType::VAR && static_cast<GetExpr *>(x)->object->sty && static_cast<GetExpr *>(x)->object->sty->k == TK::ClassObj) return x; // `= Level.TRACE`: an enum member is a constant
						if (x->type != ExprType::VAR) unsup("default value that is not a constant", line, col);
						const std::string &vn = static_cast<VarExpr *>(x)->name;
						if (vn == "None" && x->sty && x->sty->k == TK::None) return x;
						for (size_t q = 0; q < np; q++) {
							if (fd->params[q].name != vn) continue;
							Expr *a = q < i ? bound[q] : nullptr;
							if (!a || fd->params[q].isVariadic || fd->params[q].isKwargs || fd->params[q].mode != CopyMode::SHALLOW || !a->sty || !fd->params[q].sty || cppT(a->sty) != cppT(fd->params[q].sty) || bigT(a->sty) || bigT(fd->params[q].sty)) unsup("default value that is not a constant", line, col);
							K ak = kindOf(a->sty);
							if (ak != K::I && ak != K::F && ak != K::B && ak != K::S) unsup("default value that is not a constant", line, col);
							return a;
						}
						VarInfo *gv = find(vn);
						auto git = scopes[0].find(vn);
						if (!gv || git == scopes[0].end() || gv != &git->second || gv->boxed || gv->dyn || gv->isAlias || !x->sty || bigT(x->sty)) unsup("default value that is not a constant", line, col);
						K gk = kindOf(x->sty);
						if (gk != K::I && gk != K::F && gk != K::B && gk != K::S) unsup("default value that is not a constant", line, col);
						return x;
					};
					if (fi.cls) { // a method: globals only (a default that reads an earlier parameter is not probed)
						bool par = false;
						visit(p.defaultValue, [&](Expr *x) { if (x->type == ExprType::VAR) for (auto &q : fd->params) par = par || q.name == static_cast<VarExpr *>(x)->name; });
						if (par) unsup("default value that is not a constant (a method)", line, col);
					}
					bound[i] = sub(p.defaultValue);
				} else
				bound[i] = p.defaultValue;
			}
			if (dyn) continue;
			Expr *x = bound[i];
			if (p.mode == CopyMode::REF && p.isConst && ar.want == K::U && !bigT(p.sty) && fi.leaf && !fi.cls && !capBoxParam(p)) { // 8J: a const reference to a union: a leaf callee only reads it, so a converted copy is the same
				Expr *xx = x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF ? static_cast<OwnershipExpr *>(x)->expr : x;
				Em v = ex(xx);
				if (v.big) unsup("bigint argument to a union parameter", line, col);
				std::string t = tmp();
				ar.refDecl = cppT(p.sty) + " " + t + " = " + conv(v, K::U, ar.sk, line, col, p.sty) + "; ";
				ar.ref = true;
				ar.refName = t;
				continue;
			}
			if (p.mode == CopyMode::REF) {
				// a plain (or `$`) argument of a METHOD call to an `@` parameter is a copy in the VM: the caller keeps its value (S15 n17); not matched
				// (a plain function call binds a reference by itself when the callee declared `@`; a method call does not)
				bool passRef = false; // a reference parameter of the caller handed on as it is: the VM passes the reference
				if (x->type == ExprType::VAR && cur && cur->f) for (auto &cp : cur->f->params) if (cp.name == static_cast<VarExpr *>(x)->name && cp.mode == CopyMode::REF) passRef = true;
				// measured: with a plain argument a scalar or string is a copy, a list / dict / set is shared by in-place changes but not by an assignment to the parameter
				bool contParam = isList(ar.want) || ar.want == K::G || ar.want == K::D || ar.want == K::SE;
				if (contParam && !reassigns(fd->body, p.name)) passRef = true;
				if (ar.want == K::O && !reassigns(fd->body, p.name)) passRef = true; // an object handle is shared by in-place changes (measured: only an assignment to the parameter does not reach the caller)
				bool atMark = atArgs.count(x) || (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF);
				const int rl = x->type == ExprType::OWNERSHIP ? x->line : line, rc = x->type == ExprType::OWNERSHIP ? x->col : col; // where the VM reports an element that does not exist: a method call at the `@`, a plain call at its name
				if (x->type == ExprType::OWNERSHIP && atMark) x = static_cast<OwnershipExpr *>(x)->expr;
				bool scalarP = ar.want == K::I || ar.want == K::F || ar.want == K::S;
				// S23: a plain argument of a method to an `@` scalar parameter, and any value that is not a place, is a copy: the callee changes a temporary
				const IndexExpr *at = x->type == ExprType::INDEX ? static_cast<IndexExpr *>(x) : nullptr;
				const bool part = at && !atMark && (at->index->type == ExprType::RANGE || at->index->type == ExprType::SLICE || (at->base->sty && (at->base->sty->k == TK::Str || at->base->sty->k == TK::Tuple || at->base->sty->k == TK::Bytes))); // no place the VM can refer to: it passes the value
				if (at && atMark && at->base->sty && (at->base->sty->k == TK::Str || at->base->sty->k == TK::Tuple || at->base->sty->k == TK::Bytes)) unsup("`@` of an element of a text, tuple or bytes (the VM raises OwnershipError)", line, col);
				bool copyArg = part || !(x->type == ExprType::VAR || x->type == ExprType::INDEX || x->type == ExprType::GET) || (fi.cls && !fi.isCtor && !passRef && !atMark);
				if (copyArg) {
					const bool value = p.isConst && !atMark && !bigT(p.sty) && (part || freshContExpr(x) || freshListExpr(x) || x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL); // `total(xs + [9])`, `total([1, 2])` for an `@const` parameter: a temporary that lives for the call
					if ((!scalarP || bigT(p.sty)) && !value) {
						if (fi.cls && !fi.isCtor && !passRef && !atMark) unsup("argument to a reference parameter that is not written with @", line, col);
						unsup("reference argument that is not a variable", line, col);
					}
					Em v = ex(x);
					if ((v.k != ar.want || v.big) && !(p.isConst && !atMark) && !part) unsup("reference argument of another type", line, col);
					std::string t = tmp();
					ar.refDecl = cppK(ar.want, p.sty) + " " + t + " = " + conv(v, ar.want, ar.sk, line, col, p.sty) + "; ";
					ar.ref = true;
					ar.refName = t;
					continue;
				}
				if (at && p.isConst && !bigT(p.sty) && (isList(ar.want) || ar.want == K::G || ar.want == K::O) && at->base->sty && at->base->sty->k == TK::List && !mayOverwrite(fd, fi.cls != nullptr, x, ar.wantTy)) { // `total(rows[1])`: a row or an object of a list that nothing changes during the call
					ar.e = ex(x);
					if (ar.e.k != ar.want || !ar.wantTy || !ar.e.ty || cppT(ar.e.ty) != cppT(ar.wantTy)) unsup("reference argument of another type", line, col);
					ar.asIs = true;
					continue;
				}
				if (x->type == ExprType::INDEX || x->type == ExprType::GET) { // S23: `@l[i]` of a local list of ints / floats, `@o.f` of an object field: a C++ reference that lives for the call
					auto *fg = x->type == ExprType::GET ? static_cast<GetExpr *>(x) : nullptr;
					if ((gConstVar.count(x) || (fg && gConstMay.count(fg->object)) || inTuple(x) || selfPlace(x) || fieldHeld(x)) && !p.isConst && writesParam(fi.f, p.name)) unsup("an element or field of a const passed with @ (the VM raises ConstError)", line, col);
					const bool slotF = fg && (ar.want == K::O || ar.want == K::LI || ar.want == K::LF || ar.want == K::LB || ar.want == K::LO || ar.want == K::G || ar.want == K::D || ar.want == K::SE) && simpleObj(fg->object); // `step(@self.player)`, `fill(@self.items)`: a C++ reference to the member (a handle, a vector): the callee may put another value into it
					if (x->type == ExprType::INDEX && rowArg(x, p, fd, fi.cls != nullptr)) { // `push(@rows[i], v)`: the inner list; nothing in the call can take it away (rowArg)
						const int xl = x->line, xc = x->col;
						x->line = rl;
						x->col = rc;
						const Em v = ex(x);
						x->line = xl;
						x->col = xc;
						std::string cell = cellIn(v.c);
						if (const std::string in = inCall(v.c, "("); cell.empty() && !inCall(in, "*ys::dat(").empty()) cell = "ys::dref_arg(" + inCall(in, "*ys::dat(") + ")"; // the value of a dict
						if (v.k != ar.want || v.big || cell.empty()) unsup("reference argument that is not a variable", line, col);
						if (constTags && !cellP.count(&p) && writesParam(fd, p.name)) unsup("an inner list that may be const given to a parameter that changes it", line, col);
						const std::string t = tmp();
						ar.refDecl = "const auto &" + t + " = " + cell + "; ";
						ar.refName = cellP.count(&p) ? t : "(*" + t + ")";
						ar.ref = true;
						continue;
					}
					if ((!scalarP && !slotF) || bigT(p.sty)) unsup("reference argument that is not a variable", line, col);
					if (x->type == ExprType::INDEX) {
						auto *ix = static_cast<IndexExpr *>(x);
						if (ix->base->type != ExprType::VAR || ix->index->type == ExprType::RANGE || ix->index->type == ExprType::SLICE || !(ar.want == K::I || ar.want == K::F || ar.want == K::S)) unsup("reference argument that is not a variable", line, col);
						const std::string &ln = static_cast<VarExpr *>(ix->base)->name;
						VarInfo *lv = find(ln);
						bool dictArg = lv && lv->k == K::D && (ar.want == K::I || ar.want == K::F) && lv->ty && lv->ty->args.size() == 2 && kindOf(lv->ty->args[1]) == ar.want && !bigT(lv->ty->args[1]); // LT8A: `@d[k]` of a local dict
						K lk = dictArg ? K::D : ar.want == K::I ? K::LI : ar.want == K::S ? K::G : K::LF; // LT8A: a string element is a cell: `std::string &`
						if (lv && ar.want == K::S && (!lv->ty || lv->ty->k != TK::List || lv->ty->args.size() != 1 || kindOf(lv->ty->args[0]) != K::S)) unsup("reference into this list", line, col);
						if (!lv || lv->k != lk || lv->global || lv->boxed || lv->isAlias || lv->dyn || lv->eref || !lv->aliasOk || !cur || !cur->f) unsup("reference into this list", line, col);
						for (auto &cp : cur->f->params) if (cp.name == ln) unsup("reference into this list", line, col);
						bool bad = false; // the callee can reach the list only through another name of it: an `@` / alias of it, or a lambda
						// 8D: `let w = @l` names the list but the callee reaches it only when w or l is an argument of this very call
						std::set<std::string> names{ln};
						std::set<Expr *> letAt;
						visitStmts(cur->f->body, [&](Stmt *st) {
							if (st->type != StmtType::LET) return;
							Expr *lv0 = static_cast<LetStmt *>(st)->value;
							if (lv0 && lv0->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(lv0)->mode == CopyMode::REF && static_cast<OwnershipExpr *>(lv0)->expr->type == ExprType::VAR && static_cast<VarExpr *>(static_cast<OwnershipExpr *>(lv0)->expr)->name == ln) {
								names.insert(static_cast<LetStmt *>(st)->name);
								letAt.insert(lv0);
							}
						}, [](Expr *) {});
						if (fi.cls) letAt.clear();
						else for (size_t q = 0; q < bound.size(); q++) if (q != i && bound[q]) {
							std::set<Expr *> baseOk; // `l[2]` reads or names an element: it does not hand the list over
							visit(bound[q], [&](Expr *y) { if (y->type == ExprType::INDEX) baseOk.insert(static_cast<IndexExpr *>(y)->base); });
							visit(bound[q], [&](Expr *y) { if (y->type == ExprType::VAR && names.count(static_cast<VarExpr *>(y)->name) && !baseOk.count(y)) bad = true; });
						}
						visitStmts(cur->f->body, [](Stmt *) {}, [&](Expr *y) {
							if (y->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(y)->mode == CopyMode::REF && !letAt.count(y)) { Expr *t = static_cast<OwnershipExpr *>(y)->expr; if (t->type == ExprType::VAR && static_cast<VarExpr *>(t)->name == ln) bad = true; }
							if (y->type == ExprType::LAMBDA) bad = true;
							const std::vector<Expr *> *as = nullptr;
							if (y->type == ExprType::CALL && y->res && y->res->decl) as = &static_cast<CallExpr *>(y)->args;
							else if (y->type == ExprType::METHOD_CALL && y->res && y->res->decl) as = &static_cast<MethodCallExpr *>(y)->args;
							if (as) for (size_t q = 0; q < as->size() && q < y->res->decl->params.size(); q++) if (y->res->decl->params[q].mode == CopyMode::REF && (*as)[q]->type == ExprType::VAR && static_cast<VarExpr *>((*as)[q])->name == ln) bad = true;
						});
						if (bad) unsup("reference into a list that the function changes, passes on or reassigns", line, col);
						Em idx = ex(ix->index);
						if (dictArg) {
							if (idx.k != kindOf(lv->ty->args[0]) || idx.big) unsup("dict key of this kind", line, col);
							std::string t = tmp();
							ar.refDecl = std::string(ar.want == K::I ? "long long" : "double") + " &" + t + " = ys::dref_arg(" + lv->cpp + ", " + conv(idx, idx.k, Sink{"ys::S_TYPED", "", ix->line, ix->col}, line, col, lv->ty->args[0]) + ", " + std::to_string(rl) + ", " + std::to_string(rc) + "); ";
							ar.refName = t;
							ar.ref = true;
							continue;
						}
						if (idx.k != K::I) unsup("reference index of this type", line, col);
						const int writes = ar.want == K::S ? textRefWrites(fi.f, p.name) : 0;
						if (writes == 3) unsup("a text element that the function both replaces and changes in place through its reference parameter", line, col);
						std::string t = tmp();
						ar.refDecl = std::string(ar.want == K::I ? "long long" : ar.want == K::S ? "std::string" : "double") + " &" + t + " = " + (ar.want != K::S ? "" : writes == 1 ? "*ys::own(" : "*") + "ys::at(" + lv->cpp + ", " + idx.c + ", " + std::to_string(rl) + ", " + std::to_string(rc) + (writes == 1 ? ")); " : "); ");
						ar.refName = t;
					} else {
						auto *g = static_cast<GetExpr *>(x);
						StaticRef sr;
						if (slotF && cppK(ar.want, g->sty) != cppK(ar.want, p.sty)) unsup("a field of a derived class or another element type passed to a reference parameter", line, col);
						if (staticRefOf(g, sr) || !g->object->sty || !classOfType(g->object->sty) || !simpleObj(g->object) || mayBeNull(g->object) || narrowedOpt(g) || kindOf(g->sty) != ar.want || cppK(ar.want, g->sty) != cppK(ar.want, p.sty)) unsup("reference to a field of this kind", line, col);
						if (trackedF(g->object->sty, g->name)) unsup("reference to a field that may be missing (constructor without super().__construct__)", line, col);
						if (weakF(g->object->sty, g->name)) unsup("a reference to a weak field", g->line, g->col);
						if (slotF) { // the object is held for the call: the callee may drop the last other handle
							std::string t = tmp();
							ar.refDecl = "auto " + t + " = " + ex(g->object).c + "; ";
							ar.refName = t + "->" + FLD(g->name) + fsfx(g->name, g->sty);
						} else
							ar.refName = objRef(g->object) + "->" + FLD(g->name) + fsfx(g->name, g->sty);
					}
					ar.ref = true;
					continue;
				}
				if (((isConstName(static_cast<VarExpr *>(x)->name) && !p.isConst) || (gConstVar.count(x) && !p.isConst && ar.want != K::O && writesParam(fi.f, p.name))) && !constRefP.count(&p)) unsup("a const variable passed with @ (the VM raises ConstError)", line, col);
				VarInfo *vi = find(static_cast<VarExpr *>(x)->name);
				if (vi && vi->constRef && !p.isConst) unsup("a const reference passed with @ (the VM raises ConstError)", line, col);
				if (!vi || vi->k != ar.want) unsup("reference argument of another type", line, col);
				if (vi->k == K::P) unsup("reference argument of an optional type (the checker's narrowing would not hold)", line, col);
				if (rowArg(x, p, fd, fi.cls != nullptr)) { // the name of an inner list: its cell
					if (constTags && !cellP.count(&p) && writesParam(fd, p.name)) unsup("an inner list that may be const given to a parameter that changes it", line, col);
					ar.ref = true;
					ar.refName = cellP.count(&p) ? vi->cpp : "(*" + vi->cpp + ")";
					continue;
				}
				if (vi->boxed) unsup("reference argument that is put in a list", line, col);
				if (bigT(p.sty) && !(vi->typedBig && vi->ty && vi->ty->k == TK::BigInt)) unsup("an int variable passed to a reference parameter of type bigint", line, col); // it keeps its own type: a store that does not fit raises
				ar.ref = true;
				ar.refName = vi->dyn && !bigT(p.sty) ? "ys::iref(" + vi->cpp + ", " + quote(p.name) + ", " + std::to_string(line) + ", " + std::to_string(col) + ")" : vi->cpp;
				if (ar.want == K::O && vi->ty && p.sty && cppT(vi->ty) != cppT(p.sty)) { // a derived-class variable for an `@p: Base` parameter: the C++ reference cannot bind to another pointer type
					if (reassigns(fd->body, p.name)) unsup("a derived-class variable passed to a reference parameter that the function reassigns", line, col);
					std::string t = tmp(); // the callee only works on the object, so a base pointer to the same object does as well as the variable
					ar.refDecl = cppT(p.sty) + " " + t + " = " + vi->cpp + "; ";
					ar.refName = t;
				}
				continue;
			}
			if (i == kIdx) {
				std::string items;
				K ek = kindOf(p.sty);
				std::string dt = cppT(ar.wantTy);
				for (auto &kn : kwNamed) {
					if (kn.spread) {
						Em de = ex(kn.e);
						if (de.k != K::D || cppT(de.ty) != dt) unsup("spread dict of another type", line, col);
						items += "ys::kw_add(_kw, " + de.c + "); ";
					} else
						items += "ys::kw_add(_kw, " + quote(kn.name) + ", " + conv(ex(kn.e), ek, Sink{"ys::S_PARAM", p.name, line, col}, line, col, p.sty) + "); ";
				}
				if (!kwD.empty()) items += "ys::kw_rest(_kw, " + kwD + ", {" + kwFixed + "}); ";
				ar.e = Em{"\001 " + dt + " _kw; " + items + "std::move(_kw); })", K::D, false, ar.wantTy};
				continue;
			}
			{
				TupSink ts(*this, (fi.isCtor && x->type == ExprType::TUPLE) || p.isVariadic || p.isKwargs ? nullptr : x, "Type mismatch for '" + p.name + "': ", "", line, col);
				ar.e = ex(x);
			}
			if (p.mode == CopyMode::DEEP && (ar.want == K::O || ar.want == K::LO) && i != vIdx && i != kIdx) { // LT3: the callee gets its own copy (the `__clone__` hook runs once per object at the call)
				for (size_t q = 0; q < np; q++) if (q != i && bound[q] && effectful(bound[q])) unsup("a `$` parameter next to an argument with effects (the order of the copy is not matched)", line, col);
				if (ar.e.k != ar.want || !ar.e.ty || cppT(ar.e.ty) != cppT(p.sty)) unsup("a `$` parameter given a value of another type", line, col);
				ar.e.c = "(ys::clone_at(" + std::to_string(line) + ", " + std::to_string(col) + "), ys::dp(" + ar.e.c + "))";
			}
			if (spreadV && i == vIdx) ar.e.c = "ys::spread_check(" + ar.e.c + ", " + std::to_string(line) + ", " + std::to_string(col) + ")";
			if (i < fi.cref.size() && fi.cref[i] && x->type == ExprType::VAR && ar.e.k == ar.want && !ar.e.big) {
				// the callee takes a list or string by `const &` and only reads it: a local variable is bound as it is (no copy per call). A copy is kept when the callee can write
				// the variable through another name: a global, a boxed / aliased / referenced variable, an `@x` among the arguments, or an argument with effects that mentions it
				const std::string &vn = static_cast<VarExpr *>(x)->name;
				const VarInfo *cv = find(vn);
				const bool cell = cv && cv->boxed && !cv->global && !cv->isAlias && !cv->dyn && !cv->eref && !cv->capBoxed && !cv->viaRef && !cv->refElem && !cv->constRef && cv->k == ar.want && !refCaptured(vn);
				bool safe = localArg(x, ar.want) || (cv && cv->global && !cv->table.empty()) // (a constant table never changes)
					|| (cell && ar.wantTy && !gSpawnTicks && !mayOverwrite(fd, fi.cls != nullptr, x, ar.wantTy, true)); // (the variable holds the cell; a list that shares it is changed only by a write of this type)
				for (size_t q = 0; q < np && safe; q++) {
					if (!bound[q]) continue;
					bool atMe = false, mentions = false;
					visit(bound[q], [&](Expr *y) {
						if (y->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(y)->mode == CopyMode::REF) atMe = true;
						if (y->type == ExprType::VAR && static_cast<VarExpr *>(y)->name == vn) mentions = true;
					});
					if ((atMe || fd->params[q].mode == CopyMode::REF) && mentions) safe = false;
					if (q != i && mentions && effectful(bound[q])) safe = false;
				}
				if (safe) ar.keep = true; else ar.cp = true;
				if (safe && fi.isCtor && takesOver(fd, p) && diesInReturn(x)) ar.e.c = "std::move(" + ar.e.c + ")";
			} else if (i < fi.cref.size() && fi.cref[i] && x->type == ExprType::LIST && plainConstLit(x) && ar.e.k == ar.want && !ar.e.big && !ar.e.c.empty() && ar.e.c[0] != '\001' && !getenv("YS_NO_PROOFS")) {
				// D149: a literal list of constants for a parameter the callee only reads (`const &`): built once per call site, not per call
				ar.e.c = hoistStatic(ar.e.c);
				ar.keep = true;
			}
			if (i < fi.bref.size() && fi.bref[i] && !ar.keep && !ar.cp && ar.e.k == ar.want && !ar.e.big && i != vIdx && ar.wantTy && (x->type == ExprType::VAR || x->type == ExprType::GET || x->type == ExprType::INDEX || x->type == ExprType::TERNARY)) {
				// D227: a field, a row, or a variable of another type: bound as it is unless the call can write a value of this type
				bool safe = localArg(x, ar.want);
				if (safe) for (size_t q = 0; q < np; q++) if (bound[q] && fd->params[q].mode == CopyMode::REF) visit(bound[q], [&](Expr *y) { if (y->type == ExprType::VAR && static_cast<VarExpr *>(y)->name == static_cast<VarExpr *>(x)->name) safe = false; });
				if (!safe && mayOverwrite(fd, fi.cls != nullptr, x, ar.wantTy)) ar.cp = true;
				else ar.asIs = true;
			}
			if (constTags && markWant.count(x)) { // D217: the callee can change, store or return an element: it gets a copy whose elements carry the const mark
				if (ar.e.k != ar.want || ar.e.big || ar.e.c.empty() || ar.e.c[0] == '\001' || i == vIdx || i == kIdx) unsup("a const list / dict / object given to a parameter of another form (marked elements are not carried through the conversion)", line, col);
				ar.e.c = "ys::ctag(" + ar.e.c + ")";
				ar.keep = false;
				ar.cp = false;
				markDone.insert(x);
			}
			else if (constTags && i != vIdx && i != kIdx && ar.e.k == ar.want && !ar.e.big && !ar.e.c.empty() && ar.e.c[0] != '\001' && fd->params[i].mode == CopyMode::SHALLOW && constHolder(x) && x->sty && mayBeConst(x->sty) && (ar.want == K::O || taggedCont(x->sty)) && !tameParam(fd, fd->params[i].name)) { // reached through an object that may be a const view
				ar.e.c = ctagHeld(x, ar.e.c);
				ar.keep = false;
				ar.cp = false;
			}
		}
		int eff = 0;
		bool anyBig = false;
		for (size_t i = 0; i < np; i++) {
			if (args[i].ref) continue;
			if (effectful(bound[i])) eff++;
			if (args[i].e.big) anyBig = true;
		}
		bool anyDecl = false;
		for (auto &ar : args) if (!ar.refDecl.empty()) anyDecl = true;
		bool clash = false; // one argument can write the place another one names: C++ gives them no order
		for (size_t i = 0; i < np && !clash; i++) {
			if (args[i].ref || !bound[i]) continue;
			for (size_t q = 0; q < np && !clash; q++) if (q != i && bound[q]) clash = turnSeen(bound[i], bound[q]);
			if (clash || !eff || !(isList(args[i].want) || args[i].want == K::G || args[i].want == K::LO || args[i].want == K::LX || args[i].want == K::D || args[i].want == K::SE || args[i].want == K::S || (args[i].want == K::RG && args[i].wantTy && args[i].wantTy->k == TK::Bytes))) continue;
			for (size_t q = 0; q < np; q++) if (q != i && bound[q] && effectful(bound[q]) && laterWrites(bound[i], bound[q])) clash = true;
		}
		bool temps = clash || eff >= 2 || anyBig || (!recv.empty() && recv != "this" && eff >= 1) || gd.on || anyDecl;
		// a method that takes `ys_cs`: is the receiver a const view? (a receiver checked by wmx is not)
		const bool viaThis = recv == "this" || recv.compare(0, 13, "dynamic_cast<") == 0 || (recv.empty() && name.find("::") != std::string::npos);
		const bool cs = takesCs(fi) && (viaThis ? selfCs() : recv.compare(0, 9, "ys::wmx(") != 0 && (borrow != 2 || (csx && gConstSrc.count(csx) && !gConstMay.count(csx)))); // (a raw pointer has no bit: it is const only when the checker says so)
		const bool csTemp = cs && !viaThis && !temps && recv.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_$>.-") != std::string::npos; // the receiver's text runs once
		if (csTemp) temps = true;
		if (!temps) for (size_t i = 0; i < np; i++) if (args[i].asIs && bound[i]->type == ExprType::TERNARY && isList(args[i].want) && args[i].e.k == args[i].want) { // `f(a if c else b)` for a list the callee only reads: the list of the branch taken, a new one lives until the call is over
			auto *t = static_cast<TernaryExpr *>(bound[i]);
			const std::string T = cppK(args[i].want, args[i].wantTy);
			auto lives = [&](Expr *b) { return b->sty && kindOf(b->sty) == args[i].want && cppT(b->sty) == T && (b->type == ExprType::VAR ? localArg(b, args[i].want) : b->type == ExprType::METHOD_CALL || b->type == ExprType::CALL); };
			if (!lives(t->trueBranch) || !lives(t->falseBranch) || rawEm.count(bound[i])) continue;
			const Em a = ex(t->trueBranch), b = ex(t->falseBranch);
			if (a.k != args[i].want || b.k != args[i].want) continue;
			args[i].e.c = "(" + condOf(t->condition) + " ? static_cast<const " + T + " &>(" + a.c + ") : static_cast<const " + T + " &>(" + b.c + "))";
		}
		std::string pre, call;
		std::string recvT = recv;
		if (!recv.empty() && recv != "this") { recvT = tmp(); }
		call = (recv.empty() ? name : ((gd.on ? "ys::nn_call(" + recvT + ", " + quote(gd.name) + ", " + std::to_string(gd.line) + ", " + std::to_string(gd.col) + ")" : recvT) + "->" + name)) + "(";
		if (temps) {
			if (!recv.empty() && recv != "this") pre += borrow == 2 ? "auto *" + recvT + " = " + recv + "; " : borrow ? "auto *" + recvT + " = " + recv + ".get(); " : (csTemp ? "auto &&" : "auto ") + recvT + " = " + recv + "; ";
			std::vector<bool> seen(np, false), lateCopy(np, false); // lateCopy: a place copied by the call itself, after the other arguments
			for (size_t k : evalOrder) seen[k] = true;
			for (size_t i = 0; i < np; i++) if (!seen[i]) evalOrder.push_back(i);
			// the one argument that can raise or have an effect is a native-int expression: it is evaluated and converted (a failed store is the VM's TypeError at the call) in one go
			auto trivial = [&](Expr *x) { return x && (x->type == ExprType::VAR || x->type == ExprType::NUMBER || x->type == ExprType::BOOL || x->type == ExprType::STRING); };
			int effArgs = 0; // the arguments other than the one: none of them may raise while it is being evaluated
			for (size_t i = 0; i < np; i++) if (!args[i].ref && !trivial(bound[i])) effArgs++;
			std::vector<std::string> own(np); // the argument was evaluated into a temporary of its own: a parameter that takes a copy gets the value itself
			for (size_t i : evalOrder) {
				if (args[i].ref) { pre += args[i].refDecl; args[i].refDecl.clear(); continue; }
				Em &e = args[i].e;
				if (args[i].keep) continue;
				if (Expr *tx = bound[i]; tx && tx->type == ExprType::TERNARY && (args[i].want == K::S || heldKind(args[i].want) || (args[i].wantTy && args[i].wantTy->k == TK::Bytes))) { // the VM passes the very list of the branch taken
					bool past = false;
					for (size_t k : evalOrder) {
						if (past && !args[k].ref && bound[k] && laterWrites(tx, bound[k]) != 1) for (Expr *b : {static_cast<TernaryExpr *>(tx)->trueBranch, static_cast<TernaryExpr *>(tx)->falseBranch}) if ((b->type == ExprType::VAR || b->type == ExprType::GET || b->type == ExprType::INDEX) && turnSeen(b, bound[k])) unsup("a conditional argument whose list, dict or string a later argument changes in place", line, col);
						if (k == i) past = true;
					}
				}
				{ // a list, dict, set or string place the VM copies when the call binds it, after the other arguments ran (the copy at the parameter is the call's own); an argument that stores a new value into it is the exception: the VM kept the old object
					Expr *bx = bound[i];
					bool place = bx && (bx->type == ExprType::VAR || (bx->type == ExprType::GET && simpleObj(static_cast<GetExpr *>(bx)->object))) && args[i].e.k == args[i].want && !args[i].e.big && args[i].e.c.find('\001') == std::string::npos
						&& (isList(args[i].want) || args[i].want == K::G || args[i].want == K::LO || args[i].want == K::D || args[i].want == K::SE || args[i].want == K::S || (args[i].want == K::RG && args[i].wantTy && args[i].wantTy->k == TK::Bytes));
					bool seenMe = false;
					for (size_t k : evalOrder) {
						if (k == i) { seenMe = true; continue; }
						if (seenMe && place && !args[k].ref && bound[k] && laterWrites(bx, bound[k]) == 1) place = false;
					}
					if (!place && seenMe && args[i].e.k == args[i].want && !args[i].e.big && args[i].want != K::S && [&] { std::vector<Expr *> later; bool past = false; for (size_t k : evalOrder) { if (past && !args[k].ref && bound[k]) later.push_back(bound[k]); if (k == i) past = true; } return holdFor(bx, later, pre, args[i].e.c) || (bx && (bx->type == ExprType::VAR || (bx->type == ExprType::GET && simpleObj(bx))) && heldKind(args[i].want) && !rebinds(effOf(later), bx, false)); }()) place = true;
					if (place) { lateCopy[i] = !args[i].asIs; continue; }
				}
				std::string t = tmp();
				if (effArgs == 1 && !trivial(bound[i]) && args[i].want == K::I && !bigT(args[i].wantTy) && ftOk(e)) {
					pre += "long long " + t + " = " + conv(e, K::I, args[i].sk, line, col, args[i].wantTy) + "; ";
					e = Em{t, K::I};
					continue;
				}
				std::string ty = e.k == K::NL ? "std::nullptr_t" : e.big ? "ys::IT" : e.k == K::B ? "bool" : e.k == K::I ? "long long" : e.k == K::F ? "double" : cppK(e.k, e.ty);
				pre += ty + " " + t + " = " + e.c + "; ";
				e.c = own[i] = t;
			}
			std::vector<std::string> conv2(np);
			for (size_t i = 0; i < np; i++) {
				if (args[i].ref) continue;
				std::string cv = conv(args[i].e, args[i].want, args[i].sk, line, col, args[i].wantTy);
				if (lateCopy[i]) cv = cppK(args[i].want, args[i].wantTy) + "(" + cv + ")";
				else if (!own[i].empty() && cv == own[i] && !args[i].asIs && args[i].want != K::I && args[i].want != K::F && args[i].want != K::B && args[i].want != K::FX) cv = "std::move(" + cv + ")";
				if (args[i].e.big || args[i].want != args[i].e.k) {
					std::string t = tmp();
					pre += cppK(args[i].want, args[i].wantTy) + " " + t + " = " + cv + "; ";
					cv = t;
				}
				conv2[i] = cv;
			}
			for (size_t i = 0; i < np; i++) call += (i ? ", " : "") + (args[i].ref ? args[i].refName : conv2[i]);
		} else {
			for (size_t i = 0; i < np; i++)
				call += (i ? ", " : "") + (args[i].ref ? args[i].refName : args[i].cp ? cppK(args[i].want, args[i].wantTy) + "(" + conv(args[i].e, args[i].want, args[i].sk, line, col, args[i].wantTy) + ")" : conv(args[i].e, args[i].want, args[i].sk, line, col, args[i].wantTy));
		}
		if (cs) call += std::string(np ? ", " : "") + (viaThis ? std::string("ys_cs") : csx ? constOf(csx, temps && !borrow ? recvT : recv) : "ys::cvh(" + (temps && !borrow ? recvT : recv) + ")");
		call += ')';
		Em r;
		r.k = retK;
		if (bigT(fi.retTy)) { r.big = true; r.ty = fi.retTy; }
		if (!temps && !recv.empty() && recv != "this") call = recv + call.substr(recvT.size());
		r.c = temps ? "\001 " + kwPre + pre + call + "; })" : kwPre.empty() ? call : "\001 " + kwPre + call + "; })";
		if (fi.wide && fi.ret != K::NM) { // the method returns ys::Num; the declared result is narrower
			if (fi.ret == K::F) r.c = "ys::num_f(" + r.c + ")";
			else if (fi.ret == K::I) { r.c = "ys::num_I(" + r.c + ")"; r.big = true; }
			else unsup("wide result", line, col);
		}
		return r;
}

// `f(args)` through a function value (a variable, a parameter, or the result of another call)
// LT8A: `kind(args)` where `kind: class[T]`: the class is known at run time only. One branch per class that is T or inherits it; each builds its own object with
// the constructor it runs (the VM binds the arguments to that constructor). A constructor whose parameters the argument types cannot meet raises the VM's TypeError.
// 8F: does the call `(args)` meet constructor `f` exactly? 1: yes (arity with defaults, every argument of the parameter's own plain type); 0: no (arity, or an argument that
// can never fit: a string for a number, another class); -1: the VM's scoring would decide (conversions, variadic parameters, unions)
int Emitter::fitOf(FuncStmt *f, const std::vector<Expr *> &args) {
	size_t np = f->params.size(), nreq = 0;
	const bool var = np && f->params.back().isVariadic;
	const size_t fixed = var ? np - 1 : np;
	for (size_t i = 0; i < np; i++) { auto &p = f->params[i]; if (p.isKwargs || (p.isVariadic && i + 1 != np)) return -1; if (!p.defaultValue && !p.isVariadic) nreq++; }
	for (auto *a : args) if (a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON) return -1;
	if ((!var && args.size() > np) || args.size() < nreq) return 0;
	auto plain = [](const SType *t) { return t->k == TK::Int || t->k == TK::Float || t->k == TK::Bool || t->k == TK::Str; };
	for (size_t i = 0; i < args.size(); i++) {
		const ParamSpec &pp = i < fixed ? f->params[i] : f->params.back();
		const SType *pt = pp.sty, *at = args[i]->sty;
		if (!pt || !at || pp.mode != CopyMode::SHALLOW) return -1;
		if (pt->k == at->k && plain(pt)) continue;
		if (pt->k == TK::Class && at->k == TK::Class && pt->name == at->name) continue;
		if (plain(pt) && plain(at) && (pt->k == TK::Str) != (at->k == TK::Str)) return 0;
		if ((pt->k == TK::Class && plain(at)) || (plain(pt) && at->k == TK::Class)) return 0;
		return -1;
	}
	return 1;
}

Em Emitter::classCall(CallExpr *c, const Em &fv) {
	const SType *ct = c->sty ? classOfType(c->sty) : nullptr;
	if (!ct || !classes.count(ct->name)) unsup("call of a class value of this type", c->line, c->col);
	CInfo &tc = classes[ct->name];
	for (auto *a : c->args) if (a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON) unsup("named argument to a class value", c->line, c->col);
	std::vector<FuncStmt *> tcts = effectiveCtors(&tc);
	std::string k = tmp(), body = "[&]() -> " + cppT(c->sty) + " {\n    ys::Cls " + k + " = " + fv.c + ";\n";
	auto vmT = [](const SType *t) -> std::string { return t->k == TK::Int ? "int()" : t->k == TK::Float ? "float()" : t->k == TK::Bool ? "bool()" : t->k == TK::Str ? "string()" : ""; };
	for (CInfo *ci : classOrder) {
		if (!isAncestor(&tc, ci)) continue;
		std::vector<FuncStmt *> cts = effectiveCtors(ci);
		FuncStmt *d = cts.empty() ? nullptr : cts[0];
		std::string code;
		bool chosen = false; // 8F: overloaded constructors (or one with defaults that the call leaves out): the one the argument types meet exactly
		if (cts.size() > 1 || (cts.size() == 1 && cts != tcts && fitOf(cts[0], c->args) == 1)) {
			FuncStmt *pick = nullptr;
			int nfit = 0;
			for (FuncStmt *f : cts) { int ft = fitOf(f, c->args); if (ft == 1) { pick = f; nfit++; } else if (ft < 0) unsup("class value whose constructors are overloaded (a call that fits them in a way the VM scores)", c->line, c->col); }
			if (nfit != 1) unsup("class value whose constructors are overloaded (no one overload meets the arguments exactly)", c->line, c->col);
			d = pick;
			chosen = true;
		}
		if (chosen || cts == tcts) code = "return " + newObject(*ci, d, c->args, c->line, c->col).c + ";";
		else { // another constructor: only a clear type mismatch (or a match by type) is known here
			size_t np = d ? d->params.size() : 0;
			const bool var = d && !d->params.empty() && d->params.back().isVariadic; // 8F: a trailing `*xs` takes the rest
			std::string bad, badType = "TypeError";
			if (c->args.size() != np || var) { // 8D: the VM's arity errors (the arguments are evaluated first)
				size_t nreq = 0;
				if (d) for (size_t pi = 0; pi < d->params.size(); pi++) { auto &pp = d->params[pi]; if (pp.isKwargs || (pp.isVariadic && pi + 1 != d->params.size())) unsup("class value: a subclass constructor with this parameter", c->line, c->col); if (!pp.defaultValue && !pp.isVariadic) nreq++; }
				if (!var && c->args.size() > np) { bad = "Too many arguments: '__construct__' takes " + std::to_string(np) + " but " + std::to_string(c->args.size()) + " were given"; badType = "TooManyArgumentsError"; }
				else if (c->args.size() < nreq) { bad = "Missing required argument '" + d->params[c->args.size()].name + "'"; badType = "MissingArgumentError"; }
				if (!bad.empty()) np = 0;
				else np = c->args.size(); // 8F: defaults fill the rest
			}
			for (size_t i = 0; i < np && bad.empty(); i++) {
				const ParamSpec &pp = (var && i + 1 >= d->params.size()) ? d->params.back() : d->params[i];
				const SType *pt = pp.sty, *at = c->args[i]->sty;
				if (!pt || !at || pp.isKwargs || pp.mode != CopyMode::SHALLOW) unsup("class value: a subclass constructor with this parameter", c->line, c->col);
				if (pt->k == at->k && pt->k != TK::Class) continue;
				if (vmT(pt).empty() || vmT(at).empty() || (pt->k == TK::Float && at->k == TK::Int) || (pt->k == TK::Int && at->k == TK::Bool) || (pt->k == TK::Float && at->k == TK::Bool)) unsup("class value: a subclass constructor that takes other types", c->line, c->col);
				bad = "Type mismatch for '" + pp.name + "': expected " + vmT(pt) + ", got " + vmT(at);
			}
			if (bad.empty()) code = "return " + newObject(*ci, d, c->args, c->line, c->col).c + ";";
			else {
				for (auto *a : c->args) code += "(void)(" + ex(a).c + "); ";
				code += "ys::raise(\"" + badType + "\", " + quote(bad) + ", " + std::to_string(c->line) + ", " + std::to_string(c->col) + "); return {};";
			}
		}
		if (code.find('\001') != std::string::npos) unsup("class value call with arguments that need statements", c->line, c->col);
		body += "    if (" + k + " == &ys_cid_" + ci->name + ") { " + code + " }\n";
	}
	body += "    ys::raise(\"TypeError\", \"not a class\", " + std::to_string(c->line) + ", " + std::to_string(c->col) + "); return {};\n}()";
	return Em{body, K::O, false, c->sty};
}

Em Emitter::callValue(CallExpr *c) {
	Em fv;
	if (c->callee) fv = ex(c->callee);
	else {
		VarInfo *vi = find(c->name);
		if (!vi && c->name == "obj" && cur && cur->cls && !cur->isCtor) fv = Em{"this->ys_clsid()", K::CL, false, nullptr}; // D229: `obj(...)` in a method: a new object of the run-time class of the receiver
		else {
			if (!vi || (vi->k != K::FN && vi->k != K::CL)) unsup("call of this name", c->line, c->col);
			fv = Em{vi->cpp, vi->k, false, vi->ty};
		}
	}
	if (fv.k == K::CL) return classCall(c, fv);
	if (fv.k != K::FN || !fv.ty || fv.ty->args.size() != c->args.size()) unsup("call of this value", c->line, c->col);
	std::vector<Em> as;
	int eff = 0;
	// `f(@v)`: the value's second callable (`fp`) takes a pointer to every argument; the `@` arguments are the caller's variables, the others temporaries.
	// A function with no `@` parameter ignores the mark (the VM binds a plain parameter by value), so its `fp` is empty and the call runs as `f(v)`.
	std::vector<bool> atArg(c->args.size(), false);
	bool anyAt = false;
	for (size_t i = 0; i < c->modes.size() && i < c->args.size(); i++) {
		if (c->modes[i] == CopyMode::SHALLOW) continue;
		if (c->modes[i] != CopyMode::REF) unsup("a deep-copy argument to a function value", c->line, c->col);
		Expr *x = c->args[i];
		VarInfo *av = x->type == ExprType::VAR ? find(static_cast<VarExpr *>(x)->name) : nullptr;
		K ak = kindOf(fv.ty->args[i]);
		if (!av || av->k != ak || !(ak == K::I || ak == K::F || ak == K::B || ak == K::S) || bigT(fv.ty->args[i]) || av->boxed || av->dyn || av->typedBig || av->constRef || av->eref || av->isAlias || av->capBoxed || isConstName(static_cast<VarExpr *>(x)->name) || gConstVar.count(x) || !x->sty || cppT(x->sty) != cppT(fv.ty->args[i]))
			unsup("an @ argument to a function value that is not a plain variable of the parameter's type", c->line, c->col);
		atArg[i] = true;
		anyAt = true;
	}
	for (size_t i = 0; i < c->args.size(); i++) {
		if (c->args[i]->type == ExprType::BINARY && static_cast<BinExpr *>(c->args[i])->op == TokenType::COLON) unsup("named argument to a function value", c->line, c->col);
		Em a = ex(c->args[i]);
		if (a.big && !safeInt(c->args[i])) unsup("int argument that can overflow, to a function value (the error names the parameter)", c->line, c->col);
		if (effectful(c->args[i])) eff++;
		as.push_back(a);
	}
	const bool temps = eff >= 2 || (c->callee && eff >= 1) || orderSeen(c->args);
	if (anyAt) { // the pointer form; falls back to the by-value call when the function has no `@` parameter
		std::string fn = tmp(), pre2 = "const auto " + fn + " = " + fv.c + "; ", pa, va;
		for (size_t i = 0; i < c->args.size(); i++) {
			TypeP want = fv.ty->args[i];
			Sink sk{"ys::S_PARAM", "", c->line, c->col};
			if (atArg[i]) { std::string n = as[i].c; pa += (i ? ", " : "") + ("&" + n); va += (i ? ", " : "") + n; continue; }
			std::string t = tmp();
			pre2 += cppT(want) + " " + t + " = " + (kindOf(want) == K::O || kindOf(want) == K::U ? ctagIf(c->args[i], conv(as[i], kindOf(want), sk, c->line, c->col, want)) : conv(as[i], kindOf(want), sk, c->line, c->col, want)) + "; ";
			pa += (i ? ", " : "") + ("&" + t);
			va += (i ? ", " : "") + t;
		}
		return Em{"\001 " + pre2 + "" + fn + ".fp ? " + fn + ".fp(" + pa + ") : " + fn + "(" + va + "); })", kindOf(fv.ty->ret), false, fv.ty->ret};
	}
	std::string pre, call = "(" + fv.c + ")(";
	std::vector<std::string> cv(c->args.size());
	for (size_t i = 0; i < c->args.size(); i++) {
		TypeP want = fv.ty->args[i];
		Sink sk{"ys::S_PARAM", "", c->line, c->col};
		cv[i] = conv(as[i], kindOf(want), sk, c->line, c->col, want);
		if (kindOf(want) == K::O || kindOf(want) == K::U) cv[i] = ctagIf(c->args[i], cv[i]); // the function is not known here, it may write to the object
		const K wk = kindOf(want);
		bool place = temps && (wk == K::S || heldKind(wk) || want->k == TK::Bytes) && (c->args[i]->type == ExprType::VAR || (c->args[i]->type == ExprType::GET && simpleObj(static_cast<GetExpr *>(c->args[i])->object)));
		for (size_t j = i + 1; j < c->args.size() && place; j++) place = laterWrites(c->args[i], c->args[j]) != 1;
		if (place) cv[i] = cppT(want) + "(" + cv[i] + ")"; // the VM passes the very list: what a later argument does to it in place shows
		else if (temps) { std::string t = tmp(); pre += cppT(want) + " " + t + " = " + cv[i] + "; "; cv[i] = t; }
		else if (Expr *x = c->args[i]; kindOf(want) != K::I && kindOf(want) != K::F && kindOf(want) != K::B && (x->type == ExprType::VAR || x->type == ExprType::GET || x->type == ExprType::INDEX || x->type == ExprType::TERNARY) && !localArg(x, kindOf(want)))
			cv[i] = cppT(want) + "(" + cv[i] + ")"; // D227: the function is not known here, it may change the variable, field or element
	}
	for (size_t i = 0; i < cv.size(); i++) call += (i ? ", " : "") + cv[i];
	call += ')';
	return Em{temps ? "\001 " + pre + call + "; })" : call, kindOf(fv.ty->ret), false, fv.ty->ret};
}

// a named function used as a value
Em Emitter::namedFnValue(const std::string &name, Expr *e) {
	if (rebound.count(name)) return Em{"gfn_" + name, K::FN, false, e->sty}; // LT2: the current binding of a rebound function
	return namedFnValueRaw(name, e);
}

Em Emitter::namedFnValueRaw(const std::string &name, Expr *e) {
	FnInfo *found = nullptr;
	int n = 0;
	for (auto &kv : fns)
		if (!kv.second.cls && kv.second.f->name == name) { found = &kv.second; n++; }
	if (n == 0 && e->sty && e->sty->k == TK::Func && kindOf(e->sty) == K::FN && !classes.count(name)) { // a built-in function (abs, println ...) used as a value: a lambda that calls the VM's own function
		std::string ps, as;
		for (size_t i = 0; i < e->sty->args.size(); i++) {
			K ak = kindOf(e->sty->args[i]);
			if (!(ak == K::I || ak == K::F || ak == K::B || ak == K::S || (ak == K::NM && e->sty->args[i]->k == TK::Union) || (ak == K::RG && e->sty->args[i]->k == TK::Any))) unsup("function value from '" + name + "' (argument of this type)", e->line, e->col);
			ps += (i ? ", " : "") + (ak == K::S || ak == K::RG || ak == K::NM ? "const " + cppT(e->sty->args[i]) + " &" : cppT(e->sty->args[i])) + " a" + std::to_string(i);
			as += (i ? ", " : "") + (ak == K::RG ? "a" + std::to_string(i) : vOf(Em{"a" + std::to_string(i), ak, false, e->sty->args[i]}, e->line, e->col));
		}
		K rk = kindOf(e->sty->ret);
		if (!(rk == K::N || rk == K::I || rk == K::F || rk == K::B || rk == K::S || (rk == K::NM && e->sty->ret->k == TK::Union))) unsup("function value from '" + name + "' (result of this type)", e->line, e->col);
		bool lib = e->res && e->res->kind == Resolved::ModuleFunction;
		std::string call = lib ? "ys::call_mod(" + quote(e->res->owner) + ", " + quote(name) + ", {" + as + "}, " + std::to_string(e->line) + ", " + std::to_string(e->col) + ")" : "ys::call_func(" + quote(name) + ", {" + as + "}, " + std::to_string(e->line) + ", " + std::to_string(e->col) + ")";
		std::string R = rk == K::N ? "void" : cppT(e->sty->ret);
		std::string body = rk == K::N ? call + ";" : rk == K::I ? "return ys::as_int(" + call + ", ys::S_RETURN, \"" + name + "\", " + std::to_string(e->line) + ", " + std::to_string(e->col) + ");" : "return " + fromV(call, e->sty->ret, e->line, e->col).c + ";";
		return Em{cppT(e->sty) + "{[](" + ps + ") -> " + R + " { " + body + " }, " + quote(name) + ", ys::fn_id_native(" + quote((lib ? "lib:" + e->res->owner + "." : std::string("builtin:")) + name) + ")}", K::FN, false, e->sty};
	}
	if (n != 1) unsup("function value from '" + name + "' (not one function of that name)", e->line, e->col);
	bool anyRef = false;
	for (auto &p : found->f->params) {
		if (p.isVariadic || p.isKwargs) unsup("function value with a variadic parameter", e->line, e->col);
		if (p.mode == CopyMode::REF) {
			K pk = kindOf(p.sty);
			if (!(pk == K::I || pk == K::F || pk == K::B || pk == K::S) || bigT(p.sty) || constRefP.count(&p)) unsup("function value with a reference parameter of type " + (p.sty ? p.sty->str() : std::string("?")), e->line, e->col);
			anyRef = true;
		}
	}
	if (kindOf(e->sty) != K::FN || cppT(e->sty->ret) != cppT(found->f->retSty) || e->sty->args.size() != found->f->params.size()) unsup("function value of another type", e->line, e->col);
	for (size_t i = 0; i < e->sty->args.size(); i++) if (cppT(e->sty->args[i]) != cppT(found->f->params[i].sty)) unsup("function value of another type", e->line, e->col);
	std::string T = cppT(e->sty), ps, as;
	for (size_t i = 0; i < e->sty->args.size(); i++) {
		K ak = kindOf(e->sty->args[i]);
		ps += (i ? ", " : "") + (ak == K::I || ak == K::F || ak == K::B ? cppT(e->sty->args[i]) : "const " + cppT(e->sty->args[i]) + " &") + " a" + std::to_string(i);
		as += (i ? ", " : "") + std::string("a") + std::to_string(i);
	}
	std::string R = kindOf(e->sty->ret) == K::N ? "void" : cppT(e->sty->ret);
	if (anyRef) { // the lambda takes the reference parameters as C++ references; the Fn runs it on copies (`f(v)`) or on the caller's variables (`f(@v)`)
		std::string rps;
		for (size_t i = 0; i < e->sty->args.size(); i++) rps += (i ? ", " : "") + cppT(e->sty->args[i]) + (found->f->params[i].mode == CopyMode::REF ? " &" : " ") + "a" + std::to_string(i);
		return Em{"ys::FnRefMaker<" + T.substr(7, T.size() - 8) + ">::make([](" + rps + ") -> " + R + " { return " + found->cpp + "(" + as + "); }, " + quote(name) + ", ys::fn_id(" + quote(found->cpp) + "))", K::FN, false, e->sty};
	}
	return Em{T + "{[](" + ps + ") -> " + R + " { return " + found->cpp + "(" + as + "); }, " + quote(name) + ", ys::fn_id(" + quote(found->cpp) + ")}", K::FN, false, e->sty};
}

// `t.get` (a function bound to t) and `T.get` (the instance is the first argument) as values: a lambda built here, checked by hand, that calls the method.
// The bound one captures the receiver variable (shared, as the VM's bound method holds the object); the result remembers what the VM calls it (`bound method`).
Em Emitter::methodValue(GetExpr *g) {
	const Resolved *r = g->res;
	bool bound = r->kind == Resolved::BoundMethod;
	TypeP ft = g->sty;
	if (!ft || ft->k != TK::Func || !r->decl) unsup("method value of this type", g->line, g->col);
	for (auto &p : r->decl->params)
		if (p.isVariadic || p.isKwargs || p.defaultValue || p.mode == CopyMode::REF) unsup("method value of a method with a variadic, default or reference parameter", g->line, g->col);
	if (bound && g->object->type != ExprType::VAR) unsup("bound method of a receiver that is not a variable", g->line, g->col);
	if (bound && static_cast<VarExpr *>(g->object)->name == "self") unsup("bound method of self", g->line, g->col);
	std::vector<ParamSpec> ps;
	std::vector<Expr *> callArgs;
	Expr *recv = nullptr;
	for (size_t i = 0; i < ft->args.size(); i++) {
		ParamSpec p;
		p.name = "ys_bm" + std::to_string(i);
		p.isConst = true;
		p.written = true;
		p.sty = ft->args[i];
		p.line = g->line; p.col = g->col;
		ps.push_back(p);
		auto *ve = new VarExpr(p.name);
		ve->sty = ft->args[i]; ve->line = g->line; ve->col = g->col;
		if (!bound && i == 0) recv = ve; else callArgs.push_back(ve);
	}
	if (bound) recv = g->object;
	auto *mc = new MethodCallExpr(recv, g->name, callArgs);
	auto *rs = new Resolved(*r);
	rs->kind = Resolved::Method;
	mc->res = rs; mc->sty = ft->ret; mc->line = g->line; mc->col = g->col;
	if (auto it = gMutCalls.find(g); it != gMutCalls.end()) gMutCalls[mc] = it->second; // the call inside writes to the receiver, which can be a const object
	if (auto it = gConstOverrideCls.find(g); it != gConstOverrideCls.end()) gConstOverrideCls[mc] = it->second;
	Stmt *body;
	if (ft->ret && ft->ret->k == TK::None) body = new ExprStmt(mc); else body = new ReturnStmt(mc);
	body->line = g->line; body->col = g->col;
	auto *l = new LambdaExpr(ps, ValueType::NOTYPE, {}, false, {body}, false);
	l->line = g->line; l->col = g->col;
	l->sty = ft; l->retSty = ft->ret; l->retWritten = true;
	if (bound) {
		if (gConstSrc.count(g->object)) gConstCaps[body].push_back({static_cast<VarExpr *>(g->object)->name, g->object->sty, gConstMay.count(g->object) > 0});
		CaptureSpec c;
		c.name = static_cast<VarExpr *>(g->object)->name;
		c.line = g->line; c.col = g->col;
		l->captures.push_back(c);
		l->hasCaptures = true;
	}
	Em v = lambdaExpr(l);
	std::string nm = quote(bound ? r->owner + "." + g->name : g->name);
	return Em{(bound ? "ys::mark_bound(" : "ys::mark_named(") + v.c + ", " + nm + ")", v.k, v.big, v.ty};
}

// `define lambda function(...) -> T: { ... }`: a captureless C++ lambda; the checker refuses a captured local, so the body sees its parameters and the globals
Em Emitter::lambdaExpr(LambdaExpr *l) {
	const bool taskBody = spawnLam; // the body of a `spawn<<>>`; a lambda written inside it is an ordinary closure
	// capture list (ruling 6): resolved against the variables this lambda can see; each one becomes a C++ init-capture (see the end of this function)
	struct Cap { std::string name, cname, cinit, ctype; VarInfo vi; CopyMode mode = CopyMode::SHALLOW; bool persist = false, byBox = false, byRef = false, byField = false, hs = false; };
	std::vector<Cap> caps;
	if (l->hasCaptures) {
		std::set<std::string> taken;
		for (auto &p : l->params) taken.insert(p.name);
		std::vector<std::pair<std::string, CopyMode>> want;
		std::set<std::string> frozenCaps; // N7: `@const x` of a task: shared on the VM (a frozen graph); here the task gets a copy after the VM's check
		for (auto &c : l->captures) if (!c.wildcard) { want.push_back({c.name, c.mode}); taken.insert(c.name); if (c.isConst && c.mode == CopyMode::REF) frozenCaps.insert(c.name); }
		for (auto &c : l->captures) if (c.wildcard) { // `*`: every name the body uses that is a variable here (names the body declares itself stay its own)
			std::set<std::string> declared, used;
			visitStmts(l->body, [&](Stmt *st) {
				if (st->type == StmtType::LET) declared.insert(static_cast<LetStmt *>(st)->name);
				else if (st->type == StmtType::MULTI_LET) for (auto &n : static_cast<MultiLetStmt *>(st)->names) declared.insert(n);
				else if (st->type == StmtType::FOR_EACH) for (auto &n : static_cast<ForEachStmt *>(st)->loopVars) declared.insert(n);
				else if (st->type == StmtType::TRY) for (auto &ct : static_cast<TryStmt *>(st)->catches) if (!ct.binding.empty()) declared.insert(ct.binding);
			}, [&](Expr *x) { if (x->type == ExprType::VAR) used.insert(static_cast<VarExpr *>(x)->name); });
			for (auto &n : used) if (!taken.count(n) && !declared.count(n) && find(n)) { want.push_back({n, c.mode}); taken.insert(n); }
		}
		static const std::vector<Stmt *> noBody;
		const bool local = lamLocal(cur && cur->f ? cur->f->body : noBody, l); // a closure that only lives here may hold plain C++ references; any other one holds a heap box
		for (auto &w : want) {
			VarInfo *vi = find(w.first);
			VarInfo selfVi; // `<<self>>` in a method: the object's handle (the closure holds it, so the object lives as long as the closure)
			if (!vi && w.first == "self" && cur && cur->cls && !taskBody) { selfVi.k = K::O; selfVi.ty = tClass(cur->cls->name); selfVi.cpp = "self"; vi = &selfVi; if (w.second == CopyMode::REF) w.second = CopyMode::SHALLOW; } // (`<<@self>>`: self cannot be rebound, so a reference to it and a copy of the handle are the same object)
			if (!vi) unsup("capture of '" + w.first + "' (not a variable here)", l->line, l->col);
			K k = vi->k;
			bool xfCap = false; // N7: an object, a nested list, a dict ...: copied by ys::xfer in the spawner
			if (taskBody) { // a task owns copies; a handle (Channel, Mutex, Atomic, Task) and a `let const` value (`@const x`) are shared, which a copy of the handle / of the constant is
				xfCap = vi->ty && xferNew(vi->ty);
				if (!(concCopiedKind(k) || xfCap) || (vi->k == K::I && bigT(vi->ty))) unsup("native task capture of '" + w.first + "' (a " + (vi->ty ? vi->ty->str() : std::string("?")) + " is not held by native tasks yet: int, float, bool, str, flat lists of them and handles)", l->line, l->col);
				if (w.second == CopyMode::REF) w.second = CopyMode::SHALLOW;
				if (k == K::G && !xfCap) w.second = CopyMode::DEEP; // the task owns a deep copy
				if (k == K::LI || k == K::LF || k == K::LB || k == K::LX) w.second = CopyMode::DEEP; // several workers: a shared list would share its non-atomic count; a `@const` list is a copy per task (unobservable: it is const)
			}
			if (k == K::X || k == K::N || k == K::NL || (!(taskBody && xfCap) && ((k == K::RG && !(vi->ty && vi->ty->k == TK::Bytes)) || k == K::TL || k == K::VC))) // N10: a task body copies a VM value with ys::xfer_v
				unsup("capture of '" + w.first + "' (a variable of type " + (vi->ty ? vi->ty->str() : std::string("?")) + " is not captured natively)", l->line, l->col);
			// a string that shares its cell with a list element: the closure gets the text, in a cell of its own (`<<s>>` copies a string on the VM)
			const bool cellStr = vi->boxed && k == K::S && w.second != CopyMode::REF && !taskBody && !vi->isAlias && !vi->viaRef;
			const bool fieldRef = !vi->fkeep.empty() && w.second == CopyMode::REF && !taskBody && !vi->boxed && !vi->global; // `<<@bank>>` of `let bank := @self.bank`: the closure keeps the object and sees the field's slot (a later `self.bank = ...` shows in it, as in the VM)
			// S3: `<<@hub>>` of a reference parameter or alias that holds a handle (an object, a Mutex, a Channel...) and is never rebound: the closure holds the same handle, which is what the reference stands for
			bool handleShare = false;
			if ((k == K::HD || (k == K::O && vi->ty && vi->ty->k == TK::Class)) && w.second == CopyMode::REF && !taskBody && !vi->global && !vi->boxed && !fieldRef && (vi->isAlias || vi->viaRef) && !(vi->eref || vi->refElem || vi->dyn || vi->typedBig || vi->vmixed || !vi->vrefVec.empty() || vi->constRef || !vi->gcnt.empty()) && cur && cur->f) {
				bool rebinds = false;
				visitStmts(cur->f->body, [&](Stmt *st) {
					if (st->type == StmtType::ASSIGN) { Expr *t = static_cast<AssignStmt *>(st)->target; if (t->type == ExprType::VAR && static_cast<VarExpr *>(t)->name == w.first) rebinds = true; }
					else if (st->type == StmtType::MULTI_ASSIGN) { for (auto *t : static_cast<MultiAssignStmt *>(st)->targets) if (t->type == ExprType::VAR && static_cast<VarExpr *>(t)->name == w.first) rebinds = true; }
				}, [](Expr *) {});
				handleShare = !rebinds;
			}
			if (!fieldRef && !handleShare && ((vi->boxed && !cellStr) || vi->isAlias || vi->viaRef || vi->eref || vi->refElem || vi->dyn || vi->typedBig || vi->vmixed || !vi->vrefVec.empty() || vi->constRef || !vi->gcnt.empty()))
				unsup("capture of '" + w.first + "' (a reference, a cell shared with a list, a big int or a list with element references is not captured natively)", l->line, l->col);
			Cap c;
			c.name = w.first;
			c.vi = *vi;
			c.mode = w.second;
			c.cname = "c_" + w.first + "_" + std::to_string(++uniq);
			c.ctype = cppK(k, vi->ty);
			if (fieldRef) { c.byField = true; c.cinit = c.cname + " = " + vi->fkeep; }
			else if (handleShare) { c.hs = true; c.cinit = c.cname + " = " + vi->cpp; }
			else if (w.second == CopyMode::REF) {
				if (vi->global) continue; // a global is visible in the body as it is
				if (local) { c.byRef = true; c.cinit = "&" + vi->cpp; }
				else {
					if (!vi->capBoxed) unsup("a capture by reference (`@`) of '" + w.first + "' in a closure that may outlive the function: only a plain `let` variable or a by-value parameter can be held in a heap box", l->line, l->col);
					c.byBox = true;
					c.cinit = c.cname + " = " + vi->box;
				}
			} else {
				// a copy made when the closure is made. A list, dict, set or list of objects is one object that every call (and every copy of the closure value) shares, as the VM's captured value;
				// a number, string, tuple, optional, function or object handle is copied again at the start of each call.
				c.persist = (k == K::RG && vi->ty && vi->ty->k == TK::Bytes) || k == K::LI || k == K::LF || k == K::LB || k == K::LX || k == K::G || k == K::LO || k == K::D || k == K::SE;
				auto *ve = new VarExpr(w.first);
				ve->sty = vi->ty ? vi->ty : k == K::I ? tInt() : k == K::F ? tFloat() : k == K::B ? tBool() : k == K::S ? tStr() : nullptr; // a plain scalar local keeps no type in its VarInfo
				ve->line = l->line;
				ve->col = l->col;
				Expr *src = ve;
				if (xfCap) {} // N7: below
				else if (w.second == CopyMode::DEEP) {
					auto *oe = new OwnershipExpr(CopyMode::DEEP, ve);
					oe->sty = ve->sty;
					oe->line = l->line;
					oe->col = l->col;
					src = oe;
				}
				if (src == ve && !l->body.empty() && gConstCaps.count(l->body[0]))
					for (const ConstCap &cc : gConstCaps[l->body[0]]) if (cc.name == w.first) { gConstSrc.insert(ve); if (cc.may) gConstMay.insert(ve); }
				Em ce = ex(src);
				if (!xfCap && constTags && gConstSrc.count(ve)) ce.c = k == K::O || k == K::U ? ctagIf(ve, ce.c) : ctagCont(ve, ce.c); // the closure holds the same object: as const as the variable
				if (xfCap) { // the closure was made with the by-value capture (a hooked object runs `__copy__` there), then the spawner copies what the task gets
					if (frozenCaps.count(w.first)) {}
					else if (taskBody && hookedT(vi->ty)) ce.c = "ys::hk_held(" + ce.c + ")";
					else if (hookMentions(vi->ty)) unsup("native task capture of '" + w.first + "' (a collection that holds objects with __copy__)", l->line, l->col);
					if (frozenCaps.count(w.first)) ce.c = "ys::xfer_frozen(" + ce.c + ", " + loc(l) + ")";
					else ce.c = "ys::xfer_cap(" + ce.c + ")";
					if (constTags && gConstSrc.count(ve)) ce.c = k == K::O || k == K::U ? ctagIf(ve, ce.c) : ctagCont(ve, ce.c); // the task's copy of a const object is const
				}
				c.cinit = c.cname + " = " + (c.persist ? "std::make_shared<" + c.ctype + ">(" + ce.c + ")" : ce.c);
			}
			caps.push_back(c);
		}
		// a captured list that the body rebinds (`c = ...`) would keep the new list between calls; the VM resets it at every call
		std::set<std::string> rebound;
		visitStmts(l->body, [&](Stmt *st) { if (st->type == StmtType::ASSIGN && static_cast<AssignStmt *>(st)->target->type == ExprType::VAR) rebound.insert(static_cast<VarExpr *>(static_cast<AssignStmt *>(st)->target)->name); }, [](Expr *) {});
		for (auto &c : caps) if (c.persist && rebound.count(c.name)) unsup("a captured " + (c.vi.ty ? c.vi.ty->str() : std::string("container")) + " that the closure assigns as a whole (`" + c.name + " = ...`)", l->line, l->col);
	}
	TypeP ft = l->sty;
	if (taskBody && ft && (ft->k == TK::Invalid || (ft->k == TK::Func && ft->ret && ft->ret->k == TK::Invalid))) { l->retSty = tNone(); ft = tFunc({}, tNone()); } // a task body that only throws (`Task[<error>]`)
	spawnLam = false;
	if (!ft || kindOf(ft) != K::FN || !l->retSty) unsup("lambda of type " + (ft ? ft->str() : std::string("?")), l->line, l->col);
	if (l->isCached) checkCached(l->params, l->retSty, false, l->line, l->col);
	if (l->returnsRef) unsup("lambda returning a reference", l->line, l->col);
	bool lamRef = false;
	for (auto &p : l->params) {
		if (p.isVariadic || p.isKwargs || p.defaultValue) unsup("lambda with a variadic or default parameter", l->line, l->col);
		if (p.mode == CopyMode::REF) {
			K pk = kindOf(p.sty);
			if (!(pk == K::I || pk == K::F || pk == K::B || pk == K::S) || bigT(p.sty)) unsup("lambda with a reference parameter of type " + (p.sty ? p.sty->str() : std::string("?")), l->line, l->col);
			lamRef = true;
		}
	}
	auto *fs = new FuncStmt("", l->params, {}, l->body, ValueType::NOTYPE, false, false);
	fs->line = l->line; fs->col = l->col;
	fs->retSty = l->retSty;
	FnInfo fi;
	fi.f = fs;
	fi.ret = kindOf(l->retSty);
	fi.retTy = l->retSty;
	fi.leaf = !hasCalls(fs);
	if (fi.ret == K::X || (fi.ret == K::D && !(taskBody && xferNew(l->retSty)))) unsup("lambda result type " + l->retSty->str(), l->line, l->col);
	// the state of the enclosing function: the body starts afresh, with the globals only
	FnInfo *savedCur = cur;
	size_t savedLo = hideLo, savedHi = hideHi;
	auto savedLoops = loops;
	auto savedSm = smStack;
	smStack.clear();
	auto savedFins = fins;
	auto savedRef = refNames;
	auto savedErr = errVars;
	int savedZero = zeroSign, savedTry = tryDepth;
	auto savedTryCatches = tryCatches;
	auto savedCapBox = capBox;
	tryCatches.clear();
	Expr *savedDiscard = discardExpr;
	Guard savedGuard = guard;
	hideLo = 1;
	hideHi = scopes.size();
	loops.clear();
	fins.clear();
	errVars.clear();
	refNames.clear();
	guard = Guard();
	auto mut = mutatedNames(fs->body);
	capBox = capBoxScan(fs->body);
	for (auto &n : capRefNames(fs->body, true)) refNames.insert(n);
	visitStmts(fs->body, [](Stmt *) {}, [&](Expr *x) {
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
	std::string ps, prologue;
	for (size_t i = 0; i < l->params.size(); i++) {
		const ParamSpec &p = l->params[i];
		K k = kindOf(p.sty);
		if (k == K::X || k == K::N || k == K::TO || objKeyed(p.sty) || !p.sty || bigT(p.sty)) unsup("lambda parameter type", l->line, l->col);
		VarInfo v;
		v.cpp = VN(p.name);
		v.k = k;
		v.ty = p.sty;
		bool scalar = k == K::I || k == K::F || k == K::B;
		v.boxed = isCellKind(k) && boxedNames.count(p.name);
		std::string t = cppT(p.sty);
		if (p.mode == CopyMode::REF) {
			ps += (i ? ", " : "") + t + " &" + VN(p.name);
			v.aliasOk = true;
			v.viaRef = true;
			v.locked = true;
		} else if (scalar) ps += (i ? ", " : "") + t + " " + VN(p.name);
		else {
			ps += (i ? ", " : "") + std::string("const ") + t + " &" + PN(p.name);
			if (v.boxed) prologue += "        auto " + VN(p.name) + " = ys::mkc<" + t + ">(" + PN(p.name) + ");\n";
			else if (mut.count(p.name)) prologue += "        " + t + " " + VN(p.name) + " = " + PN(p.name) + ";\n";
			else prologue += "        const " + t + " &" + VN(p.name) + " = " + PN(p.name) + ";\n";
		}
		scopes.back()[p.name] = v;
	}
	// a closure that is replaced or dropped while it runs (`g = ...` in the body of g, a handler that takes itself off a list) is freed with everything it captured: only a body that
	// cannot do that reads its captures in place, any other one keeps what it uses
	const bool stays = !mayFreeClosures(fs->body);
	auto held = [&](const Cap &c) { // the heap box behind a capture
		if (stays) return c.cname;
		std::string k = tmp();
		prologue += "        const auto " + k + " = " + c.cname + ";\n";
		return k;
	};
	std::string introducer;
	for (auto &c : caps) {
		introducer += (introducer.empty() ? "" : ", ") + c.cinit;
		VarInfo v = c.vi; // typed like the original; a copy is a new variable of the closure, per call
		v.global = false;
		v.capBoxed = false;
		v.box.clear();
		if (c.hs) { v.isAlias = false; v.viaRef = false; v.aliasOk = false; }
		if (c.byField) { // the object is held by the closure; the name is the field's slot of it
			v.cpp = VN(c.name);
			v.fkeep.clear();
			const std::string k = held(c);
			prologue += "        " + c.ctype + " &" + v.cpp + " = " + k + "->" + c.vi.fplace + ";\n";
		}
		else if (c.byRef) {
			v.cpp = c.vi.cpp; // the same C++ variable
			if (!stays) { v.cpp = VN(c.name) + "_r"; prologue += "        " + c.ctype + " &" + v.cpp + " = " + c.vi.cpp + ";\n"; } // (the closure holds where it is)
		}
		else if (c.byBox) { // the variable lives in a heap box that the closure holds
			v.cpp = VN(c.name);
			v.capBoxed = true;
			v.box = held(c);
			prologue += "        " + c.ctype + " &" + v.cpp + " = *" + v.box + ";\n";
		} else {
			v.cpp = VN(c.name);
			if (v.boxed) prologue += "        auto " + v.cpp + " = ys::mkc<" + c.ctype + ">(" + c.cname + ");\n";
			else if (c.persist) { const std::string k = held(c); prologue += "        " + c.ctype + " &" + v.cpp + " = *" + k + ";\n"; }
			else if (stays && c.vi.k != K::I && c.vi.k != K::F && c.vi.k != K::B && !mut.count(c.name) && !refNames.count(c.name)) prologue += "        const " + c.ctype + " &" + v.cpp + " = " + c.cname + ";\n"; // the body never changes it
			else prologue += "        " + c.ctype + " " + v.cpp + " = " + c.cname + ";\n";
		}
		scopes.back()[c.name] = v;
	}
	cur = &fi;
	zeroSign = 0;
	tryDepth = 0;
	std::string body;
	block(fs->body, body, 3);
	pop();
	std::string R = fi.ret == K::N ? "void" : cppK(fi.ret, fi.retTy);
	std::string code = (lamRef ? "ys::FnRefMaker<" + cppT(ft).substr(7, cppT(ft).size() - 8) + ">::make([" : cppT(ft) + "{[") + introducer + "](" + ps + ") -> " + R + " {\n";
	std::string inner;
	inner += countCall(fi.leaf, l->line, "        ");
	inner += prologue + body;
	if (fi.ret == K::P) inner += "        return std::nullopt;\n";
	else if (fi.ret != K::N) inner += "        ys::raise(\"TypeError\", \"Return type mismatch in 'lambda': expected " + typeWord(fi.ret) + ", got None()\", 0, 0);\n";
	code += l->isCached ? depthCheck(inner) + memoWrap(l->params, fi.ret, fi.retTy, inner, "        ", true) : inner;
	code += lamRef ? "    }, \"\", std::make_shared<int>(0))" : "    }, \"\", std::make_shared<int>(0)}";
	for (auto &c : caps) if (c.mode == CopyMode::REF && c.vi.k != K::HD && !taskBody) { code = "ys::fn_refcap(" + code + ", " + quote(c.name) + ")"; break; } // a task cannot be given this closure (fn_xfer)
	cur = savedCur;
	hideLo = savedLo;
	hideHi = savedHi;
	loops = std::move(savedLoops);
	smStack = std::move(savedSm);
	fins = std::move(savedFins);
	refNames = std::move(savedRef);
	errVars = std::move(savedErr);
	zeroSign = savedZero;
	tryDepth = savedTry;
	tryCatches = std::move(savedTryCatches);
	capBox = std::move(savedCapBox);
	discardExpr = savedDiscard;
	guard = std::move(savedGuard);
	return Em{code, K::FN, false, ft};
}

// ---- library calls (S21): a typed C++ entry point (include/ylang/lib_typed.hpp, the code the VM's library runs too) when the arguments are plain
// scalars, else the boxed ys::call_mod. Argument letters: n = a number (an int that is not a BigInt is converted to double, as the VM's valueToFloat does),
// F float, I int (not a BigInt), S string, B bool. Result letters: F I S B N (none), V = list[str] from a vector of std::string. `l` = the entry also takes the
// position of the call (it can raise).
namespace {
struct TypedLib { const char *key, *args; char ret; const char *fn; bool pos; };
const TypedLib typedLibs[] = {
	{"Math.Sqrt", "n", 'F', "ylt::Sqrt", true}, {"Math.Cbrt", "n", 'F', "ylt::Cbrt", false}, {"Math.Sgn", "n", 'I', "ylt::Sgn", true}, {"Math.Sign", "n", 'I', "ylt::Sign", false},
	{"Math.RadToDeg", "n", 'F', "ylt::RadToDeg", false}, {"Math.DegToRad", "n", 'F', "ylt::DegToRad", false},
	{"Math.MapRange", "nnnnn", 'F', "ylt::MapRange", false}, {"Math.RoundToPower", "Fn", 'F', "ylt::RoundToPower", false},
	{"Math.Sin", "n", 'F', "ylt::Sin", false}, {"Math.Cos", "n", 'F', "ylt::Cos", false}, {"Math.Tan", "n", 'F', "ylt::Tan", false},
	{"Math.Sinh", "n", 'F', "ylt::Sinh", false}, {"Math.Cosh", "n", 'F', "ylt::Cosh", false}, {"Math.Tanh", "n", 'F', "ylt::Tanh", false},
	{"Math.Arcsin", "n", 'F', "ylt::Arcsin", false}, {"Math.Arccos", "n", 'F', "ylt::Arccos", false}, {"Math.Arctan", "n", 'F', "ylt::Arctan", false},
	{"Math.Arcsinh", "n", 'F', "ylt::Arcsinh", false}, {"Math.Arccosh", "n", 'F', "ylt::Arccosh", false}, {"Math.Arctanh", "n", 'F', "ylt::Arctanh", false},
	{"Math.Atan2", "nn", 'F', "ylt::Atan2", false}, {"Math.Log", "n", 'F', "ylt::Log", true}, {"Math.Log2", "n", 'F', "ylt::Log2", true}, {"Math.Log10", "n", 'F', "ylt::Log10", true},
	{"Math.Exp", "n", 'F', "ylt::Exp", false}, {"Math.Hypot", "nn", 'F', "ylt::Hypot", false}, {"Math.Lerp", "nnn", 'F', "ylt::Lerp", false},
	{"Math.IsPrime", "I", 'B', "ylt::IsPrime", false}, {"Math.Clamp", "III", 'I', "ylt::ClampI", true}, {"Math.Clamp", "FFF", 'F', "ylt::ClampF", true},
	{"Math.ConvertToBase", "SII", 'S', "ylt::ConvertToBase", true},
	{"Time.Now", "", 'F', "ylt::TimeNow", false}, {"Time.Clock", "", 'F', "ylt::TimeClock", false}, {"Time.Sleep", "n", 'N', "ylt::TimeSleep", true},
	{"Time.Format", "nS", 'S', "ylt::TimeFormat", true},
	{"Os.Exists", "SS", 'B', "ylt::OsExists", false}, {"Os.IsDir", "S", 'B', "ylt::OsIsDir", false}, {"Os.IsFile", "S", 'B', "ylt::OsIsFile", false},
	{"Os.FileSize", "S", 'I', "ylt::OsFileSize", true}, {"Os.Cwd", "", 'S', "ylt::OsCwd", false},
	{"System.ProcessId", "", 'I', "ylt::SysProcessId", false}, {"System.Platform", "", 'S', "ylt::SysPlatform", false}, {"System.Color", "SS", 'S', "ylt::SysColor", true},
	{"Regex.match", "SS", 'B', "ylt::RegexMatch", true}, {"Regex.replace", "SSS", 'S', "ylt::RegexReplace", true},
	{"Regex.search", "SS", 'V', "ylt::RegexSearch", true}, {"Regex.find_all", "SS", 'V', "ylt::RegexFindAll", true}, {"Regex.find_iter", "SS", 'W', "ylt::RegexFindIter", true},
	{"Regex.span", "SS", 'L', "ylt::RegexSpan", true}, {"Regex.span", "SSI", 'L', "ylt::RegexSpan", true}, {"Regex.count", "SS", 'I', "ylt::RegexCount", true},
	{"Random.RandFloat", "", 'F', "ylt::RandFloat", false},
};
} // namespace

// A call of the Regex library function `name` (as Regex.name(...) or imported by name).
bool Emitter::rxLib(Expr *e, const char *name, std::vector<Expr *> &args, const Resolved *&rs) {
	if (!e || !e->res || e->res->kind != Resolved::ModuleFunction || e->res->owner != "Regex" || e->res->name != name) return false;
	if (e->type == ExprType::CALL) { auto *c = static_cast<CallExpr *>(e); if (c->callee) return false; args = c->args; }
	else if (e->type == ExprType::METHOD_CALL) args = static_cast<MethodCallExpr *>(e)->args;
	else return false;
	for (auto *a : args) if (a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON) return false; // a named argument
	rs = e->res;
	return true;
}
// The uses of the const local `l` (in its function) are all `n[<int literal>]` (lit) or `n[e]`, and `length(n)`: nothing writes it, nothing captures it, it is not redeclared.
// idx / len get the number of index and length uses; a use inside a loop that does not contain the let is refused when `once` (the let runs as often as the use).
bool Emitter::onlyIndexLen(LetStmt *l, bool lit, int *idx, int *len) {
	const std::string &n = l->name;
	int decls = 0, uses = 0, allowedIdx = 0, allowedLen = 0;
	bool bad = false;
	auto isM = [&](Expr *x) { return x && x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == n; };
	auto mentions = [&](Expr *t) { bool m = false; visit(t, [&](Expr *y) { if (isM(y)) m = true; }); return m; };
	for (auto &p : cur->f->params) if (p.name == n) decls++;
	visitStmts(cur->f->body, [&](Stmt *st) {
		if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->name == n) decls++;
		else if (st->type == StmtType::MULTI_LET) { for (auto &v : static_cast<MultiLetStmt *>(st)->names) if (v == n) decls++; }
		else if (st->type == StmtType::FOR_EACH) { for (auto &v : static_cast<ForEachStmt *>(st)->loopVars) if (v == n) decls++; }
		else if (st->type == StmtType::FUNC || st->type == StmtType::CLASS) bad = true; // (a nested function sees the name)
		else if (st->type == StmtType::ASSIGN) bad |= mentions(static_cast<AssignStmt *>(st)->target);
		else if (st->type == StmtType::MULTI_ASSIGN) { for (auto *t : static_cast<MultiAssignStmt *>(st)->targets) bad |= mentions(t); }
		else if (st->type == StmtType::DELETE) bad |= mentions(static_cast<DeleteStmt *>(st)->target);
		if (st->type == StmtType::WHILE || st->type == StmtType::DO_WHILE || st->type == StmtType::FOR || st->type == StmtType::FOR_EACH) { // a loop that reads the match but does not run the let
			int in = 0;
			bool has = false;
			visitStmt(st, [&](Stmt *s2) { if (s2 == l) has = true; }, [&](Expr *y) { if (isM(y)) in++; });
			if (in && !has && !lit) bad = true;
		}
	}, [&](Expr *x) {
		if (x->type == ExprType::LAMBDA || x->type == ExprType::COMPREHENSION) {
			if (mentions(x)) bad = true;
			if (x->type == ExprType::LAMBDA) for (auto &c : static_cast<LambdaExpr *>(x)->captures) if (c.wildcard || c.name == n) bad = true; // the capture list names it
		}
		else if (isM(x)) uses++;
		else if (x->type == ExprType::INDEX && isM(static_cast<IndexExpr *>(x)->base) && static_cast<IndexExpr *>(x)->index->type != ExprType::SLICE && static_cast<IndexExpr *>(x)->index->type != ExprType::RANGE) {
			Expr *ie = static_cast<IndexExpr *>(x)->index;
			if (!lit || (ie->type == ExprType::NUMBER && !static_cast<NumberExpr *>(ie)->isFloat && !static_cast<NumberExpr *>(ie)->fw)) allowedIdx++;
		}
		else if (x->type == ExprType::CALL && x->res && x->res->kind == Resolved::Builtin && x->res->name == "length" && static_cast<CallExpr *>(x)->args.size() == 1 && isM(static_cast<CallExpr *>(x)->args[0])) allowedLen++;
		else if (x->type == ExprType::OWNERSHIP || x->type == ExprType::INC_DEC) bad |= mentions(x); // @m[1], m[1]++
	});
	if (idx) *idx = allowedIdx;
	if (len) *len = allowedLen;
	return !bad && decls == 1 && uses == allowedIdx + allowedLen;
}
std::string Emitter::rxScanFor(Expr *a) {
	const std::string *pat = nullptr;
	if (a->type == ExprType::STRING) pat = &static_cast<StringExpr *>(a)->val;
	else if (a->type == ExprType::VAR) {
		const std::string &n = static_cast<VarExpr *>(a)->name;
		VarInfo *v = find(n);
		auto b = binds.find(n);
		auto k = constStrs.find(n);
		if (v && v->global && b != binds.end() && b->second.n == 1 && b->second.isConst && k != constStrs.end()) pat = &k->second;
	}
	if (!pat || getenv("YMM_STRICT_BOXED_LIB")) return "";
	auto it = rxScans.find(*pat);
	if (it != rxScans.end()) return it->second;
	const std::string name = tmp("rxs");
	std::string code;
	if (!rxScanBuild(*pat, name, code)) return rxScans[*pat] = "";
	globals += code;
	return rxScans[*pat] = name;
}

// `let const m := Regex.search(p, s)` in a function, where m is only read as m[<int literal>] and length(m): the groups stay offsets into a copy of s (ylt::RxM),
// no vector of strings is built. The pattern's compiled form is kept at the call site. The old path (a vector) runs for every other use of m.
bool Emitter::rxLet(LetStmt *l, std::string &out) {
	std::vector<Expr *> args;
	const Resolved *rs = nullptr;
	if (getenv("YMM_STRICT_BOXED_LIB") || getenv("YS_NO_PROOFS") || !l->isConst || !l->value || !cur || !cur->f || l->name.compare(0, 5, "self.") == 0 || l->asNarrow || !rxLib(l->value, "search", args, rs) || args.size() != 2) return false;
	if (!l->sty || l->sty->k != TK::List) return false;
	if (!onlyIndexLen(l, true, nullptr, nullptr)) return false;
	// the half-KB RxM in every frame would end a task's 64 KB stack (RecursionError) at a depth where the VM still runs: not in a function that can reach itself, be it through an
	// override or a hook that no call in the text names
	directWrites(nullptr); // fills wMethods
	std::set<const FuncStmt *> seen;
	std::function<bool(const FuncStmt *)> loops = [&](const FuncStmt *g) {
		bool hit = false;
		auto go = [&](const FuncStmt *h) { if (!hit && h) hit = h == cur->f || (seen.insert(h).second && loops(h)); };
		visitStmts(g->body, [](Stmt *) {}, [&](Expr *x) {
			if (hit || !x->res) return;
			if (x->res->kind == Resolved::FunctionValue) { hit = true; return; }
			go(x->res->decl);
			if (x->res->decl) if (auto m = wMethods.find(x->res->decl->name); m != wMethods.end()) for (const FuncStmt *h : m->second) if (sameTree(h, x->res->decl)) go(h);
			if (x->res->kind == Resolved::Constructor) if (auto ci = classes.find(x->res->owner); ci != classes.end()) for (const CInfo *c : ci->second.mro) for (const FuncStmt *h : c->ctors) go(h);
		});
		return hit;
	};
	for (auto &kv : wMethods) if (isHookName(kv.first)) for (const FuncStmt *h : kv.second) if (h == cur->f || (seen.insert(h).second && loops(h))) return false;
	if (loops(cur->f)) return false;
	const std::string &n = l->name;
	int impure = 0, read = 0;
	bool run = false;
	for (auto *a : args) {
		if (!(a->type == ExprType::NUMBER || a->type == ExprType::STRING || a->type == ExprType::VAR)) impure++;
		if (a->type != ExprType::NUMBER && a->type != ExprType::STRING) read++;
		run |= runsCode(a);
	}
	if (impure > 1 || (run && read > 1)) return false;
	Em pat = ex(args[0]), sub = ex(args[1]);
	if (pat.k != K::S || sub.k != K::S) return false;
	VarInfo &vi = declare(n, K::G, true, l->line, l->col, l->sty);
	vi.rx = true;
	out += ind(1) + "ylt::RxM " + vi.cpp + ";\n";
	if (const std::string sc = rxScanFor(args[0]); !sc.empty()) out += ind(1) + "ylt::rxSearchM<" + sc + ">(" + sub.c + ", " + vi.cpp + ");\n";
	else out += ind(1) + "ylt::RegexSearchAt(ylt::rxSite<" + std::to_string(++uniq) + ">(), " + pat.c + ", " + sub.c + ", " + vi.cpp + ", " + std::to_string(l->value->line) + ", " + std::to_string(l->value->col) + ");\n";
	return true;
}

// `let const s := xs.sorted()` of a list of ints that is only read as s[e] and length(s), in a function, the index not in a loop: s is a copy that is not sorted, the
// index reads one element of the sorted order (std::nth_element, ys::NthVec). Equal ints cannot be told apart, so the element is the one the sort gives.
bool Emitter::nthLet(LetStmt *l, std::string &out) {
	int idx = 0, len = 0;
	if (getenv("YS_NO_PROOFS") || !l->isConst || !l->value || !cur || !cur->f || l->name.compare(0, 5, "self.") == 0 || l->asNarrow || l->spec) return false;
	if (l->value->type != ExprType::METHOD_CALL && l->value->type != ExprType::CALL) return false;
	if (kindOf(l->sty) != K::LI || bigT(l->sty) || !onlyIndexLen(l, false, &idx, &len) || idx < 1 || idx > 2) return false;
	Em v = ex(l->value);
	const std::string pre = "ys::sm::l_sorted(", post = ", false)";
	if (v.k != K::LI || v.c.compare(0, pre.size(), pre) != 0 || v.c.size() < pre.size() + post.size() || v.c.compare(v.c.size() - post.size(), post.size(), post) != 0 || v.c[0] == '\001') return false;
	VarInfo &vi = declare(l->name, K::LI, true, l->line, l->col, l->sty);
	out += ind(1) + "ys::NthVec " + vi.cpp + "{" + v.c.substr(pre.size(), v.c.size() - pre.size() - post.size()) + "};\n";
	return true;
}

Em Emitter::libCall(const std::string &owner, const std::string &name, const std::vector<Expr *> &args, TypeP sty, int line, int col) {
	if (owner == "System" && name == "Exit" && args.size() <= 1) { // as `exit()`: the survivors are destroyed, what is written goes out, the other workers are left where they are
		const std::string at = std::to_string(line) + ", " + std::to_string(col);
		if (args.empty()) return Em{"ys::sys_exit(0, " + at + ")", K::N};
		Em v = ex(args[0]);
		if (v.k == K::I && v.big && safeInt(args[0])) { v.c = "(" + v.c + ").v"; v.big = false; }
		if (v.k == K::I && !v.big) return Em{"ys::sys_exit(" + v.c + ", " + at + ")", K::N};
		if (!dtorClasses.empty()) unsup("System.Exit with a status of this type in a program with destructors", line, col);
	}
	return libCall0(owner, name, args, sty, line, col);
}

// A list literal of lists or of values of several kinds (`[[button, "text"]]`, `[Palette.RED, color]`) written as the argument of a library function: the VM's list, filled in order
Em Emitter::libLit(Expr *e) {
	if (e->type != ExprType::LIST || !e->sty || e->sty->k != TK::List || e->sty->args.size() != 1) return ex(e);
	const K k = kindOf(e->sty->args[0]);
	if (k == K::I || k == K::F || k == K::B || k == K::S || k == K::FX || k == K::O) return ex(e);
	std::string s = "([&]() { ys::V _l = ys::V::newlist();";
	for (Expr *x : static_cast<ListExpr *>(e)->elements) s += " ys::V::push(_l, " + vOf(libLit(x), e->line, e->col) + ");";
	return Em{s + " return _l; })()", K::RG, false, e->sty};
}
// An argument of a library function or method. `f(@x)`, a reference out-parameter: x goes in a VM value, the function writes it, x reads it back
Em Emitter::libArg(Expr *a, std::string &refDecls, std::string &refBack) {
	if (a->type != ExprType::OWNERSHIP || static_cast<OwnershipExpr *>(a)->mode != CopyMode::REF) return libLit(a);
	Expr *t = static_cast<OwnershipExpr *>(a)->expr;
	Em place = t->type == ExprType::VAR ? ex(t) : Em{"", K::X};
	const TypeP held = t->sty && t->sty->k == TK::Union ? optInner(t->sty) : nullptr; // (`Pt | None`, `str | None`)
	const bool obj = place.k == K::RG && (libClassType(t->sty) || (t->sty->k == TK::Union && t->sty->args.size() == 2 && t->sty->hasNone() && (libClassType(t->sty->args[0]) || libClassType(t->sty->args[1])))) && !isConstName(static_cast<VarExpr *>(t)->name);
	auto scalar = [](K k) { return k == K::I || k == K::F || k == K::B || k == K::S; };
	if (!(scalar(place.k) || obj || place.k == K::LI || place.k == K::LF || place.k == K::LB || (place.k == K::P && held && scalar(kindOf(held)) && !bigT(held))) || place.big || !t->sty) unsup("reference argument of this kind to a library function", a->line, a->col);
	std::string tv = tmp();
	refDecls += "ys::V " + tv + " = " + vOf(place, a->line, a->col) + "; ";
	Sink sk{"ys::S_TYPED", "", a->line, a->col};
	refBack += place.c + " = " + conv(fromV(tv, t->sty, a->line, a->col), place.k, sk, a->line, a->col, t->sty) + "; ";
	return Em{"ys::make_ref(" + tv + ")", K::RG};
}
Em Emitter::withRefs(const Em &res, const std::string &refDecls, const std::string &refBack) {
	if (refDecls.empty()) return res;
	if (res.k == K::N) return Em{"((void)\001 " + refDecls + res.c + "; " + refBack + "0; }))", K::N};
	std::string rn = tmp();
	return Em{"\001 " + refDecls + "auto " + rn + " = " + res.c + "; " + refBack + rn + "; })", res.k, res.big, res.ty};
}

Em Emitter::libCall0(const std::string &owner, const std::string &name, const std::vector<Expr *> &args, TypeP sty, int line, int col) {
	std::vector<Em> ems;
	std::string refDecls, refBack;
	for (auto *a : args) ems.push_back(libArg(a, refDecls, refBack));
	const std::string where = std::to_string(line) + ", " + std::to_string(col);
	const std::string key = owner + "." + name;
	static const bool boxedOnly = getenv("YMM_STRICT_BOXED_LIB") != nullptr; // benchmarks: the S20 path, every library call through ys::call_mod
	if (owner == "Math" && (name == "Floor" || name == "Ceil" || name == "Trunc") && ems.size() == 1 && !boxedOnly && refDecls.empty() && !getenv("YMM_NO_BI")) { // N9: the VM's own rounding (an int, a BigInt beyond 64 bits), no bridge
		if (ems[0].k == K::I) return ems[0]; // an int is its own floor
		if (ems[0].k == K::F) return Em{"ys::bi_floor(" + ems[0].c + ", " + std::string(name == "Floor" ? "0" : name == "Ceil" ? "1" : "2") + ", " + quote(name) + ", " + where + ")", K::I, true};
	}
	if (owner == "Math" && name == "Abs" && ems.size() == 1 && !boxedOnly && refDecls.empty()) { // the same as abs(x)
		if (ems[0].k == K::F) return Em{"std::fabs(" + ems[0].c + ")", K::F};
		if (ems[0].k == K::I) return Em{"ys::iabs(" + asIntLike(ems[0]) + ")", K::I, true};
	}
	for (const TypedLib &t : typedLibs) {
		if (boxedOnly || !refDecls.empty()) break;
		if (key != t.key || strlen(t.args) != ems.size()) continue;
		std::vector<std::string> tv(ems.size()); // the typed argument
		std::vector<bool> big(ems.size(), false);
		bool ok = true, anyBig = false;
		int impure = 0, read = 0;
		bool run = false;
		for (size_t i = 0; i < ems.size() && ok; i++) {
			const Em &e = ems[i];
			char L = t.args[i];
			if ((L == 'n' || L == 'I') && e.k == K::I && e.big) { big[i] = true; anyBig = true; }
			else if (L == 'n' && e.k == K::F) tv[i] = e.c;
			else if (L == 'n' && e.k == K::I) tv[i] = "(double)(" + e.c + ")";
			else if (L == 'F' && e.k == K::F) tv[i] = e.c;
			else if (L == 'I' && e.k == K::I) tv[i] = e.c;
			else if (L == 'S' && e.k == K::S) tv[i] = e.c;
			else ok = false;
			bool leaf = args[i]->type == ExprType::NUMBER || args[i]->type == ExprType::STRING || args[i]->type == ExprType::VAR;
			if (!leaf) impure++;
			if (args[i]->type != ExprType::NUMBER && args[i]->type != ExprType::STRING) read++;
			run |= runsCode(args[i]);
		}
		if (!ok) continue;
		std::string decls, cond, boxedList;
		const bool order = impure > 1 || (run && read > 1); // C++ does not order the arguments of a call: each is bound in turn
		if (anyBig || order) { // an int that may be a BigInt: bind every argument in order; a small value takes the typed entry, a BigInt the VM's function
			for (size_t i = 0; i < ems.size(); i++) {
				std::string nm = tmp();
				if (big[i]) {
					decls += "ys::IT " + nm + "(" + ems[i].c + "); ";
					cond += (cond.empty() ? "" : " && ") + std::string("!") + nm + ".i.b";
					tv[i] = t.args[i] == 'n' ? "(double)" + nm + ".i.v" : nm + ".i.v";
					boxedList += (i ? ", " : "") + std::string("ys::V::of((ys::I)") + nm + ")";
				} else {
					decls += "auto " + nm + " = " + ems[i].c + "; ";
					Em named = ems[i];
					named.c = nm;
					boxedList += (i ? ", " : "") + vOf(named, line, col);
					if (t.args[i] == 'n' && ems[i].k == K::I) tv[i] = "(double)" + nm;
					else tv[i] = nm;
				}
			}
		}
		std::string list;
		for (size_t i = 0; i < tv.size(); i++) list += (i ? ", " : "") + tv[i];
		if (t.pos) list += std::string(list.empty() ? "" : ", ") + where;
		std::string call = std::string(t.fn) + "(" + list + ")";
		if (key == "Regex.match" || key == "Regex.replace" || key == "Regex.find_all" || key == "Regex.find_iter") call = std::string(t.fn) + "At(ylt::rxSite<" + std::to_string(++uniq) + ">(), " + list + ")"; // the compiled pattern is kept at the call site
		if (key == "Regex.span" || key == "Regex.count") call = std::string(t.fn) + "At(ylt::rxSite<" + std::to_string(++uniq) + ">(), " + tv[0] + ", " + tv[1] + (key == "Regex.span" ? ", " + (tv.size() == 3 ? tv[2] : std::string("0")) : std::string()) + ", " + where + ")"; // (from: 0 when it is not written)
		if (const std::string sc = (key.compare(0, 6, "Regex.") == 0 && tv.size() >= 2) ? rxScanFor(args[0]) : std::string(); !sc.empty()) { // a pattern known now: a scanner in the program, not PCRE2
			if (key == "Regex.span") call = "ylt::rxSpan<" + sc + ">(" + tv[1] + ", " + (tv.size() == 3 ? tv[2] : std::string("0")) + ")";
			else if (key == "Regex.count") call = "ylt::rxCount<" + sc + ">(" + tv[1] + ")";
			else
			if (key == "Regex.match") call = "ylt::rxMatch<" + sc + ">(" + tv[1] + ")";
			else if (key == "Regex.search") call = "ylt::rxSearch<" + sc + ">(" + tv[1] + ")";
			else if (key == "Regex.find_all") call = "ylt::rxFindAll<" + sc + ">(" + tv[1] + ")";
			else if (key == "Regex.find_iter") call = "ylt::rxFindIter<" + sc + ">(" + tv[1] + ")";
			else if (key == "Regex.replace" && tv.size() == 3) call = "ylt::rxReplace<" + sc + ">(ylt::rxSite<" + std::to_string(++uniq) + ">(), " + tv[1] + ", " + tv[2] + ", " + where + ")";
		}
		Em r;
		switch (t.ret) {
		case 'F': r.k = K::F; r.c = call; break;
		case 'I': r.k = K::I; r.c = anyBig ? "ys::mk(" + call + ")" : call; r.big = anyBig; break;
		case 'B': r.k = K::B; r.c = call; break;
		case 'S': r.k = K::S; r.c = call; break;
		case 'N': r.k = K::N; r.c = "((void)" + call + ")"; break;
		case 'L': if (kindOf(sty) != K::LI) continue; r.k = K::LI; r.c = "ys::ivec(" + call + ")"; break;
		case 'V': if (kindOf(sty) != K::G || cppT(sty) != "std::vector<ys::Cp<std::string>>") continue; r.k = K::G; r.c = "ys::strvec(" + call + ")"; break;
		case 'W': if (kindOf(sty) != K::G || cppT(sty) != "std::vector<ys::Cp<std::vector<ys::Cp<std::string>>>>") continue; r.k = K::G; r.c = "ys::striter(" + call + ")"; break;
		default: break;
		}
		if (kindOf(sty) != r.k) continue;
		if (order && !anyBig) r.c = "\001 " + decls + r.c + "; })";
		if (anyBig) {
			Em bx = fromV("ys::call_mod(" + quote(owner) + ", " + quote(name) + ", {" + boxedList + "}, " + where + ")", sty, line, col);
			r.c = "\001 " + decls + "(" + cond + ") ? " + r.c + " : " + bx.c + "; })";
			r.big = bx.big;
		}
		return r;
	}
	std::string list;
	for (size_t i = 0; i < ems.size(); i++) list += (i ? ", " : "") + vOf(ems[i], line, col);
	Em res = fromV("ys::call_mod(" + quote(owner) + ", " + quote(name) + ", {" + list + "}, " + where + ")", sty, line, col);
	return withRefs(res, refDecls, refBack);
}

Em Emitter::callExpr(CallExpr *c) {
	if (c->nativeSpec) return nativeCtor(c); // D187: `bitset[N]()` / `ordered_map[K, V]()`
	{ Em cr; if (concCallEmit(c, cr)) return cr; }
	if (c->res && c->res->kind == Resolved::FunctionValue) return callValue(c);
	if (c->callee) unsup("call of a value", c->line, c->col);
	if (!c->res) unsup("unresolved call", c->line, c->col);
	if (c->res->kind != Resolved::UserFunction && c->res->kind != Resolved::ImportedFunction && c->res->kind != Resolved::Constructor)
		for (auto *a : c->args)
			if (a->type == ExprType::SPREAD) unsup("spread argument", c->line, c->col);
	auto named = [&](Expr *a) { return a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON; };
	std::string where = loc(c);
	// an `@x` written at the call belongs to the callee's `@` parameter only (for any other the VM aliases or types the argument in ways the types do not show:
	// `typeof(@s)`, checker finding F4); a deep-copy argument to an `@` parameter is a copy. Not matched: refused (S15)
	unsigned refMask = 0; // S24: `f(@x)` for a plain scalar parameter: the VM binds the caller's variable; the call goes to a copy of f whose parameter is a reference
	for (size_t i = 0; i < c->modes.size() && i < c->args.size(); i++) {
		if (c->modes[i] == CopyMode::SHALLOW) continue;
		if (c->res->kind == Resolved::Builtin && c->name == "swap") continue; // handled below
		if (c->res->kind == Resolved::Builtin && c->modes[i] == CopyMode::REF && c->args.size() == 1 && c->args[0]->type == ExprType::VAR && find(static_cast<VarExpr *>(c->args[0])->name) && (c->name == "typeof" || c->name == "isConst" || c->name == "isLocked")) continue; // S24: handled below
		bool refParam = c->res->decl && i < c->res->decl->params.size() && c->res->decl->params[i].mode == CopyMode::REF;
		if (c->modes[i] == CopyMode::REF && !refParam && c->res->kind == Resolved::UserFunction && c->res->decl && i < c->res->decl->params.size() && i < 31) {
			const ParamSpec &pp = c->res->decl->params[i];
			K pk = kindOf(pp.sty);
			if (pp.mode == CopyMode::DEEP) continue; // `$x` copies whatever is passed: the mark does nothing
			if (pp.mode == CopyMode::SHALLOW && !pp.isVariadic && !pp.isKwargs && (pk == K::I || pk == K::F || pk == K::B || pk == K::S || isList(pk) || pk == K::D || pk == K::SE || pk == K::O) && !bigT(pp.sty) && c->args[i]->type != ExprType::SPREAD) { refMask |= 1u << i; continue; }
		}
		if ((c->modes[i] == CopyMode::REF) != refParam) unsup(c->modes[i] == CopyMode::REF ? "an @ argument to a parameter that is not a reference parameter" : "a deep-copy argument to a reference parameter", c->line, c->col);
	}
	switch (c->res->kind) {
	case Resolved::UserFunction: case Resolved::ImportedFunction: {
		auto it = fns.find(c->res->decl);
		if (it == fns.end()) unsup("call of a function outside the file", c->line, c->col);
		if ((it->second.cellTwin || it->second.refTwin) && twinKept.count(c) && !twinOk.count(c)) unsup("a generic call whose result the VM shares, kept here (a returned call, an element of a literal, an operand of and / or ...)", c->line, c->col);
		if (nameErrCalls.count(c) && !bigT(c->sty) && it->second.ret != K::X)
			return Em{"ys::raise_as<" + cppK(it->second.ret, c->sty) + ">(\"NameError\", " + quote("Undefined variable '" + c->name + "'") + ", " + std::to_string(c->line) + ", " + std::to_string(c->col) + ")", it->second.ret, false, c->sty};
		if (c->args.size() == 1 && c->args[0]->type == ExprType::SPREAD && !static_cast<SpreadExpr *>(c->args[0])->isDict && it->second.f && !it->second.cls && !rebound.count(it->second.f->name)) {
			// LT2: `f(*xs)` with xs a list of ints or floats and a function of plain parameters of that type: the length is checked at run time as the VM's binder does
			FuncStmt *fd = it->second.f;
			Expr *se = static_cast<SpreadExpr *>(c->args[0])->expr;
			Em lst = ex(se);
			bool okk = (lst.k == K::LI || lst.k == K::LF) && !fd->params.empty() && !fd->isCached;
			for (auto &p : fd->params) if (p.mode == CopyMode::REF || p.isVariadic || p.isKwargs || p.defaultValue || bigT(p.sty) || kindOf(p.sty) != (lst.k == K::LI ? K::I : K::F)) okk = false;
			if (okk && ( it->second.wide || bigT(fd->retSty) || !(it->second.ret == K::I || it->second.ret == K::F || it->second.ret == K::B || it->second.ret == K::S || it->second.ret == K::N))) okk = false;
			if (okk) {
			std::string sp = tmp(), names, as;
			for (size_t i = 0; i < fd->params.size(); i++) { names += (i ? ", " : "") + quote(fd->params[i].name); as += (i ? ", " : "") + sp + "[" + std::to_string(i) + "]"; }
			std::string at = std::to_string(c->line) + ", " + std::to_string(c->col), np = std::to_string(fd->params.size());
			return Em{"\001 auto " + sp + " = " + lst.c + "; static const char *const " + sp + "n[] = {" + names + "}; if (" + sp + ".size() < " + np + ") ys::raise(\"MissingArgumentError\", std::string(\"Missing required argument '\") + " + sp + "n[" + sp + ".size()] + \"'\", " + at + "); if (" + sp + ".size() > " + np + ") ys::raise(\"TooManyArgumentsError\", \"Too many arguments: '" + fd->name + "' takes " + np + " but \" + std::to_string(" + sp + ".size()) + \" were given\", " + at + "); " + it->second.cpp + "(" + as + "); })", it->second.ret, false, c->sty};
			}
		}
		if (c->args.size() == 1 && c->args[0]->type == ExprType::SPREAD && !static_cast<SpreadExpr *>(c->args[0])->isDict && it->second.f && !it->second.cls && !rebound.count(it->second.f->name) && !refMask) {
			// 8J: `f(*xs)` of a function with defaults and / or a variadic tail: one call per length, the binder's own errors for a length that does not fit
			FuncStmt *fd = it->second.f;
			Expr *se = static_cast<SpreadExpr *>(c->args[0])->expr;
			Em lst = ex(se);
			K ek = lst.k == K::LI ? K::I : lst.k == K::LF ? K::F : lst.k == K::LB ? K::B : K::X;
			bool ok = ek != K::X && !fd->params.empty() && !fd->isCached && !(it->second.wide || bigT(fd->retSty));
			size_t nfix = 0, req = 0;
			bool hasVar = false;
			for (auto &p : fd->params) {
				if (p.isKwargs || p.mode != CopyMode::SHALLOW || bigT(p.sty)) { ok = false; break; }
				if (p.isVariadic) { hasVar = true; TypeP lt = variadicList(p); if (!lt || kindOf(lt) != lst.k) ok = false; continue; }
				if (hasVar || kindOf(p.sty) != ek) ok = false;
				nfix++;
				if (!p.defaultValue) req = nfix;
			}
			K rk = it->second.ret;
			if (ok && !(rk == K::I || rk == K::F || rk == K::B || rk == K::S || rk == K::N)) ok = false;
			if (ok && (hasVar || req < nfix)) { // (the all-plain shape is the LT2 block above)
				std::string sp = tmp(), at = std::to_string(c->line) + ", " + std::to_string(c->col);
				const char *ect = ek == K::I ? "long long" : ek == K::F ? "double" : "bool";
				std::string R = rk == K::N ? "void" : cppK(rk, c->sty);
				std::string pre = "\001 auto " + sp + " = " + lst.c + ";";
				push();
				std::vector<Expr *> av;
				for (size_t i = 0; i < nfix; i++) {
					std::string nm = "__sp" + std::to_string(i) + "_" + sp;
					VarInfo &vi = declare(nm, ek, false, c->line, c->col, fd->params[i].sty);
					pre += std::string(" ") + ect + " " + vi.cpp + " = " + sp + ".size() > " + std::to_string(i) + " ? (" + ect + ")" + sp + "[" + std::to_string(i) + "] : (" + ect + ")0;";
					auto *v = new VarExpr(nm);
					v->sty = fd->params[i].sty; v->line = c->line; v->col = c->col;
					av.push_back(v);
				}
				Expr *tailSp = nullptr;
				if (hasVar) {
					TypeP lt = nullptr;
					for (auto &p : fd->params) if (p.isVariadic) lt = variadicList(p);
					std::string nm = "__tl_" + sp;
					VarInfo &vi = declare(nm, lst.k, false, c->line, c->col, lt);
					pre += " " + cppT(lt) + " " + vi.cpp + "(" + sp + ".size() > " + std::to_string(nfix) + " ? " + sp + ".begin() + " + std::to_string(nfix) + " : " + sp + ".end(), " + sp + ".end());";
					auto *v = new VarExpr(nm);
					v->sty = lt; v->line = c->line; v->col = c->col;
					tailSp = new SpreadExpr(v, false);
					tailSp->sty = lt; tailSp->line = c->line; tailSp->col = c->col;
				}
				auto call = [&](size_t n, bool tail) {
					std::vector<Expr *> args(av.begin(), av.begin() + n);
					if (tail) args.push_back(tailSp);
					Em e = bindCall(it->second, args, c->line, c->col, "", it->second.cpp, it->second.ret);
					return rk == K::N ? "(void)(" + e.c + ")" : e.c;
				};
				auto raiseE = [&](const std::string &ty, const std::string &msg) { return "ys::raise_as<" + R + ">(\"" + ty + "\", " + msg + ", " + at + ")"; };
				std::string chain;
				std::string names;
				for (auto &p : fd->params) if (!p.isVariadic) names += (names.empty() ? "" : ", ") + quote(p.name);
				for (size_t n = 0; n < nfix; n++) {
					std::string br = n < req ? raiseE("MissingArgumentError", "std::string(\"Missing required argument '" + fd->params[n].name + "'\")") : call(n, false);
					chain += sp + ".size() == " + std::to_string(n) + " ? " + (rk == K::N && n < req ? "(void)" : "") + "(" + br + ") : ";
				}
				if (hasVar) chain += call(nfix, true);
				else chain += sp + ".size() == " + std::to_string(nfix) + " ? " + call(nfix, false) + " : " + raiseE("TooManyArgumentsError", "std::string(\"Too many arguments: '" + fd->name + "' takes " + std::to_string(nfix) + " but \") + std::to_string(" + sp + ".size()) + \" were given\"");
				pop();
				return Em{pre + " " + chain + "; })", rk, false, c->sty};
			}
		}
		for (size_t i = 0; i < c->args.size() && i < c->modes.size(); i++) if (c->modes[i] == CopyMode::REF) atArgs.insert(c->args[i]);
		unsigned cmask = 0; // LT1: a const variable given to a plain scalar reference parameter
		if (it->second.f && !refMask) for (size_t i = 0; i < c->args.size() && i < it->second.f->params.size() && i < 31; i++) {
			Expr *x = c->args[i];
			if (x->type == ExprType::OWNERSHIP) x = static_cast<OwnershipExpr *>(x)->expr;
			const ParamSpec &pp = it->second.f->params[i];
			if (pp.mode != CopyMode::REF || pp.isConst || x->type != ExprType::VAR) continue; // (`@const x` takes a const variable as it is)
			K pk = kindOf(pp.sty);
			const bool other = !isConstName(static_cast<VarExpr *>(x)->name); // a const parameter or loop variable
			if (other && (!gConstVar.count(x) || pk == K::O || !writesParam(it->second.f, pp.name))) continue;
			auto bi = binds.find(static_cast<VarExpr *>(x)->name);
			VarInfo *cv = find(static_cast<VarExpr *>(x)->name);
			if ((!other && (anyLambda || bi == binds.end() || bi->second.n != 1 || bi->second.odd || !bi->second.isConst)) || !cv || cv->constRef || cv->k != pk || !(pk == K::I || pk == K::F || pk == K::B || pk == K::S) || bigT(pp.sty) || pp.isVariadic || pp.isKwargs || cv->boxed || cv->dyn) unsup("a const variable passed with @ (the VM raises ConstError)", c->line, c->col);
			cmask |= 1u << i;
		}
		if (refMask) {
			FnInfo *v = refVariant(it->second, refMask, c->line, c->col);
			return bindCall(*v, c->args, c->line, c->col, "", v->cpp, v->ret);
		}
		if (constTags && it->second.f && !refMask && !cmask) { // an inner list whose cell may be const, or a cell parameter handed on
			unsigned kmask = 0;
			for (size_t i = 0; i < c->args.size() && i < it->second.f->params.size() && i < 30; i++) {
				Expr *x = c->args[i];
				if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF) x = static_cast<OwnershipExpr *>(x)->expr;
				const ParamSpec &pp = it->second.f->params[i];
				if (pp.mode != CopyMode::REF || pp.isConst || pp.isVariadic || pp.isKwargs || !writesParam(it->second.f, pp.name)) continue;
				if ((x->type == ExprType::VAR || x->type == ExprType::INDEX) && rowArg(x, pp, it->second.f, false)) kmask |= 1u << i;
			}
			if (kmask) {
				FnInfo *v = cellVariant(it->second, kmask, c->line, c->col);
				return bindCall(*v, c->args, c->line, c->col, "", v->cpp, v->ret);
			}
		}
		if (cmask) {
			FnInfo *v = constVariant(it->second, cmask, c->line, c->col);
			return bindCall(*v, c->args, c->line, c->col, "", v->cpp, v->ret);
		}
		if (!it->second.cls && it->second.f && rebound.count(it->second.f->name)) return bindCall(it->second, c->args, c->line, c->col, "", "gfn_" + it->second.f->name, it->second.ret); // LT2
		if (verCalc.count(c) && !exactMode) { // D236: the loop has proved everything the helper does with these arguments
			if (std::find(pendingExact.begin(), pendingExact.end(), it->second.f) == pendingExact.end()) pendingExact.push_back(it->second.f);
			return bindCall(it->second, c->args, c->line, c->col, "", it->second.cpp + "__x", it->second.ret);
		}
		return bindCall(it->second, c->args, c->line, c->col, "", it->second.cpp, it->second.ret);
	}
	case Resolved::Magic: {
		auto it = fns.find(c->res->decl);
		if (it == fns.end() || !it->second.cls) unsup("__call__ outside the file", c->line, c->col);
		std::string recv;
		if (c->callee) {
			if (!classOfType(c->callee->sty)) unsup("call of this value", c->line, c->col);
			recv = objRef(c->callee);
		} else {
			VarInfo *vi = find(c->name);
			if (!vi || vi->k != K::O) unsup("call of this name", c->line, c->col);
			recv = vi->cpp;
		}
		return bindCall(it->second, c->args, c->line, c->col, recv, it->second.cpp, it->second.ret);
	}
	case Resolved::Constructor: {
		auto ci = classes.find(c->res->owner);
		if (ci == classes.end() && !c->callee && isBuiltinErr(c->res->owner) && !isWarnName(c->res->owner) && c->args.size() <= 2) { // LT1: `ValueError("m")` / `ValueError("m", 42)` as a value
			std::string msg = "std::string()", code = "0";
			bool hasCode = c->args.size() == 2;
			for (auto *a : c->args) if (a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON) unsup("named argument to an error constructor", c->line, c->col);
			if (!c->args.empty()) { Em m = ex(c->args[0]); if (m.k != K::S) unsup("error message that is not a string", c->line, c->col); msg = fmtAny(m, c->line, c->col); }
			if (hasCode) { Em n = ex(c->args[1]); if (n.k != K::I || n.big) unsup("error code that is not a small int", c->line, c->col); code = n.c; }
			std::string pre;
			if (hasCode && runsCode(c->args[1])) { std::string m = tmp(); pre = "\001 std::string " + m + " = " + msg + "; "; msg = m; } // the message first
			return Em{pre + "ys::make_error(" + quote(c->res->owner) + ", " + msg + ", " + (hasCode ? "true" : "false") + ", " + code + ", 0, 0)" + (pre.empty() ? "" : "; })"), K::ER};
		}
		if (ci == classes.end()) unsup("constructor of a class outside the file", c->line, c->col);
		FuncStmt *d = const_cast<FuncStmt *>(c->res->decl);
		return newObject(ci->second, d, c->args, c->line, c->col);
	}
	case Resolved::Builtin: {
		const std::string &n = c->res->name;
		if (n == "dict" && !c->args.empty() && named(c->args[0])) { // `dict("a": 1)`: the dict literal {"a": 1}
			std::vector<std::pair<Expr *, Expr *>> items;
			for (auto *a : c->args) {
				if (!named(a)) unsup("named argument to a built-in", c->line, c->col);
				items.push_back({static_cast<BinExpr *>(a)->left, static_cast<BinExpr *>(a)->right});
			}
			DictExpr de(items);
			de.line = c->line; de.col = c->col; de.sty = c->sty;
			return ex(&de);
		}
		for (auto *a : c->args)
			if (named(a) && !isPrintFn(n)) unsup("named argument to a built-in", c->line, c->col); // (`%sep` of a print stays one)
		if (n == "pair" || (n == "dict" && !c->args.empty() && c->args[0]->sty && c->args[0]->sty->k == TK::Pair)) { // the VM's own opaque pair object; `dict(pair(...), ...)` builds the dict there and reads it back
			std::string as;
			for (size_t i = 0; i < c->args.size(); i++) as += (i ? ", " : "") + vOf(ex(c->args[i]), c->line, c->col);
			std::string call = "ys::call_func(" + quote(n) + ", {" + as + "}, " + std::to_string(c->line) + ", " + std::to_string(c->col) + ")";
			if (n == "pair") return Em{call, K::RG, false, c->sty};
			return fromV(call, c->sty, c->line, c->col);
		}
		if ((n == "vector" || n == "range") && c->args.size() == 1 && !c->callee && c->sty && c->args[0]->sty && kindOf(c->args[0]->sty) == K::O && c->args[0]->sty->k == TK::Class) { // the class's own __to_vector__ / __to_range__: its result is the value
			FnInfo *th = dunderOn(c->args[0]->sty, "__to_" + n + "__");
			if (th && th->f->params.empty() && th->f->retSty && kindOf(c->sty) == (n == "vector" ? K::VC : K::RG) && kindOf(th->f->retSty) == kindOf(c->sty) && (n == "range" || vecChar(th->f->retSty) == vecChar(c->sty)) && !mayBeNull(c->args[0])) {
				Em v = ex(c->args[0]);
				std::string o = tmp();
				return Em{"\001 auto " + o + " = (" + v.c + "); " + o + "->" + th->cpp + "(); })", kindOf(c->sty), false, c->sty};
			}
		}
		if (n == "vector") return vecCall(c);
		if (fwFromName(n) != FW_NONE) return fxCall(c, fwFromName(n));
		if (isPrintFn(n)) {
			std::vector<Expr *> args = c->args; // the values, then the separator (evaluated last)
			Expr *sepE = nullptr;
			if (!args.empty() && args.back()->type == ExprType::BINARY && static_cast<BinExpr *>(args.back())->argForm == '%') sepE = args.back() = static_cast<BinExpr *>(args.back())->right;
			const size_t shown = args.size() - (sepE ? 1 : 0);
			std::string s = "\001 ", post;
			const std::string lb = tmp(); // A10: the items of the line go through one buffer; an item whose formatting can run user code flushes it first, so the order of output is unchanged
			const std::string sepV = sepE ? tmp() : "", sep = sepE ? lb + ".s(" + sepV + "); " : lb + ".sp(); ", fl = lb + ".flush(); ";
			const bool toErr = n[0] == 'e'; // eprint / eprintln: the same line, written to stderr (ys::LBE, ys::eout)
			const std::string outFn = toErr ? "ys::eout(" : "ys::out(";
			std::string items; // the same line as one ys::Line when every argument is an int, float, bool or string (no user code runs while it is formatted)
			bool oneLine = shown && !bindInTurn(args);
			for (size_t i = 0; i < shown; i++) {
				if (VarInfo *ev = erefOf(args[i])) {
					oneLine = false; // a reference that can die prints NoType (S20)
					std::string t = tmp();
					K ek = ev->k;
					s += "auto " + t + " = " + ev->cpp + (isList(ek) && ev->ty ? ".ref(); " : ".val(); "); // ruling 4: a dead reference raises ReferenceError here, before anything of this line is printed
					post += (i ? sep : "") + fl + outFn + fmtAny(Em{t, ek, false, ev->ty}, c->line, c->col) + "); ";
					continue;
				}
				if (args[i]->type == ExprType::COMPREHENSION) { compSinkExpr = args[i]; compSinkPrint = true; }
				if (args[i]->type == ExprType::VAR && args[i]->sty && args[i]->sty->k == TK::ClassObj && !find(static_cast<VarExpr *>(args[i])->name) && classes.count(static_cast<VarExpr *>(args[i])->name)) { // LT1: a class prints as <class 'Name'>
					oneLine = false;
					post += (i ? sep : "") + lb + ".s(std::string(" + strLit("<class '" + static_cast<VarExpr *>(args[i])->name + "'>") + ")); ";
					continue;
				}
				printArg = args[i];
				printSiblings = &args;
				const K argK = args[i]->sty ? kindOf(args[i]->sty) : K::X;
				TempObj owner(*this, argK == K::I || argK == K::F || argK == K::B || argK == K::FX || (argK == K::S && i + 1 == args.size()) || rawEm.count(args[i]) ? nullptr : args[i]); // (an argument the operand sequencing already hoisted has its owner: a second one would run the call again)
				if (owner.obj) { oneLine = false; s += owner.pre; }
				Em v = ex(args[i]);
				if (i + 1 < args.size() && args[i]->sty && rebinds(effOf(std::vector<Expr *>(args.begin() + i + 1, args.end())), args[i], false)) {
					std::string bind, place;
					if (holdPlace(args[i], bind, place)) { // read when the line is printed: what a later argument changes in place shows, a new value does not
						oneLine = false;
						s += bind;
						post += (i ? sep : "") + fl + outFn + fmtAny(Em{place, v.k, false, v.ty ? v.ty : args[i]->sty}, c->line, c->col) + "); ";
						printArg = nullptr; printSiblings = nullptr; compSinkExpr = nullptr;
						continue;
					}
				}
				printArg = nullptr;
				printSiblings = nullptr;
				compSinkExpr = nullptr;
				if (varTuple.count(args[i])) v = Em{"ys::tuple_fix(" + fmtAny(v, c->line, c->col) + ", (long long)(" + v.c + ").size())", K::S};
				std::string t = tmp();
				if (!lateText.empty()) { oneLine = false; s += "auto " + t + " = " + v.c + "; "; post += (i ? sep : "") + fl + outFn + lateText + t + "))); "; lateText.clear(); continue; }
				// ys::IT: a BigInt temporary is freed if a later argument raises. A scalar is copied now (a string stays shared: a later argument can change it in place) (`println(c.tick().n, c.tick().n)`: the VM pushes the value of each argument in turn, S15 n05)
				// a string is copied too unless a later argument calls a method on a string (an in-place change shows in the earlier argument: `fuzz_regress`); `s += x` makes a new string (fuzz --s15)
				bool strShared = false;
				if (v.k == K::S) for (size_t j = i + 1; j < args.size(); j++)
					visit(args[j], [&](Expr *x) { if (x->type == ExprType::METHOD_CALL && static_cast<MethodCallExpr *>(x)->object->sty && static_cast<MethodCallExpr *>(x)->object->sty->k == TK::Str) strShared = true; });
				if (v.k == K::S && strShared) oneLine = false;
				bool late = false; // a later argument can run user code that changes the variable this one reads: it is copied now
				for (size_t j = i + 1; j < args.size(); j++)
					visit(args[j], [&](Expr *x) {
						auto scalar = [](Expr *y) { K yk = y && y->sty ? kindOf(y->sty) : K::U; return yk == K::I || yk == K::F || yk == K::B || yk == K::S; };
						switch (x->type) {
						case ExprType::VAR: case ExprType::NUMBER: case ExprType::BOOL: case ExprType::STRING: case ExprType::TERNARY: case ExprType::GET: break;
						case ExprType::INDEX: { Expr *base = static_cast<IndexExpr *>(x)->base; K bk = base && base->sty ? kindOf(base->sty) : K::U; late |= !(isList(bk) || bk == K::S || bk == K::D || bk == K::M); break; } // an object's index runs user code
						case ExprType::BINARY: { auto *b = static_cast<BinExpr *>(x); late |= !((!b->left || scalar(b->left)) && scalar(b->right)); break; }
						case ExprType::CALL: { auto *cl = static_cast<CallExpr *>(x); late |= !(cl->res && cl->res->kind == Resolved::Builtin && (cl->res->name == "length" || cl->res->name == "abs" || cl->res->name == "min" || cl->res->name == "max" || cl->res->name == "string" || cl->res->name == "int" || cl->res->name == "float")); break; }
						default: late = true; break;
						}
					});
				ExprType at = args[i]->type;
				late &= !(at == ExprType::NUMBER || at == ExprType::BOOL || at == ExprType::STRING);
				if (v.k == K::I || v.k == K::F || v.k == K::B || v.k == K::S) items += (i ? ", " : "") + (v.big ? "ys::IT{" + v.c + "}" : v.k == K::F ? "ys::fmt_f(" + v.c + ")" : v.k == K::B ? "ys::fmt_b(" + v.c + ")" : late && v.k == K::I ? "int64_t(" + v.c + ")" : late && v.k == K::S ? "std::string(" + v.c + ")" : v.c);
				else oneLine = false;
				if (v.k == K::N && v.ty && v.ty->k == TK::None && !v.c.empty()) { // a call that returns nothing: it runs now, the value printed is None
					s += "(void)(" + v.c + "); ";
					post += (i ? sep : "") + lb + ".s(std::string(\"None\")); ";
					continue;
				}
				s += (v.big ? "ys::IT " : (v.k == K::I || v.k == K::F || v.k == K::B || (v.k == K::S && !strShared) || (late && (v.k == K::O || v.k == K::T || v.k == K::U || v.k == K::P || v.k == K::NM || v.k == K::FX))) ? "auto " : "auto &&") + t + " = " + v.c + "; ";
				bool plain = v.k == K::I || v.k == K::F || v.k == K::B || v.k == K::S; // formatting these cannot run user code
				std::string item = fmtAny(Em{t, v.k, v.big, v.ty}, c->line, c->col);
				if (v.k == K::I && !v.big) post += (i ? sep : "") + lb + ".i(" + t + "); ";
				else if (plain) post += (i ? sep : "") + lb + ".s(" + item + "); ";
				else post += (i ? sep : "") + fl + outFn + item + "); ";
			}
			std::string between;
			if (sepE) {
				Em v = ex(sepE);
				if (v.k != K::S) unsup("a separator that is not a str", sepE->line, sepE->col);
				between = v.c;
			}
			if (oneLine) return Em{"ys::Line{" + items + "}." + (sepE ? "sep(" + between + ")." : "") + n + "()", K::N};
			if (sepE) s += "const std::string " + sepV + " = " + between + "; ";
			s += std::string(toErr ? "ys::LBE " : "ys::LB ") + lb + "; " + post;
			s += (n == "println" || n == "eprintln") ? lb + ".nl(); " : fl;
			s += "})";
			return Em{s, K::N};
		}
		if (n == "length" && c->args.size() == 1) {
			Em v = ex(c->args[0]);
			if (const std::string &t = tableOf(v, c->args[0]); !t.empty()) v.c = t;
			if (const std::string pre = "ys::ivec(ylt::RegexSpanAt("; v.k == K::LI && v.c.compare(0, pre.size(), pre) == 0 && v.c.size() > pre.size() + 2 && v.c.compare(v.c.size() - 2, 2, "))") == 0) // length(Regex.span(p, s)): the size, no list built
				return Em{"((long long)ylt::RegexSpanLenAt(" + v.c.substr(pre.size(), v.c.size() - pre.size() - 1) + ")", K::I};
			if (v.k == K::S || v.k == K::M || isList(v.k) || v.k == K::G || v.k == K::LO || v.k == K::D || v.k == K::SE || v.k == K::LX) return Em{"((long long)(" + v.c + ").size())", K::I};
			if (v.k == K::T || v.k == K::TO) return Em{"ys::tlen(" + v.c + ")", K::I};
			if (v.k == K::VC) return Em{"ys::vec_len(" + v.c + ")", K::I};
			if (v.k == K::TL) return Em{"((void)(" + v.c + "), (long long)" + std::to_string(v.ty->args.size()) + ")", K::I};
			if (const std::string made = "ys::bytes_str("; v.k == K::RG && c->args[0]->type == ExprType::CALL && v.c.compare(0, made.size(), made) == 0) return Em{"((long long)(" + v.c.substr(made.size(), v.c.size() - made.size() - 1) + ").size())", K::I}; // length(bytes(text))
			if (v.k == K::RG && c->args[0]->sty && c->args[0]->sty->k == TK::Bytes) return Em{"ys::blen(" + v.c + ")", K::I};
			if (v.k == K::RG) return fromV("ys::call_func(\"length\", {" + v.c + "}, " + where + ")", c->sty, c->line, c->col);
			if (v.k == K::O && v.ty) if (FnInfo *th = dunderOn(v.ty, "__count__")) { // the class's __count__: an int that is not negative and fits in 64 bits
				K rk = kindOf(th->f->retSty);
				const char *tn = rk == K::F ? "float" : rk == K::S ? "string" : rk == K::B ? "bool" : nullptr;
				if (rk != K::I && !tn) unsup("__count__ that does not return an int", th->f->line, th->f->col);
				if (rk == K::I && bigT(th->f->retSty)) unsup("__count__ that returns a bigint", th->f->line, th->f->col);
				std::string o = tmp(), call = o + "->" + th->cpp + "()";
				if (rk != K::I) return Em{"\001 auto " + o + " = (" + v.c + "); (void)(" + call + "); (ys::raise(\"TypeError\", " + quote(std::string("__count__ must return an int, not ") + tn) + ", " + where + "), 0LL); })", K::I};
				return Em{"\001 auto " + o + " = (" + v.c + "); long long _n = " + call + "; if (_n < 0) ys::raise(\"ValueError\", \"__count__ must return a non-negative int that fits in 64 bits\", " + where + "); _n; })", K::I};
			}
			unsup("length of this type", c->line, c->col);
		}
		if (n == "bigint" && !c->callee && c->args.size() == 1 && c->args[0]->sty && c->args[0]->sty->k == TK::Int && !bigT(c->args[0]->sty) && !getenv("YMM_NO_BI")) { // bigint(<int>) is the int itself, as in the VM, without the bridge
			Em v = ex(c->args[0]);
			if (v.k == K::I && !v.big) return Em{"ys::mk((ys::i64)(" + v.c + "))", K::I, true, c->sty}; // the VM's bigint(n) of an int that fits is that int
		}
		if (n == "bigint" && !c->callee && c->args.size() == 1 && c->args[0]->sty && c->args[0]->sty->k == TK::Str && !getenv("YMM_NO_BI")) { // bigint(<str>): up to 18 digits are the int itself, the rest is the VM's function
			Em v = ex(c->args[0]);
			if (v.k == K::S) return Em{"ys::bigint_str(" + v.c + ", " + where + ")", K::I, true, c->sty};
		}
		if ((n == "int" || n == "float" || n == "bool" || n == "string") && c->args.size() == 1) {
			Em v = ex(c->args[0]);
			if (n == "string") return Em{fmtAny(v, c->line, c->col), K::S};
			if (n == "bool") return Em{truthy(v), K::B};
			if (v.k == K::FX) { // a plain number with the same value (a uint64 past int64 is a BigInt)
				uint8_t fk = fxK(v.ty);
				if (n == "float") return Em{fk == FW_U64 ? "ys::tof(ys::fx::u64_to_I(" + v.c + "))" : "(double)(" + v.c + ")", K::F};
				if (fwIsFloat(fk)) return Em{"ys::d2i((double)(" + v.c + "), " + where + ")", K::I, true};
				if (fk == FW_U64) return n == "int" ? Em{"ys::fx::u64_int(" + v.c + ", " + where + ")", K::I} : Em{"ys::fx::u64_to_I(" + v.c + ")", K::I, true};
				return Em{"(long long)(" + v.c + ")", K::I};
			}
			if (v.k == K::O && (n == "int" || n == "float")) { // the class's own __to_int__ / __to_float__ (the VM insists on an int / a number)
				FnInfo *th = v.ty ? dunderOn(v.ty, n == "int" ? "__to_int__" : "__to_float__") : nullptr;
				if (!th) unsup(n + "() of an object without the hook", c->line, c->col);
				K rk = kindOf(th->f->retSty);
				std::string o = tmp();
				std::string call = o + "->" + th->cpp + "()";
				if (n == "int" ? !(rk == K::I) : !(rk == K::I || rk == K::F)) { // the VM runs the hook, then refuses its result
					const char *tn = rk == K::F ? "float" : rk == K::S ? "string" : rk == K::B ? "bool" : nullptr;
					if (!tn || (n == "float" && rk == K::B)) unsup(std::string("__to_") + n + "__ that does not return " + (n == "int" ? "an int" : "a number"), th->f->line, th->f->col);
					return Em{"\001 auto " + o + " = (" + v.c + "); (void)(" + call + "); (ys::raise(\"TypeError\", " + quote(std::string("__to_") + n + "__ must return " + (n == "int" ? "an int" : "a number") + ", not " + tn) + ", " + where + "), " + (n == "int" ? "0LL" : "0.0") + "); })", n == "int" ? K::I : K::F};
				}
				bool big = rk == K::I && bigT(th->f->retSty);
				if (n == "float" && rk == K::I) call = big ? "ys::tof(" + call + ")" : "(double)(" + call + ")";
				Em r{"\001 auto " + o + " = (" + v.c + "); " + call + "; })", n == "int" ? K::I : K::F};
				if (n == "int") { r.big = big; if (big) r.ty = th->f->retSty; }
				return r;
			}
			if (n == "float") {
				if (v.k == K::I || v.k == K::F || v.k == K::B) return Em{asDouble(v), K::F};
				if (v.k == K::S && !getenv("YMM_NO_BI")) return Em{"ys::bi_float_str(" + v.c + ", " + where + ")", K::F}; // N9: the VM's rules, no bridge
				if (v.k == K::S) return Em{"ys::as_f(ys::call_func(\"float\", {ys::V::of(" + v.c + ")}, " + where + "))", K::F};
				if (numUnionV(v)) return Em{"ys::as_f(ys::call_func(\"float\", {ys::vof(" + v.c + ")}, " + where + "))", K::F}; // `int | bigint | float`: the VM's own float()
				unsup("float() of this type", c->line, c->col);
			}
			if (numUnionV(v)) return Em{"ys::as_I(ys::call_func(\"int\", {ys::vof(" + v.c + ")}, " + where + "))", K::I, true}; // `int | bigint | float` (or the part of it a test left): the VM's own int()
			if (v.k == K::I) return v.big ? Em{"ys::int_v(" + v.c + ", " + where + ")", K::I} : v; // what comes back fits 64 bits
			if (v.k == K::B) return Em{"(long long)(" + v.c + ")", K::I};
			if (v.k == K::F) return Em{"ys::d2i(" + v.c + ", " + where + ")", K::I, true};
			if (v.k == K::S && !getenv("YMM_NO_BI")) { // N9
				if (Expr *a0 = c->args[0]; a0->type == ExprType::INDEX && static_cast<IndexExpr *>(a0)->base->type == ExprType::VAR && static_cast<IndexExpr *>(a0)->index->type == ExprType::NUMBER) { // a group of an in-place match: up to 18 digits are read without making the text
					VarInfo *mv = find(static_cast<VarExpr *>(static_cast<IndexExpr *>(a0)->base)->name);
					if (mv && mv->rx) return Em{"ys::bi_int_grp(" + mv->cpp + ", " + std::to_string((long long)static_cast<NumberExpr *>(static_cast<IndexExpr *>(a0)->index)->val) + ", " + loc(a0) + ", " + where + ")", K::I, true};
				}
				return Em{"ys::bi_int_str(" + v.c + ", " + where + ")", K::I, true};
			}
			if (v.k == K::S) return Em{"ys::as_I(ys::call_func(\"int\", {ys::V::of(" + v.c + ")}, " + where + "))", K::I, true};
			if (v.k == K::LI || v.k == K::LF || v.k == K::LB || v.k == K::G || v.k == K::N || v.k == K::NL || v.k == K::T || v.k == K::D || v.k == K::TL) // 8H: the VM's own TypeError ("Cannot cast ... to int")
				return Em{"ys::as_I(ys::call_func(\"int\", {" + vOf(v, c->line, c->col) + "}, " + where + "))", K::I, true};
			unsup("int() of this type", c->line, c->col);
		}
		if (n == "round" && !c->callee && c->res && c->res->kind == Resolved::Builtin && (c->args.size() == 1 || c->args.size() == 2) && c->args[0]->sty && !getenv("YMM_NO_BI")) { // N9: the VM's roundHalfAway, no bridge
			bool lit = c->args.size() == 2 && c->args[1]->type == ExprType::NUMBER && !static_cast<NumberExpr *>(c->args[1])->isFloat && static_cast<NumberExpr *>(c->args[1])->val >= 0 && static_cast<NumberExpr *>(c->args[1])->val < 1000 && !static_cast<NumberExpr *>(c->args[1])->fw;
			if (c->args[0]->sty->k == TK::Float && (c->args.size() == 1 || lit)) {
				Em v = ex(c->args[0]);
				if (v.k == K::F) {
					
					if (c->args.size() == 1) return Em{"ys::bi_round_i(" + v.c + ", " + where + ")", K::I, true};
					return Em{"ys::bi_round_f(" + v.c + ", " + std::to_string((long long)static_cast<NumberExpr *>(c->args[1])->val) + ", " + where + ")", K::F};
				}
			}
		}
		if ((n == "list" || n == "set" || n == "tuple" || n == "dict") && c->args.size() == 1 && !c->callee && c->sty && c->args[0]->sty && kindOf(c->args[0]->sty) == K::O && c->args[0]->sty->k == TK::Class) { // LT8B: the class's own __to_list__ / __to_set__ / __to_tuple__ / __to_dict__: its result is the value (declared as the type the checker gives the call)
			FnInfo *th = dunderOn(c->args[0]->sty, "__to_" + n + "__");
			if (th && th->f->params.empty() && th->f->retSty && cppT(th->f->retSty) == cppT(c->sty) && kindOf(c->sty) != K::X) {
				Em v = ex(c->args[0]);
				std::string o = tmp();
				return Em{"\001 auto " + o + " = (" + v.c + "); " + o + "->" + th->cpp + "(); })", kindOf(c->sty), false, c->sty};
			}
		}
		if (n == "set" && c->args.empty() && c->sty && kindOf(c->sty) == K::SE) return Em{cppT(c->sty) + "()", K::SE, false, c->sty}; // an empty set, typed by the checker
		if (n == "list" && c->args.size() == 1 && c->args[0]->sty && classOfType(c->args[0]->sty) && c->sty && kindOf(c->sty) == K::LI && !c->callee) { // list(obj) of an object whose __traverse__ is an iterator
			std::string pre;
			Em lst;
			if (kindOf(c->args[0]->sty) == K::O && travIter(c->args[0], c->line, c->col, "", pre, lst) && lst.k == K::LI) return Em{"\001 " + pre + lst.c + "; })", K::LI, false, c->sty};
		}
		if (n == "list" && c->args.size() == 1 && c->args[0]->sty && classOfType(c->args[0]->sty) && c->sty && (kindOf(c->sty) == K::G || isList(kindOf(c->sty))) && !c->callee && kindOf(c->args[0]->sty) == K::O && !mayBeNull(c->args[0])) { // 8L: list(obj) of an object whose __traverse__ returns a list: a copy of that list (the cells are shared)
			const SType *ct = classOfType(c->args[0]->sty);
			FuncStmt *tf = ct && classes.count(ct->name) ? findDunder(&classes[ct->name], "__traverse__") : nullptr;
			if (tf && fns.count(tf) && tf->params.empty() && tf->retSty && kindOf(tf->retSty) == kindOf(c->sty) && cppT(tf->retSty) == cppT(c->sty) && !descDefines(&classes[ct->name], "__traverse__")) {
				Em r = bindCall(fns[tf], {}, c->line, c->col, objRef(c->args[0]), fns[tf].cpp, fns[tf].ret);
				return Em{cppT(c->sty) + "(" + r.c + ")", kindOf(c->sty), false, c->sty};
			}
		}
		if (n == "list" && c->args.size() == 1 && c->args[0]->type == ExprType::RANGE && kindOf(c->sty) == K::LI) { // list(a..b)
			auto *r = static_cast<RangeExpr *>(c->args[0]);
			if (!r->startInclusive || !r->start || !r->end) unsup("list() of an open or start-exclusive range", c->line, c->col);
			Em a = ex(r->start), b = ex(r->end);
			if (a.k != K::I || b.k != K::I) unsup("range bound", c->line, c->col);
			Em st{"ys::mk(1)", K::I, true};
			if (r->step) { Em s2 = ex(r->step); if (s2.k != K::I) unsup("range step", c->line, c->col); st = Em{asI(s2), K::I, true}; }
			std::string pre;
			if (orderSeen({r->start, r->end, r->step})) { // in source order
				std::string A = tmp(), B = tmp(), S = tmp();
				pre = "\001 ys::IT " + A + " = " + asI(a) + "; ys::IT " + B + " = " + asI(b) + "; ys::IT " + S + " = " + st.c + "; ";
				a = Em{A, K::I, true}; b = Em{B, K::I, true}; st.c = S;
			}
			return Em{pre + "ys::range_list(" + asI(a) + ", " + asI(b) + ", " + st.c + ", " + (r->endInclusive ? "true" : "false") + ", " + std::to_string(r->line) + ", " + std::to_string(r->col) + ")" + (pre.empty() ? "" : "; })"), K::LI}; // the VM names the range, not list()
		}
		if (n == "list" && c->args.size() == 1 && c->args[0]->type == ExprType::CALL && kindOf(c->sty) == K::LI) { // list(range(a, b, s)) (S16)
			auto *rc = static_cast<CallExpr *>(c->args[0]);
			if (rc->name == "range" && !rc->callee && rc->res && rc->res->kind == Resolved::Builtin && !rc->args.empty() && rc->args.size() <= 3) {
				for (auto *x : rc->args) if (x->type == ExprType::BINARY && static_cast<BinExpr *>(x)->op == TokenType::COLON) unsup("named range argument", c->line, c->col);
				std::vector<Em> as;
				for (auto *x : rc->args) { as.push_back(ex(x)); if (as.back().k != K::I) unsup("range bound", c->line, c->col); }
				std::string A = as.size() == 1 ? "ys::mk(0)" : asI(as[0]), B = as.size() == 1 ? asI(as[0]) : asI(as[1]), S = as.size() == 3 ? asI(as[2]) : "ys::mk(1)";
				std::string pre;
				if (orderSeen(rc->args)) for (std::string *p : {&A, &B, &S}) { std::string t = tmp(); pre += "ys::IT " + t + " = " + *p + "; "; *p = t; } // in source order
				return Em{(pre.empty() ? "" : "\001 " + pre) + "ys::range_list(" + A + ", " + B + ", " + S + ", false, " + std::to_string(rc->line) + ", " + std::to_string(rc->col) + ", true)" + (pre.empty() ? "" : "; })"), K::LI};
			}
		}
		if (n == "list" && c->args.size() == 1 && (c->modes.empty() || c->modes[0] == CopyMode::SHALLOW) && c->args[0]->sty && c->sty && kindOf(c->args[0]->sty) == K::G && kindOf(c->sty) == K::G && cppT(c->args[0]->sty) == cppT(c->sty)) { // list(x) of a list of lists: a new list that shares the elements, as in the VM (the bridge below copies them)
			Em a0 = ex(c->args[0]);
			if (a0.k == K::G) return Em{"(" + a0.c + ")", K::G, false, c->sty};
		}
		if (n == "list" && c->args.size() == 1 && (c->modes.empty() || c->modes[0] == CopyMode::SHALLOW) && c->args[0]->sty && c->sty && kindOf(c->args[0]->sty) == K::SE && kindOf(c->args[0]->sty->args[0]) == K::I && kindOf(c->sty) == K::LI) { // list(set[int]): the elements in the table's order (sets are unordered)
			Em a0 = ex(c->args[0]);
			if (a0.k == K::SE) return Em{"ys::ssnap(" + a0.c + ")", K::LI};
		}
		bool atArg = c->args.size() == 1 && c->modes.size() == 1 && c->modes[0] == CopyMode::REF && c->args[0]->type == ExprType::VAR;
		if (atArg && n == "typeof") return Em{"std::string(\"Reference\")", K::S}; // S24: probed: `typeof(@x)` is "Reference" for any variable
		if (atArg && n == "isLocked") return Em{"false", K::B}; // a reference is not a locked variable
		if (n == "typeof" && c->args.size() == 1 && !c->nativeTag.empty()) { Em v = ex(c->args[0]); return Em{"((void)(" + v.c + "), std::string(\"" + c->nativeTag + "\"))", K::S}; }
		if (n == "typeof" && c->args.size() == 1) {
			if (c->args[0]->type == ExprType::VAR && !find(static_cast<VarExpr *>(c->args[0])->name) && ((c->args[0]->sty && c->args[0]->sty->k == TK::ClassObj && classes.count(static_cast<VarExpr *>(c->args[0])->name)) || (static_cast<VarExpr *>(c->args[0])->name == "Math" && !classes.count("Math")))) return Em{"std::string(\"class\")", K::S}; // LT1: a class (or the Math module) as a value
			if (c->args[0]->type == ExprType::VAR && !find(static_cast<VarExpr *>(c->args[0])->name) && c->args[0]->sty && c->args[0]->sty->k == TK::Module) return Em{std::string(c->args[0]->sty->name.compare(0, 5, "file:") == 0 ? "std::string(\"dictionary\")" : "std::string(\"class\")"), K::S}; // a library module value
			if (varTuple.count(c->args[0])) return Em{"std::string(\"tuple\")", K::S};
			if (VarInfo *ev = erefOf(c->args[0])) return Em{"((void)" + ev->cpp + ".val(), std::string(\"" + (ev->k == K::I ? "integer" : ev->k == K::F ? "float" : ev->k == K::O ? "instance" : isList(ev->k) ? "list" : "boolean") + "\"))", K::S};
			Em v = ex(c->args[0]);
			if (v.k == K::FX) return Em{"((void)(" + v.c + "), std::string(\"" + fwName(fxK(v.ty)) + "\"))", K::S};
			if (v.k == K::O) return Em{"ys::typeof_o(" + v.c + ")", K::S};
			if (v.k == K::ER) return Em{"std::string(\"instance\")", K::S};
			if (v.k == K::T) return Em{"((void)(" + v.c + "), std::string(\"tuple\"))", K::S};
			if (v.k == K::D) return Em{"((void)(" + v.c + "), std::string(\"dictionary\"))", K::S};
			if (v.k == K::SE) return Em{"((void)(" + v.c + "), std::string(\"set\"))", K::S};
			if (v.k == K::G) return Em{"((void)(" + v.c + "), std::string(\"list\"))", K::S};
			if (v.k == K::FN) return Em{"ys::typeof_fn(" + v.c + ")", K::S};
			if (v.k == K::VC) return Em{"((void)(" + v.c + "), std::string(\"vector\"))", K::S};
			if (v.k == K::CL) return Em{"((void)(" + v.c + "), std::string(\"class\"))", K::S}; // 8F
			if (v.k == K::TL) return Em{"((void)(" + v.c + "), std::string(\"tuple\"))", K::S};
			if (v.k == K::RG && v.ty && (v.ty->k == TK::Class || v.ty->k == TK::Pair || v.ty->k == TK::Slice || v.ty->k == TK::Bytes || v.ty->k == TK::Tuple || jsonT(v.ty) || isWideUnion(v.ty) || isFxUnion(v.ty) || fileUnionT(v.ty) || libList(v.ty))) return Em{"ys::as_s(ys::call_func(\"typeof\", {" + v.c + "}, " + where + "))", K::S}; // a file handle
			if (v.k == K::RG) return Em{"((void)(" + v.c + "), std::string(\"range\"))", K::S};
		}
		if (n == "abs" && c->args.size() == 1) {
			Em v = ex(c->args[0]);
			if (proofsOn && v.k == K::I && !v.big && factSafe(c)) return Em{"(int64_t)std::llabs(" + v.c + ")", K::I};
			if (v.k == K::I || v.k == K::B) return Em{"ys::iabs(" + asIntLike(v) + ")", K::I, true};
			if (v.k == K::F) return Em{"std::fabs(" + v.c + ")", K::F};
		}
		if ((n == "isConst" || n == "isLocked") && c->args.size() == 1 && c->args[0]->type == ExprType::VAR) {
			const std::string &vn = static_cast<VarExpr *>(c->args[0])->name;
			auto it = binds.find(vn);
			if (anyLambda || it == binds.end() || it->second.n != 1 || it->second.odd) unsup(n + " of a name that is not bound exactly once by a let, a parameter or a loop variable", c->line, c->col);
			if (n == "isConst") if (VarInfo *cv = find(vn)) if (cv->constRef) return Em{"true", K::B};
			return Em{(n == "isConst" ? it->second.isConst : it->second.locked) ? "true" : "false", K::B};
		}
		if (n == "exit") { // the VM leaves at once: no finally block runs, the status is the argument (0..255, else ValueError); the survivors with a __destruct__ are destroyed first (ys::exit_program)
			if (c->args.size() > 1) unsup("exit with several arguments", c->line, c->col);
			if (c->args.empty()) return Em{"ys::exit_program(0, " + std::to_string(c->line) + ", " + std::to_string(c->col) + ")", K::N};
			Em v = ex(c->args[0]);
			if (v.k == K::I && v.big && safeInt(c->args[0])) { v.c = "(" + v.c + ").v"; v.big = false; } // LT1: an int expression that cannot leave 64 bits
			if (v.k == K::I && v.big) return Em{"ys::exit_program(ys::exit_code(" + asI(v) + ", " + std::to_string(c->line) + ", " + std::to_string(c->col) + "), " + std::to_string(c->line) + ", " + std::to_string(c->col) + ")", K::N}; // LT7: a checked sum such as `x + 20`
			if (v.k != K::I) unsup("exit with a status of this type", c->line, c->col);
			return Em{"ys::exit_program(" + v.c + ", " + std::to_string(c->line) + ", " + std::to_string(c->col) + ")", K::N};
		}
		if (n == "swap" && !c->callee && c->args.size() == 2) { // swap(@a, @b) of two plain variables or two elements of local scalar lists (S16)
			std::string sides[2];
			{ // LT1: an argument without @ is the VM's TypeError (probed with variables and literals: no effect comes first)
				bool noRef = c->modes.size() != 2, simple = true;
				for (int i = 0; i < 2; i++) {
					ExprType at = c->args[i]->type;
					if (!(at == ExprType::VAR || at == ExprType::NUMBER || at == ExprType::STRING || at == ExprType::BOOL)) simple = false;
					if (c->modes.size() == 2 && c->modes[i] != CopyMode::REF) noRef = true;
				}
				if (noRef && simple)
					return Em{"ys::raise(\"TypeError\", \"swap requires references. use swap(@a, @b)\", " + std::to_string(c->line) + ", " + std::to_string(c->col) + ")", K::N};
			}
			if (c->modes.size() == 2 && c->modes[0] == CopyMode::REF && c->modes[1] == CopyMode::REF && c->args[0]->type == ExprType::VAR && c->args[1]->type == ExprType::VAR) { // a name bound once, by `let const`: the swap is a ConstError
				auto isC = [&](Expr *a) { auto it = binds.find(static_cast<VarExpr *>(a)->name); return it != binds.end() && it->second.n == 1 && it->second.isConst && !it->second.odd && find(static_cast<VarExpr *>(a)->name); };
				if (isC(c->args[0]) || isC(c->args[1]) || gConstVar.count(c->args[0]) || gConstVar.count(c->args[1])) return Em{"ys::raise(\"ConstError\", \"cannot swap constants\", " + std::to_string(c->line) + ", " + std::to_string(c->col) + ")", K::N};
			}
			for (int i = 0; i < 2; i++) {
				Expr *a = c->args[i];
				if (c->modes.size() != 2 || c->modes[i] != CopyMode::REF || gConstVar.count(a)) unsup("swap of this argument", c->line, c->col); // (a const one: the VM raises ConstError)
				Expr *t = a;
				if (t->type == ExprType::VAR) {
					VarInfo *vi = find(static_cast<VarExpr *>(t)->name);
					K k = vi ? vi->k : K::X;
					if (!vi || vi->boxed || vi->dyn || vi->typedBig || vi->bound != HUGE_VAL || isConstName(static_cast<VarExpr *>(t)->name) || !(k == K::I || k == K::F || k == K::B || k == K::S || k == K::LI || k == K::LF || k == K::LB)) unsup("swap of this variable", c->line, c->col);
					if (vi->ty && vi->ty->k == TK::Union) unsup("swap of this variable", c->line, c->col);
					sides[i] = vi->cpp;
				} else if (t->type == ExprType::INDEX) {
					auto *ix = static_cast<IndexExpr *>(t);
					if (ix->index->type == ExprType::RANGE || ix->index->type == ExprType::SLICE || ix->base->type != ExprType::VAR) unsup("swap of this element", c->line, c->col);
					VarInfo *lv = find(static_cast<VarExpr *>(ix->base)->name);
					if (!lv || lv->boxed || !(lv->k == K::LI || lv->k == K::LF || lv->k == K::LB) || isConstName(static_cast<VarExpr *>(ix->base)->name)) unsup("swap of this element", c->line, c->col);
					Em idx = ex(ix->index);
					if (idx.k != K::I || idx.big) unsup("swap of this element", c->line, c->col);
					sides[i] = "ys::at(" + lv->cpp + ", " + idx.c + ", " + loc(ix) + ")";
				} else unsup("swap of this argument", c->line, c->col);
			}
			return Em{"(std::swap(" + sides[0] + ", " + sides[1] + "), 0)", K::N};
		}
		static const std::set<std::string> banned = {"swap", "isConst", "isLocked", "cppCompile"};
		if (n == "repr") { // LT1: the VM's own repr for a scalar or a flat list
			if (c->args.size() != 1) unsup("built-in function repr", c->line, c->col);
			Em av = ex(c->args[0]);
			if (av.k == K::O) return Em{(nonStrHook() ? "(ys::disp_at(" + std::to_string(c->line) + ", " + std::to_string(c->col) + "), " : std::string("(")) + "ys::lstr_o(" + av.c + "))", K::S}; // the text a list shows for it
			if (av.k == K::LO || av.k == K::G || av.k == K::D || av.k == K::SE || av.k == K::T || av.k == K::TO || av.k == K::LX || av.k == K::FX) return Em{fmtAny(av, c->line, c->col), K::S}; // only a string on its own differs from string(x)
			if (!(av.k == K::I || av.k == K::F || av.k == K::B || av.k == K::S || av.k == K::LI || av.k == K::LF || av.k == K::LB || av.k == K::TL || av.k == K::NL || av.k == K::P || av.k == K::NM || av.k == K::U || av.k == K::RG)) unsup("built-in function repr of this type", c->line, c->col);
			return fromV("ys::call_func(\"repr\", {" + vOf(av, c->line, c->col) + "}, " + where + ")", c->sty, c->line, c->col);
		}
		if (n == "range" && kindOf(c->sty) != K::RG) unsup("built-in function range", c->line, c->col);
		if ((n == "max" || n == "min") && c->args.size() >= 2 && c->args[0]->sty && classOfType(c->args[0]->sty) && c->args[0]->sty->k == TK::Class) { // LT7: objects of one class ordered by __less__; the first of equals wins (probed)
			TypeP ot = c->args[0]->sty;
			FnInfo *lt = dunderOn(ot, "__less__");
			bool pure = lt && lt->ret == K::B && lt->f->params.size() == 1;
			if (pure) visitStmts(lt->f->body, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL || x->type == ExprType::LAMBDA) pure = false; });
			for (Expr *a : c->args) if (!a->sty || a->sty->k != TK::Class || a->sty->name != ot->name) pure = false;
			if (!pure) unsup(n + " of objects whose class has no plain __less__", c->line, c->col);
			std::string items;
			for (size_t i = 0; i < c->args.size(); i++) items += (i ? ", " : "") + ex(c->args[i]).c;
			return Em{std::string("ys::pick_") + n + "([](const " + cppT(ot) + " &a, const " + cppT(ot) + " &b) { return a->" + CN(lt->cls->name) + "::" + lt->cpp + "(b); }, std::initializer_list<" + cppT(ot) + ">{" + items + "})", K::O, false, ot};
		}
		if ((n == "max" || n == "min") && c->args.size() >= 2 && c->sty && (kindOf(c->sty) == K::I || kindOf(c->sty) == K::F || kindOf(c->sty) == K::S) && !bigT(c->sty)) { // ints, floats or strings: plain C++, not the VM's function
			const K rk = kindOf(c->sty);
			bool same = true;
			for (Expr *a : c->args) if (!a->sty || bigT(a->sty) || kindOf(a->sty) != rk || a->type == ExprType::OWNERSHIP || a->type == ExprType::SPREAD || named(a)) same = false;
			if (same) {
				std::vector<Em> av;
				bool big = false;
				for (Expr *a : c->args) { av.push_back(ex(a)); if (av.back().k != rk) unsup(n + " of these types", c->line, c->col); big = big || av.back().big; }
				std::string list;
				for (Em &v : av) list += (list.empty() ? "" : ", ") + (big ? asI(v) : v.c);
				if (big && std::all_of(av.begin(), av.end(), [&](const Em &v) { return ftOf(v) != nullptr; })) { // operands with a 64-bit way of their own (`max(a[i], b[j] + v)`): so has the result
					Em r = av[0];
					for (size_t i = 1; i < av.size(); i++) {
						Em next{"ys::Ext<" + std::string(n == "max" ? "true" : "false") + ", ys::I, 2>{{" + asI(r) + ", " + asI(av[i]) + "}}.get()", K::I, true};
						r = withFT(next, r, av[i], n == "max" ? '>' : '<', "");
					}
					return r;
				}
				const char *T = rk == K::I ? (big ? "ys::I" : "int64_t") : rk == K::F ? "double" : "std::string";
				return Em{std::string("ys::Ext<") + (n == "max" ? "true, " : "false, ") + T + ", " + std::to_string(av.size()) + ">{{" + list + "}}.get()", rk, big};
			}
		}
		if (banned.count(n)) unsup("built-in function " + n, c->line, c->col);
		if (n == "bytes" && !c->callee && c->res && c->res->kind == Resolved::Builtin && c->args.size() <= 1 && c->sty && c->sty->k == TK::Bytes && (c->args.empty() || !named(c->args[0]))) { // bytes(...): built directly, the VM's errors come from the helpers' slow paths
			if (c->args.empty()) return Em{"ys::Bytes(std::vector<uint8_t>())", K::RG, false, c->sty};
			Em a = ex(c->args[0]);
			TypeP at = c->args[0]->sty;
			if (a.k == K::I && !a.big && at && at->k == TK::Int) return Em{"ys::bytes_n(" + a.c + ", " + where + ")", K::RG, false, c->sty};
			if (a.k == K::S) return Em{"ys::bytes_str(" + a.c + ")", K::RG, false, c->sty};
			if (a.k == K::RG && at && at->k == TK::Bytes) return Em{"ys::Bytes(" + a.c + ")", K::RG, false, c->sty};
			if (a.k == K::LI && !a.big && at && at->k == TK::List && at->args.size() == 1 && !bigT(at->args[0])) return Em{"ys::bytes_ints(" + a.c + ", " + where + ")", K::RG, false, c->sty};
			if (a.k == K::LX && at && at->k == TK::List && at->args.size() == 1 && cppT(at->args[0]) == "uint8_t") return Em{"ys::bytes_u8(" + a.c + ")", K::RG, false, c->sty};
		}
		if (n == "list" && !c->callee && c->res && c->res->kind == Resolved::Builtin && c->args.size() == 1 && c->args[0]->sty && c->args[0]->sty->k == TK::Bytes && c->sty && c->sty->k == TK::List && c->sty->args.size() == 1) { // list(b): the bytes as a plain vector
			if (kindOf(c->sty) == K::LX && cppT(c->sty->args[0]) == "uint8_t") { Em a = ex(c->args[0]); if (a.k == K::RG) return Em{"ys::bytes_to_u8(" + a.c + ")", K::LX, false, c->sty}; }
			if (kindOf(c->sty) == K::LI && !bigT(c->sty->args[0])) { Em a = ex(c->args[0]); if (a.k == K::RG) return Em{"ys::bytes_to_ints(" + a.c + ")", K::LI, false, c->sty}; }
		}
		if ((n == "sum" || n == "max" || n == "min") && c->args.size() == 1 && c->args[0]->type != ExprType::COMPREHENSION && c->args[0]->sty && c->args[0]->sty->k == TK::List && c->args[0]->sty->args.size() == 1 && !getenv("YMM_NO_METHODS")) { // N8: one list of int / float / str: plain C++
			TypeP et = c->args[0]->sty->args[0];
			K lk = kindOf(c->args[0]->sty);
			bool okT = !bigT(et) && ((et->k == TK::Int && lk == K::LI) || (et->k == TK::Float && lk == K::LF) || (et->k == TK::Str && lk == K::G && n != "sum"));
			if (okT) {
				Em av = ex(c->args[0]);
				if (av.k == lk) {
					gUsesMeth = true;
					if (n == "sum") return et->k == TK::Float ? Em{"ys::sm::l_sum_f(" + av.c + ")", K::F} : Em{"ys::sm::f_sum_i(" + av.c + ", " + where + ")", K::I, true};
					return Em{"ys::sm::f_extreme(" + av.c + ", " + (n == "max" ? "true" : "false") + ", " + quote(n) + ", " + where + ")", et->k == TK::Int ? K::I : et->k == TK::Float ? K::F : K::S};
				}
			}
		}
		if ((n == "sorted" || n == "reversed" || n == "enumerate" || n == "zip") && !c->callee && c->res && c->res->kind == Resolved::Builtin && c->sty && !getenv("YMM_NO_METHODS")) { // N9: lists of int / float / str as plain C++
			Em r;
			if (builtinListFn(c, r)) return r;
		}
		if (n == "ord" && !c->callee && c->args.size() == 1 && c->args[0]->sty && c->args[0]->sty->k == TK::Str) { // a byte of a text is its own number: no call into the library (tables indexed by a character)
			Em v = ex(c->args[0]);
			if (v.k == K::S) return Em{isOneStrAt(v.c) ? "ys::ord_ch(ys::str_ch(" + v.c.substr(sizeof "ys::str_at1(" - 1) + ", " + where + ")" : "ys::ord(" + v.c + ", " + where + ")", K::I};
		}
		if (n == "input" && c->args.size() <= 1 && (c->args.empty() || (c->args[0]->sty && c->args[0]->sty->k == TK::Str))) return Em{"ys::input_line(" + (c->args.empty() ? std::string("std::string()") : ex(c->args[0]).c) + ", " + where + ")", K::S}; // the prompt is evaluated once, as before
		std::string list;
		for (size_t i = 0; i < c->args.size(); i++) {
			const bool sumComp = n == "sum" && c->args.size() == 1 && c->args[0]->type == ExprType::COMPREHENSION;
			const Expr *oldSink = compSinkExpr;
			const bool oldPrint = compSinkPrint, oldSum = compSinkSum;
			if (sumComp) { compSinkExpr = c->args[0]; compSinkPrint = false; compSinkSum = true; }
			Em av = ex(c->args[i]);
			if (sumComp) { compSinkExpr = oldSink; compSinkPrint = oldPrint; compSinkSum = oldSum; }
			if (compSumDone) { compSumDone = false; return av; }
			if (sumComp && !getenv("YMM_NO_METHODS") && c->args[0]->sty && c->args[0]->sty->k == TK::List && c->args[0]->sty->args.size() == 1) { // `sum([e for ...])` of ints the comprehension built as a plain vector: the sum of N8 (floats stay as they were: the VM's sum of an empty comprehension is the int 0)
				TypeP et = c->args[0]->sty->args[0];
				if (!bigT(et) && !av.big && et->k == TK::Int && kindOf(c->args[0]->sty) == K::LI && av.k == K::LI) {
					gUsesMeth = true;
					return Em{"ys::sm::f_sum_i(" + av.c + ", " + where + ")", K::I, true};
				}
			}
			if (av.k == K::RG && !rangeKnown(c->args[i])) unsup("range of unknown element type passed to " + n + "()", c->line, c->col);
			if (c->args[i]->sty && c->args[i]->sty->k == TK::Bytes && !(n == "list" || n == "sorted" || n == "sum" || n == "bytes" || n == "repr" || n == "string")) unsup("bytes passed to " + n + "()", c->line, c->col);
			if (av.k == K::VC) { // LT3: only the folds whose result kind follows from the element kind
				if (!(n == "sum" || n == "max" || n == "min" || n == "list" || n == "tuple") || c->args.size() != 1) unsup("vector passed to " + n + "()", c->line, c->col);
				noMixed(c->args[i]);
				if (n == "sum" && av.ty && av.ty->args[0]->k == TK::Float) unsup("sum of a float vector (an empty one gives the int 0)", c->line, c->col);
			}
			list += (i ? ", " : "") + vOf(av, c->line, c->col);
		}
		const std::string call = "ys::call_func(" + quote(n) + ", {" + list + "}, " + where + ")";
		return fromV(n == "sum" && c->sty && c->sty->k == TK::List ? "ys::sum_list(" + call + ")" : call, c->sty, c->line, c->col);
	}
	case Resolved::ModuleFunction: { // `import Hypot, Gcd from Math` / `import * from Random`: the plain name calls the library function, as `Math.Hypot(...)` does
		for (auto *a : c->args)
			if (named(a) && !a->sty) unsup("named argument to a library function", c->line, c->col); // (an option the checker typed stays named)
		return libCall(c->res->owner, c->res->name, c->args, c->sty, c->line, c->col);
	}
	default: unsup("call kind", c->line, c->col);
	}
}

// `f.fn(args)` / `f.Class(args)` on the namespace `f` of `import "f.ymm"` (also through `let const d := @f`): the checker leaves no resolved target (the VM looks the name up at run time);
// the module's one function / class of that name is the target, called as a plain call
Em Emitter::nsCall(MethodCallExpr *m) {
	const std::string path = m->object->sty->name.substr(5);
	auto mit = modId.find(path);
	if (mit == modId.end() || mit->second < 0) unsup("namespace call into a module that is not loaded", m->line, m->col);
	if (m->method == "keys" && m->args.empty()) { // LT8K: the names in definition order (the VM's module dictionary keeps it); other top-level statements add names this does not model
		std::vector<std::string> names;
		auto add = [&](std::string n) {
			size_t q = n.find("__ymod");
			if (q != std::string::npos) n.resize(q);
			if (mods[mit->second].privateNames.count(n)) return;
			if (std::find(names.begin(), names.end(), n) == names.end()) names.push_back(n);
		};
		if (!mods[mit->second].keysOk) unsup("keys() of a module with this top-level statement", m->line, m->col);
		for (auto &kn : mods[mit->second].keyNames) add(kn);
		if (!m->sty || kindOf(m->sty) != K::G) unsup("keys() of a module of this type", m->line, m->col);
		std::string lit;
		for (auto &n : names) lit += std::string(lit.empty() ? "" : ", ") + "ys::mkcell<std::string>(" + quote(n) + ")";
		return Em{cppT(m->sty) + "{" + lit + "}", K::G, false, m->sty};
	}
	for (Expr *a : m->args)
		if (a->type == ExprType::OWNERSHIP || a->type == ExprType::SPREAD) unsup("@ / $ / spread argument of a namespace call", m->line, m->col);
	FuncStmt *fd = nullptr;
	ClassStmt *cd = nullptr;
	int hits = 0;
	for (Stmt *st : mods[mit->second].program) {
		if (st->type == StmtType::FUNC && static_cast<FuncStmt *>(st)->name == m->method) { fd = static_cast<FuncStmt *>(st); hits++; }
		else if (st->type == StmtType::CLASS && static_cast<ClassStmt *>(st)->name == m->method) { cd = static_cast<ClassStmt *>(st); hits++; }
	}
	if (hits != 1) unsup(hits ? "namespace call of an overloaded name" : "namespace call of a name the module does not define", m->line, m->col);
	std::vector<CopyMode> modes(m->args.size(), CopyMode::SHALLOW);
	CallExpr c(m->method, m->args, modes);
	c.line = m->line; c.col = m->col; c.sty = m->sty;
	Resolved r;
	if (fd) { r.kind = Resolved::UserFunction; r.name = fd->name; r.decl = fd; }
	else {
		auto ci = classes.find(cd->name);
		if (ci == classes.end()) unsup("namespace call of a class that is not native", m->line, m->col);
		std::vector<FuncStmt *> cts = effectiveCtors(&ci->second);
		if (cts.size() > 1) unsup("namespace call of a class with several constructors", m->line, m->col);
		r.kind = Resolved::Constructor; r.owner = cd->name; r.decl = cts.empty() ? nullptr : cts[0];
	}
	c.res = &r;
	return callExpr(&c);
}

// x is changed in place: refused when it is the result of a function that may hand back something const (ConstError on the VM) and no mark tells so at run time
void Emitter::constResult(Expr *x) {
	if (!x || (x->type != ExprType::CALL && x->type != ExprType::METHOD_CALL) || !x->res || !x->res->decl || !x->sty) return;
	const TK k = x->sty->k; // (an object carries its const mark in its handle)
	const bool cont = k == TK::List || k == TK::Dict || k == TK::Set;
	if ((k != TK::Str && !cont) || (cont && x->res->decl->returnsConst)) return; // `-> const list[int]`: see methodCall
	Expr *of = x->type == ExprType::METHOD_CALL ? static_cast<MethodCallExpr *>(x)->object : nullptr;
	const bool constObj = k == TK::Str && of && (gConstSrc.count(of) || gConstMay.count(of) || mayBeConst(of->sty)); // a text of an object that is, or may be, const (a list: the method takes ys_cs)
	auto &names = constObj ? constSelfResults : constResults;
	if (!names) names = std::make_unique<std::set<std::string>>(sw::heldTextFns(*progPtr, true, constObj));
	if (names->count(x->res->decl->name) || fieldHeldFns.count(x->res->decl->name)) unsup("the result of a function that may hand back something const, changed in place (the VM raises ConstError)", x->line, x->col);
}

// the VM's own method: the receiver (pre + recv + post) first, then the arguments
std::string Emitter::mcallText(MethodCallExpr *m, const std::string &pre, const std::string &recv, const std::string &post, const std::string &list, const std::string &where) {
	auto text = [&](const std::string &r) { return "ys::mcall(" + pre + r + post + ", " + quote(m->method) + ", {" + list + "}, " + where + ")"; };
	if (!actsInTurn(m)) return text(recv);
	const bool replaced = std::any_of(m->args.begin(), m->args.end(), [&](Expr *x) { return laterWrites(m->object, x) == 1; }); // an argument replaces the receiver: the VM still works on the old value
	const std::string r = tmp();
	return std::string("\001 auto ") + (replaced ? "" : "&&") + r + " = " + recv + "; " + text(r) + "; })";
}

Em Emitter::methodCall(MethodCallExpr *m) {
	if (aliasMutKind(m)) constResult(m->object);
	if (gConstOverrides.count(m) && (!constTags || !gConstOverrideCls.count(m) || m->object->sty == nullptr || kindOf(m->object->sty) != K::O)) unsup("a method called on a const object that a subclass overrides with one that changes the object (the VM raises ConstError then)", m->line, m->col);
	if (TempObj owner(*this, m->object); owner.obj) {
		Em r = methodCall(m);
		r.c = "\001 " + owner.pre + r.c + "; })";
		return r;
	}
	if (m->res && m->res->kind == Resolved::BuiltinMethod)
		if (Expr *root = chainRoot(m)) {
			struct Back { Emitter *e; MethodCallExpr *m; Expr *in, *disc; ~Back() { m->object = in; e->discardExpr = disc; } } back{this, m, m->object, discardExpr};
			discardExpr = m->object;
			const Em first = ex(m->object);
			discardExpr = back.disc;
			m->object = root;
			Em r = methodCall(m);
			r.c = r.c[0] == '\001' ? "\001 (void)(" + first.c + "); " + r.c + "; })" : "(" + first.c + ", " + r.c + ")";
			return r;
		}
	if ((twinCallOf(m->object, false) || cellShape(m->object)) && m->res && m->res->kind == Resolved::BuiltinMethod) {
		if (!m->res->sig.empty() && m->res->sig[0] == '!') twinW = WCtx{true, m->method, m->line, m->col, false};
		return withTwinRecv(m->object, [&] { return methodCall(m); });
	} // generics v5 (5a): `first(xs).append(3)` changes the element
	if (constTags && m->res && m->res->kind == Resolved::BuiltinMethod && !m->res->sig.empty() && m->res->sig[0] == '!' && fieldHeld(m->object) && !argsHeld.count(m) && std::any_of(m->args.begin(), m->args.end(), [&](Expr *x) { return runsCode(x); })) {
		// a write through a field that may hold a const value: the VM works out the arguments first and raises at the write, so the arguments go into temporaries before the test
		std::string bind;
		std::vector<std::pair<Expr **, Expr *>> saved;
		argsHeld.insert(m);
		push();
		struct Back { Emitter *e; std::vector<std::pair<Expr **, Expr *>> &s; ~Back() { for (auto &p : s) *p.first = p.second; e->pop(); } } back{this, saved};
		for (Expr *&x : m->args) { Expr *was = x; bind += hoist(x); if (x != was) saved.push_back({&x, was}); }
		Em r = methodCall(m);
		r.c = "\001 " + bind + r.c + "; })";
		return r;
	}
	if (m->res && m->res->kind == Resolved::BuiltinMethod && !m->args.empty()) {
		Em held;
		std::string bind;
		const WCtx wsv = wctx;
		if (constTags && !m->res->sig.empty() && m->res->sig[0] == '!') wctx = WCtx{true, m->method, m->line, m->col, false};
		std::vector<Expr **> first;
		first.reserve(m->args.size());
		for (Expr *&x : m->args) first.push_back(&x);
		const bool done = withHeld(m->object, m->args, first, bind, [&] { wctx = wsv; held = methodCall(m); });
		wctx = wsv;
		if (done) { held.c = "\001 " + bind + held.c + "; })"; return held; }
	}
	{ Em cr; if (concMethodEmit(m, cr) || libHeldMethod(m, cr)) return cr; }
	if (m->res && m->res->kind == Resolved::UserFunction && m->object->sty && m->object->sty->k == TK::Module && m->object->sty->name.compare(0, 5, "file:") == 0) { // generics 4: `m.first(xs)`: the instance of the module's generic is a function of this file
		std::vector<CopyMode> md;
		CallExpr tmp(m->res->decl ? m->res->decl->name : m->method, m->args, md);
		tmp.line = m->line;
		tmp.col = m->col;
		tmp.sty = m->sty;
		tmp.res = m->res;
		return callExpr(&tmp);
	}
	if (m->res && m->res->kind == Resolved::Constructor && m->object->sty && m->object->sty->k == TK::Module && m->object->sty->name.compare(0, 5, "file:") == 0) { // generics 4.1: `m.Stack[int]()`: the instance of the module's generic class is a class of this file
		std::vector<CopyMode> md;
		CallExpr tmp(m->res->owner, m->args, md);
		tmp.line = m->line;
		tmp.col = m->col;
		tmp.sty = m->sty;
		tmp.res = m->res;
		return callExpr(&tmp);
	}
	if (!m->res && m->object->sty && m->object->sty->k == TK::Module && m->object->sty->name.compare(0, 5, "file:") == 0) return nsCall(m);
	if (!m->res && m->method == "__construct__" && m->args.empty() && m->object->type == ExprType::CALL && static_cast<CallExpr *>(m->object)->name == "super" && static_cast<CallExpr *>(m->object)->args.empty())
		return Em{"((void)0)", K::N}; // N6: `super().__construct__()` when no parent has a constructor: the VM does nothing (the checker left the call unresolved)
	if (!m->res) unsup("unresolved method call", m->line, m->col);
	if (m->res->kind == Resolved::BuiltinMethod && (m->res->owner == "stack_array" || m->res->owner == "bitset" || m->res->owner == "ordered_map")) return containerMethod(m); // D187
	// resize() that shrinks and reserve() that has no effect raise a Warning in the VM (shown, or taken by a `catch Warning`): not matched (S15 n22)
	if ((m->method == "resize" || m->method == "reserve") && m->res->kind == Resolved::BuiltinMethod) {
		// LT1: resize runs through the VM's own method (its Warning is printed by the VM); only when no catch of the program can take that Warning. reserve depends on the VM's capacity: refused
		if (m->method == "reserve") unsup("resize / reserve (the VM raises a Warning)", m->line, m->col);
		for (const char *w : {"DeprecationWarning", "Warning", "Error"}) if (catchNames.count(w)) unsup("resize in a program with a catch of Warning (the VM raises a Warning)", m->line, m->col);
		for (auto &n : catchNames) { std::vector<std::string> lin = errLineage(n); if (std::find(lin.begin(), lin.end(), "DeprecationWarning") != lin.end()) unsup("resize in a program with a catch of Warning (the VM raises a Warning)", m->line, m->col); }
	}
	if (m->method == "flatten" && m->res->kind == Resolved::BuiltinMethod && (isPlace(m->object) || handsOut(m->object))) unsup("flatten() changes its receiver in place (and its type; S15 n18)", m->line, m->col);
	// float.clamp(lo, hi) with an int bound: the VM returns the bound itself (an int) when it clamps, the checker says float (S15, found by the manifest rerun)
	if (m->method == "clamp" && m->res->kind == Resolved::BuiltinMethod && m->object->sty && m->object->sty->k == TK::Float && m->args.size() == 2 && m == printArg
		&& ((m->args[0]->sty && m->args[0]->sty->k != TK::Float) || (m->args[1]->sty && m->args[1]->sty->k != TK::Float))) { // 8L: printed at once: the VM's own method, its result (the bound as it is, an int) formatted by the VM
		Em r = ex(m->object), lo = ex(m->args[0]), hi = ex(m->args[1]);
		if (r.k != K::F || !(lo.k == K::I || lo.k == K::F) || !(hi.k == K::I || hi.k == K::F) || lo.big || hi.big) unsup("float.clamp with these bounds", m->line, m->col);
		return Em{"\001 ys::V _r = ys::V::f(" + r.c + "); ys::V::str(ys::call_method(_r, \"clamp\", {" + vOf(lo, m->line, m->col) + ", " + vOf(hi, m->line, m->col) + "}, " + std::to_string(m->line) + ", " + std::to_string(m->col) + ")); })", K::S};
	}
	if (m->method == "clamp" && m->res->kind == Resolved::BuiltinMethod && m->object->sty && m->object->sty->k == TK::Float)
		for (auto *a : m->args) if (a->sty && a->sty->k != TK::Float) unsup("float.clamp with a bound that is not a float (the VM returns the bound as it is)", m->line, m->col);
	if (m->method == "round" && m->res->kind == Resolved::BuiltinMethod && m->object->sty && m->object->sty->k == TK::Float && m->args.size() == 1 && m->args[0]->type != ExprType::NUMBER)
		unsup("float.round with digits that may be negative (the VM returns an int then)", m->line, m->col);
	std::string where = loc(m);
	for (auto *a : m->args)
		if (a->type == ExprType::SPREAD && m->res->kind != Resolved::Method) unsup("spread argument", m->line, m->col); // (a method of a class binds its spread like a function does: bindCall)
	if (m->object->type == ExprType::VAR && m->object->sty && m->object->sty->k == TK::ClassObj && enumMembers.count(static_cast<VarExpr *>(m->object)->name) && !classes.count(static_cast<VarExpr *>(m->object)->name)) {
		// Color.name(v), names(), values(), has(v), count(), value(s): the VM's enum helpers (probed in docs/strict-mode-log-s6.md)
		const std::string en = static_cast<VarExpr *>(m->object)->name;
		auto &mem = enumMembers[en];
		bool isStr = !mem.empty() && mem[0].second.isStr;
		bool mixedEnum = false;
		for (auto &x : mem) if (x.second.isF || x.second.isStr != isStr) mixedEnum = true;
		if (mixedEnum && (m->method == "items" || m->method == "values") && m->args.empty()) { // 8L: a float or mixed enum: the VM's list of values (printing only; no scalar kind)
			auto vl = [&](const EnumVal &v) { return v.isStr ? "ys::V::s(" + strLit(v.s) + ")" : v.isF ? "ys::V::f(" + floatLit(v.d) + ")" : "ys::V::i(" + intLit(v.i) + ")"; };
			std::string r = "[&] { ys::V l = ys::V::newlist(); ";
			for (auto &x : mem) r += "ys::V::push(l, " + (m->method == "items" ? "ys::V::tup({ys::V::s(" + strLit(x.first) + "), " + vl(x.second) + "})" : vl(x.second)) + "); ";
			return Em{r + "return l; }()", K::RG, false, m->sty};
		}
		for (auto &x : mem) if (x.second.isStr != isStr || x.second.isF) unsup("enum with mixed member types", m->line, m->col);
		auto lit = [&](const EnumVal &v) { return isStr ? strLit(v.s) : intLit(v.i); };
		std::string vals, pairsNV, pairsVN, names;
		for (auto &x : mem) {
			vals += (vals.empty() ? "" : ", ") + lit(x.second);
			names += (names.empty() ? "" : ", ") + std::string("ys::mkc<std::string>(") + strLit(x.first) + ")";
			pairsVN += (pairsVN.empty() ? "" : ", ") + std::string("{") + lit(x.second) + ", " + strLit(x.first) + "}";
			pairsNV += (pairsNV.empty() ? "" : ", ") + std::string("{") + strLit(x.first) + ", " + lit(x.second) + "}";
		}
		std::string vt = isStr ? "std::string" : "long long";
		const std::string &mn = m->method;
		auto arg1 = [&](K want) { if (m->args.size() != 1) unsup("enum helper arguments", m->line, m->col); Em a = ex(m->args[0]); if (a.k != want || a.big) unsup("enum helper argument", m->line, m->col); return a; };
		if (mn == "count" && m->args.empty()) return Em{intLit((long long)mem.size()), K::I};
		if (mn == "items" && m->args.empty()) {
			std::string tt = "std::tuple<std::string, " + vt + ">", r;
			for (auto &x : mem) r += (r.empty() ? "" : ", ") + std::string("ys::mkc<") + tt + ">(" + tt + "{" + strLit(x.first) + ", " + lit(x.second) + "})";
			return Em{"std::vector<ys::Cp<" + tt + ">>{" + r + "}", K::G, false, m->sty};
		}
		if (mn == "names" && m->args.empty()) return Em{"std::vector<ys::Cp<std::string>>{" + names + "}", K::G, false, m->sty};
		if (mn == "values" && m->args.empty()) {
			if (isStr) return Em{"std::vector<ys::Cp<std::string>>{" + [&] { std::string r; for (auto &x : mem) r += (r.empty() ? "" : ", ") + std::string("ys::mkc<std::string>(") + lit(x.second) + ")"; return r; }() + "}", K::G, false, m->sty};
			return Em{"std::vector<long long>{" + vals + "}", K::LI};
		}
		if (mn == "name") { Em a = arg1(isStr ? K::S : K::I); return Em{"ys::enum_name(std::vector<std::pair<" + vt + ", const char *>>{" + [&] { std::string r; for (auto &x : mem) r += (r.empty() ? "" : ", ") + std::string("{") + lit(x.second) + ", " + quote(x.first) + "}"; return r; }() + "}, " + a.c + ", " + quote(en) + ", " + where + ")", K::S}; }
		if (mn == "has") { Em a = arg1(isStr ? K::S : K::I); return Em{"ys::enum_has(std::vector<" + vt + ">{" + vals + "}, " + a.c + ")", K::B}; }
		if (mn == "value") { Em a = arg1(K::S); return Em{"ys::enum_value(std::vector<std::pair<std::string, " + vt + ">>{" + pairsNV + "}, " + a.c + ", " + quote(en) + ", " + where + ")", isStr ? K::S : K::I}; }
		unsup("enum helper " + mn, m->line, m->col);
	}
	if (m->res->kind == Resolved::SuperCall && m->method == "__construct__" && cur && cur->cls && cur->isCtor && isErrC(cur->cls) && !ancHasCtor(cur->cls) && (!m->res->decl || !fns.count(m->res->decl))) {
		// the built-in Error constructor: (message[, code])
		if (m->args.empty() || m->args.size() > 2) unsup("Error constructor with this many arguments", m->line, m->col);
		Em msg = ex(m->args[0]);
		if (msg.k != K::S) unsup("error message that is not a string", m->line, m->col);
		std::string r = "\001 this->" + FLD("message") + " = " + msg.c + ";";
		if (m->args.size() == 2) {
			if (m->args[1]->type == ExprType::BINARY && static_cast<BinExpr *>(m->args[1])->op == TokenType::COLON) unsup("named argument to an error constructor", m->line, m->col);
			Em code = ex(m->args[1]);
			if (code.k != K::I || code.big) unsup("error code that is not a plain int", m->line, m->col);
			r += " this->" + FLD("code") + " = " + code.c + ";";
		}
		return Em{r + " })", K::N};
	}
	if (m->res->kind == Resolved::Method || m->res->kind == Resolved::SuperCall) {
		auto it = fns.find(m->res->decl);
		if (it == fns.end() || !it->second.cls) unsup("method outside the file", m->line, m->col);
		FnInfo &fi = it->second;
		if ((fi.cellTwin || fi.refTwin) && twinKept.count(m) && !twinOk.count(m)) unsup("a method call whose result the VM shares, kept here (a returned call, an element of a literal, an operand of and / or ...)", m->line, m->col);
		if (m->res->kind == Resolved::SuperCall) {
			if (!cur || !cur->cls || cur->cls->mro.size() < 2) unsup("super() outside a derived class", m->line, m->col);
			if (cur->cls->fam) { // cooperative: the class after the defining one in the MRO of the object's run-time class
				CInfo *X = cur->cls;
				std::vector<std::pair<FuncStmt *, std::vector<int>>> targets; // the method each run-time class reaches, grouped
				for (CInfo *R : classOrder) {
					size_t at = 0;
					while (at < R->mro.size() && R->mro[at] != X) at++;
					if (at == R->mro.size()) continue;
					FuncStmt *hit = nullptr;
					for (size_t j = at + 1; j < R->mro.size() && !hit; j++) {
						if (m->method == "__construct__") { if (R->mro[j]->ctors.size() > 1) unsup("super() constructor call reaching a class with several constructors", m->line, m->col); if (!R->mro[j]->ctors.empty()) hit = R->mro[j]->ctors[0]; }
						else for (FuncStmt *f : R->mro[j]->methods) if (f->name == m->method) { hit = f; break; }
					}
					if (!hit) unsup("super() call that no class after this one in the MRO of a subclass defines", m->line, m->col);
					bool found = false;
					for (auto &t : targets) if (t.first == hit) { t.second.push_back(R->cid); found = true; }
					if (!found) targets.push_back({hit, {R->cid}});
				}
				std::string code;
				K rk = K::X;
				for (size_t i = 0; i < targets.size(); i++) {
					FnInfo &tf = fns[targets[i].first];
					if (i && (tf.cpp != fns[targets[0].first].cpp || tf.ret != fns[targets[0].first].ret || tf.wide != fns[targets[0].first].wide)) unsup("super() reaching methods with different signatures in different subclasses", m->line, m->col);
					Em c = bindCall(tf, m->args, m->line, m->col, isAncestor(tf.cls, X) ? std::string() : "dynamic_cast<" + CN(tf.cls->name) + " *>(this)", CN(tf.cls->name) + "::" + tf.cpp, tf.ret); // a sibling class: reached through the object
					rk = c.k;
					if (targets.size() == 1) return c;
					std::string cond;
					for (int id : targets[i].second) cond += (cond.empty() ? "" : " || ") + std::string("this->ys_cid() == ") + std::to_string(id);
					code += i + 1 == targets.size() ? c.c + std::string(targets.size() - 1, ')') : "(" + cond + ") ? " + c.c + " : (";
				}
				return Em{"(" + code + ")", rk, false, nullptr};
			}
			return bindCall(fi, m->args, m->line, m->col, "", CN(fi.cls->name) + "::" + fi.cpp, fi.ret);
		}
		if (m->object->sty && m->object->sty->k == TK::Union && !m->object->sty->hasNone() && kindOf(m->object->sty) == K::U && isClassUnion(m->object->sty)) { // a method every class of the union has (checked, same signature): one call per alternative of the variant
			const std::string u = tmp();
			std::string chain;
			Em last;
			size_t n = m->object->sty->args.size();
			for (size_t i = 0; i < n; i++) {
				TypeP a = m->object->sty->args[i];
				FuncStmt *f = a->k == TK::Class && classes.count(a->name) ? findDunder(&classes[a->name], m->method) : nullptr;
				if (!f || !fns.count(f)) unsup("method call on a union whose class has no such method here", m->line, m->col);
				FnInfo &fa = fns[f];
				if (fa.ret != fi.ret || fa.wide != fi.wide) unsup("method call on a union whose classes return different kinds", m->line, m->col);
				last = bindCall(fa, m->args, m->line, m->col, "std::get<" + std::to_string(i) + ">(" + u + ")", fa.cpp, fa.ret);
				chain += i + 1 == n ? "return " + last.c + "; " : "if (" + u + ".index() == " + std::to_string(i) + ") return " + last.c + "; ";
			}
			Em r = last;
			r.c = "[&]() { auto &&" + u + " = " + ex(m->object).c + "; " + chain + "}()";
			return r;
		}
		if (!classOfType(m->object->sty)) unsup("method call on this receiver", m->line, m->col);
		if (mayBeNull(m->object)) guard = Guard{true, m->method, m->line, m->col + 1}; // the VM reports the position of the method name, one past the dot
		if (m->object->type == ExprType::VAR && static_cast<VarExpr *>(m->object)->name != "self") {
			const std::string &rn = static_cast<VarExpr *>(m->object)->name;
			VarInfo *rv = find(rn);
			// a local that is not global, boxed, captured, an alias, or passed as `@name`: only this function's own statements can rebind it, and none runs while the arguments are evaluated
			if (rv && rv->borrowed) recvBorrow = 2; // already a raw pointer
			else recvBorrow = rv && rv->k == K::O && !rv->global && !rv->boxed && !rv->capBoxed && !rv->isAlias && !rv->eref && !rv->dyn && !refNames.count(rn) ? 1 : 0;
		}
		{
			const bool tests = takesCs(fi) && constWrite.count(m->method); // the method tests the const bit where it writes: no test at the call
			if (constTags && !tests && (gMutCalls.count(m) || gConstOverrideCls.count(m))) recvBorrow = 0;
			std::string rc = objRef(m->object);
			if (constTags && !tests && gMutCalls.count(m) && rc != "this") { const MutInfo &mi = gMutCalls[m]; rc = "ys::wmx(" + (isSelf(constHolder(m->object)) ? rc : ctagHeld(m->object, rc)) + ", " + quote(mi.msg) + ", " + std::to_string(mi.line) + ", " + std::to_string(mi.col) + ")"; } // D190
			else if (constTags && !tests && gConstOverrideCls.count(m) && rc != "this") {
				std::string cs;
				for (auto &kv : gConstOverrideCls[m]) { if (!classes.count(kv.first)) unsup("a method called on a const object that a subclass overrides with one that changes the object (the VM raises ConstError then)", m->line, m->col); cs += "if (t == typeid(" + CN(kv.first) + ")) ys::raise(\"ConstError\", " + quote(kv.second.msg) + ", " + std::to_string(kv.second.line) + ", " + std::to_string(kv.second.col) + "); "; }
				const bool sure = gConstOverrideSure.count(m) > 0;
				rc = std::string(sure ? "ys::wmos(" : "ys::wmo(") + (sure || isSelf(constHolder(m->object)) ? rc : ctagHeld(m->object, rc)) + ", [](const std::type_info &t) { " + cs + "})";
				csRecv = m->object;
			}
			else if (constTags) csRecv = m->object;
			return bindCall(fi, m->args, m->line, m->col, rc, fi.cpp, fi.ret);
		}
	}
	for (auto *a : m->args)
		if (a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON && !a->sty) unsup("named argument to a method", m->line, m->col);
	if (m->res->kind == Resolved::ModuleFunction) {
		return libCall(m->res->owner, m->res->name, m->args, m->sty, m->line, m->col);
	}
	std::string staticCls; // the class a class-called method belongs to: `A.f()`, or `self.__super__.f()` (the VM's `__super__` is lexical: the parent of the class that wrote the method, so the checker's static type is the target)
	if (m->object->type == ExprType::VAR && classes.count(static_cast<VarExpr *>(m->object)->name)) staticCls = static_cast<VarExpr *>(m->object)->name;
	else if (m->object->type == ExprType::GET && static_cast<GetExpr *>(m->object)->name == "__super__" && m->object->sty && m->object->sty->k == TK::ClassObj && classes.count(m->object->sty->name) && cur && cur->cls) staticCls = m->object->sty->name;
	if (m->res->kind == Resolved::StaticMethod && m->object->type == ExprType::VAR && static_cast<VarExpr *>(m->object)->name == "obj" && cur && cur->cls && !cur->isCtor && fns.count(m->res->decl)) {
		// D229: `obj.m(...)` in a method: the VM calls m on the class of the receiver with no instance (S0039 refuses a body that names `self`, but only for the static class);
		// native: the virtual call on `this`, when every method of that name in the program is free of `self`
		FnInfo &fi = fns[m->res->decl];
		if (!fi.cls || fi.isCtor || m->method == "__destruct__" || m->method == "__construct__" || !selfFreeName(m->method)) unsup("obj.method() reaching a method that uses self", m->line, m->col);
		for (auto *a : m->args)
			if (a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON) unsup("named argument to obj.method()", m->line, m->col);
		return bindCall(fi, m->args, m->line, m->col, "this", fi.cpp, fi.ret);
	}
	if (m->res->kind == Resolved::StaticMethod && !staticCls.empty() && fns.count(m->res->decl)) {
		// LT2: `Util.area(2)`: the method runs with `obj` = the named class and no instance; native: on a throw-away object of that class when the body touches neither `self` nor a method of `obj`
		FnInfo &fi = fns[m->res->decl];
		CInfo &ci = classes[staticCls];
		bool bad = !fi.cls || fi.isCtor || m->res->decl->name == "__destruct__";
		if (!bad && fi.f->body.size() == 1 && fi.f->body[0]->type == StmtType::RETURN && static_cast<ReturnStmt *>(fi.f->body[0])->value && static_cast<ReturnStmt *>(fi.f->body[0])->value->type == ExprType::VAR
			&& static_cast<VarExpr *>(static_cast<ReturnStmt *>(fi.f->body[0])->value)->name == "self" && m->args.empty() && m->sty && m->sty->k == TK::Union) { // 8F: an instance method called on the class runs with self = None: `return self` gives None (probed)
			for (CInfo *x : ci.mro) for (FuncStmt *f : x->methods) if (f->name == "__destruct__") bad = true;
			if (!bad) return Em{"nullptr", K::NL};
		}
		for (CInfo *x : ci.mro) for (FuncStmt *f : x->methods) if (f->name == "__destruct__") bad = true;
		if (!bad) {
			std::set<const FuncStmt *> seen;
			bad = !selfFreeFn(fi.f, seen); // D229: `obj.m()` and `super().m()` in the body are fine when every method they can reach is free of `self` too
		}
		if (bad) unsup("class-called method that uses self or obj methods", m->line, m->col);
		return bindCall(fi, m->args, m->line, m->col, "ys::omk<" + CN(ci.name) + ">()", fi.cpp, fi.ret);
	}
	if (m->res->kind == Resolved::FunctionValue) { // `obj.f(x)` where the field f holds a function: read the field, call the value
		const SType *ct = classOfType(m->object->sty);
		TypeP fty = nullptr;
		if (ct && classes.count(ct->name))
			for (LetStmt *l : allFields(classes[ct->name])) if (l->name == "self." + m->method) fty = l->sty;
		if (!fty || fty->k != TK::Func) unsup("call of a field of this type", m->line, m->col);
		GetExpr g(m->object, m->method);
		g.line = m->line; g.col = m->col; g.sty = fty;
		std::vector<CopyMode> noModes;
		CallExpr ce("", m->args, noModes);
		ce.callee = &g; ce.line = m->line; ce.col = m->col; ce.sty = m->sty; ce.res = m->res;
		return callValue(&ce);
	}
	if (m->res->kind != Resolved::BuiltinMethod) unsup("method call kind", m->line, m->col);
	for (Expr *x : m->args) if (!(m->object->sty && m->object->sty->k == TK::Str) && replacesPlace(m->object, x)) unsup("a method whose argument puts another value in the place of its receiver", m->line, m->col); // the VM read the receiver first (a string receiver is taken by value: eval_order_in_place)
	if (m->object->type == ExprType::VAR && m->res && !m->res->sig.empty()) { // S23: a method that changes a const reference raises ConstError
		VarInfo *cr = find(static_cast<VarExpr *>(m->object)->name);
		if (cr && cr->constRef) {
			bool inPlace = m->res->sig[0] == '!' || (m->object->sty && m->object->sty->k == TK::Str && m->sty && m->sty->k == TK::Str && !copyAsked(m));
			if (inPlace) {
				K rk2 = m->sty ? kindOf(m->sty) : K::N;
				std::string rz = "ys::raise(\"ConstError\", " + quote("Cannot call mutating method '" + m->method + "' on const object") + ", " + std::to_string(m->line) + ", " + std::to_string(m->col) + ")";
				if (rk2 == K::N) return Em{rz, K::N};
				if (rk2 == K::S || rk2 == K::LI || rk2 == K::LF || rk2 == K::LB || rk2 == K::G || rk2 == K::I || rk2 == K::F || rk2 == K::B)
					return Em{"ys::raise_v<" + cppK(rk2, m->sty) + ">" + rz.substr(9), rk2, false, m->sty}; // never returns; the value is discarded or the program ends first
				unsup("in-place method on a const reference with a result", m->line, m->col);
			}
		}
	}
	if (m->res && !m->res->sig.empty() && m->res->sig[0] == '!' && m->object->type == ExprType::VAR && isConstName(static_cast<VarExpr *>(m->object)->name) && !copyAsked(m)) unsup("in-place method on a const variable (the VM raises ConstError)", m->line, m->col);
	if (m->object->sty && m->object->sty->k == TK::Str && m->sty && m->sty->k == TK::Str && m->object->type == ExprType::VAR && isConstName(static_cast<VarExpr *>(m->object)->name) && !copyAsked(m))
		unsup("string method on a const variable that is not a copy (most string methods work in place and the VM raises ConstError)", m->line, m->col);
	if (m->object->type == ExprType::INDEX && static_cast<IndexExpr *>(m->object)->base->sty && kindOf(static_cast<IndexExpr *>(m->object)->base->sty) == K::TL && m->res && !m->res->sig.empty() && m->res->sig[0] == '!') return tlMutCall(m);
	Em recv;
	{ // D190: an in-place method: the chain of the receiver is checked for the const bit
		WCtx wsv = wctx;
		const bool strInPlace = m->res && m->object->sty && m->object->sty->k == TK::Str && m->sty && m->sty->k == TK::Str && !copyAsked(m); // D217: `s.upper()` changes s (the VM raises on a const one)
		if (constTags && m->res && ((!m->res->sig.empty() && m->res->sig[0] == '!') || strInPlace)) wctx = WCtx{true, m->method, m->line, m->col, false};
		const bool joinComp = m->method == "join" && m->args.size() <= 1 && m->object->type == ExprType::COMPREHENSION && (m->args.empty() || m->args[0]->type == ExprType::STRING) && m->res && m->res->kind != Resolved::Method && !getenv("YMM_NO_METHODS");
		if (joinComp) { // sp3: the comprehension of strings is joined as it runs: one string, no list of strings
			const std::string lit = m->args.empty() ? std::string() : static_cast<StringExpr *>(m->args[0])->val;
			joinSepOn = true; joinSepC = quote(lit) + ", " + std::to_string(lit.size()); joinUsed = false;
		}
		recv = ex(m->object);
		joinSepOn = false;
		if (joinUsed) { joinUsed = false; wctx = std::move(wsv); gUsesMeth = true; return Em{recv.c, K::S}; }
		wctx = wsv;
	}
	if (recv.k == K::FX) return fxMethod(m, recv);
	if (recv.k == K::VC) return vecMethod(m, recv);
	if (recv.k == K::LO) {
		const std::string &mn = m->method;
		TypeP et = recv.ty->args[0];
		bool lv = isPlace(m->object), dc = m == discardExpr;
		Sink sk{"ys::S_ELEM", "", m->line, m->col};
		if (lv && dc && mn == "append" && m->args.size() == 1) return Em{"(" + recv.c + ".push_back(" + convO(m->args[0], sk) + "), 0)", K::N};
		if (lv && dc && mn == "insert" && m->args.size() == 2) {
			Em i = ex(m->args[0]);
			if (i.k != K::I || i.big) unsup("insert index", m->line, m->col);
			if (orderSeen({m->object, m->args[0], m->args[1]})) { const std::string r = tmp(), at = tmp(), v = tmp(); return Em{"\001 auto &&" + r + " = " + recv.c + "; const ys::i64 " + at + " = " + i.c + "; " + cppT(et) + " " + v + "(" + convO(m->args[1], sk) + "); ys::list_insert(" + r + ", " + at + ", std::move(" + v + "), " + where + "); 0; })", K::N}; }
			return Em{"(ys::list_insert(" + recv.c + ", " + i.c + ", " + cppT(et) + "(" + convO(m->args[1], sk) + "), " + where + "), 0)", K::N};
		}
		if (lv && dc && mn == "clear" && m->args.empty()) return Em{"(" + recv.c + ".clear(), 0)", K::N};
		if (lv && dc && mn == "reverse" && m->args.empty()) return Em{"(ys::list_reverse(" + recv.c + "), 0)", K::N};
		if (lv && mn == "pop" && m->args.empty()) return Em{"ys::list_pop(" + recv.c + ", " + where + ")", K::O, false, et};
		if (lv && mn == "pop" && m->args.size() == 1) {
			Em i = ex(m->args[0]);
			if (i.k != K::I || i.big) unsup("pop index", m->line, m->col);
			return Em{"ys::list_pop_at_o(" + recv.c + ", " + i.c + ", " + where + ")", K::O, false, et};
		}
		if ((mn == "index" || mn == "count") && m->args.size() == 1) { // 8H: the first object equal to the argument (the class's own equality), evaluated left to right
			Em x = ex(m->args[0]);
			if (x.k != K::O || !x.ty || cppT(x.ty) != cppT(et)) unsup("list method " + mn + " with this argument", m->line, m->col);
			return Em{"ys::list_" + mn + "_o(" + recv.c + ", " + x.c + ")", K::I};
		}
		if ((mn == "copy" || mn == "to_list") && m->args.empty()) return Em{cppT(recv.ty) + "(" + recv.c + ")", K::LO, false, recv.ty}; // (to_list: the tuple of a variadic parameter as a list; the objects are shared)
		if (mn == "reversed" && m->args.empty()) return Em{"[](" + cppT(recv.ty) + " l) { ys::list_reverse(l); return l; }(" + recv.c + ")", K::LO, false, recv.ty};
		if (mn == "map" && m->args.size() == 1) { // the function runs on each object, in order; the objects are shared, not boxed
			Em f = ex(m->args[0]);
			K rk = kindOf(m->sty);
			if (f.k != K::FN || !f.ty || f.ty->args.size() != 1 || cppT(f.ty->args[0]) != cppT(et) || !(isList(rk) || rk == K::G) || cppT(m->sty->args[0]) != cppT(f.ty->ret)) unsup("map on a list of objects with this function", m->line, m->col);
			if (rk == K::G && kindOf(m->sty->args[0]) == K::S && m->args[0]->type == ExprType::LAMBDA && (m == printArg || forColls.count(m) || strFrozen)) { gUsesMeth = true; return Em{"ys::sm::l_map<" + cppT(m->sty) + ">(" + recv.c + ", " + markedCallback(m, m->args[0], f.c) + ")", rk, false, m->sty}; } // new cells: only a program that changes a string in place could tell them from the function's own
			if (rk == K::G && (kindOf(m->sty->args[0]) != K::NM && kindOf(m->sty->args[0]) != K::T)) unsup("map on a list of objects returning cells", m->line, m->col);
			return Em{"ys::list_map<" + cppT(m->sty) + ">(" + recv.c + ", " + markedCallback(m, m->args[0], f.c) + ")", rk, false, m->sty};
		}
		if ((lv && dc && mn == "sort" && m->args.empty()) || (mn == "sorted" && m->args.empty())) { // LT7: a stable sort by the class's own __less__ (a hook without calls: its order of evaluation cannot be seen)
			FnInfo *lt = dunderOn(et, "__less__");
			bool pure = lt && lt->ret == K::B && lt->f->params.size() == 1;
			if (pure) visitStmts(lt->f->body, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL || x->type == ExprType::LAMBDA) pure = false; });
			if (!pure) unsup("list method " + mn + " on a list of objects whose __less__ is missing or has calls", m->line, m->col);
			const std::string less = "[](const " + cppT(et) + " &a, const " + cppT(et) + " &b) { return a->" + CN(lt->cls->name) + "::" + lt->cpp + "(b); }";
			if (mn == "sorted") return Em{"[](" + cppT(recv.ty) + " l) { ys::list_sort_less(l, " + less + "); return l; }(" + recv.c + ")", K::LO, false, recv.ty};
			return Em{"(ys::list_sort_less(" + recv.c + ", " + less + "), 0)", K::N};
		}
		{ // the methods that only pick, test or order the elements: the result holds the very objects, as in the VM
			const std::string sm = "ys::sm::";
			const size_t n = m->args.size();
			TypeP ft = n == 1 && m->args[0]->sty && m->args[0]->sty->k == TK::Func ? m->args[0]->sty : nullptr;
			if (ft && (ft->args.size() != 1 || cppT(ft->args[0]) != cppT(et))) ft = nullptr;
			const bool test = ft && ft->ret && ft->ret->k == TK::Bool;
			std::string pick; // the runtime template of a method that takes one function
			K rk = K::B;
			TypeP rty = nullptr;
			if (test && (mn == "filter" || mn == "select" || mn == "reject")) { pick = mn == "reject" ? "l_reject" : "l_filter"; rk = K::LO; rty = recv.ty; }
			else if (test && (mn == "any" || mn == "all" || mn == "none")) pick = "l_" + mn + "_f";
			else if (test && mn == "find" && kindOf(m->sty) == K::O) { pick = "l_find_o"; rk = K::O; rty = m->sty; }
			else if (test && mn == "find_index") { pick = "l_find_index"; rk = K::I; }
			else if (ft && dc && mn == "each") { pick = "l_each"; rk = K::N; }
			else if (ft && ft->ret && (ft->ret->k == TK::Int || ft->ret->k == TK::Float || ft->ret->k == TK::Str || scalarTupleKey(ft->ret)) && !bigT(ft->ret) && (mn == "sorted_by" || (lv && dc && mn == "sort_by"))) { pick = mn == "sort_by" ? "l_sort_by_o" : "l_sorted_by"; rk = mn == "sort_by" ? K::N : K::LO; rty = rk == K::N ? nullptr : recv.ty; }
			if (!pick.empty()) {
				Em f = ex(m->args[0]);
				if (f.k != K::FN || !(m->args[0]->type == ExprType::LAMBDA || m->args[0]->type == ExprType::VAR)) unsup("list method " + mn + " with this function", m->line, m->col);
				gUsesMeth = true;
				std::string call = sm + pick + "(" + recv.c + ", " + markedCallback(m, m->args[0], f.c) + ")";
				return Em{rk == K::N ? "(" + call + ", 0)" : call, rk, false, rty};
			}
			if ((mn == "reduce" || mn == "fold") && n == 2 && m->sty && kindOf(m->sty) == K::O) { // `xs.reduce(f, init)` / `xs.fold(init, f)`: the objects are folded in order; the callback sees a snapshot
				const size_t fi2 = mn == "reduce" ? 0 : 1;
				TypeP f2 = m->args[fi2]->sty;
				if (!f2 || f2->k != TK::Func || f2->args.size() != 2 || cppT(f2->args[0]) != cppT(m->sty) || cppT(f2->args[1]) != cppT(et) || cppT(f2->ret) != cppT(m->sty) || !(m->args[fi2]->type == ExprType::LAMBDA || m->args[fi2]->type == ExprType::VAR) || !m->args[1 - fi2]->sty || cppT(m->args[1 - fi2]->sty) != cppT(m->sty) || mayBeNull(m->args[1 - fi2]))
					unsup("list method " + mn + " on a list of objects with these arguments", m->line, m->col);
				const std::string r0 = tmp(), a0 = tmp(), a1 = tmp();
				Em e0 = ex(m->args[0]), e1 = ex(m->args[1]); // (the arguments run in the order written)
				if (e0.k != (fi2 == 0 ? K::FN : K::O) || e1.k != (fi2 == 0 ? K::O : K::FN)) unsup("list method " + mn + " on a list of objects with these arguments", m->line, m->col);
				(fi2 == 0 ? e0 : e1).c = markedCallback(m, m->args[fi2], (fi2 == 0 ? e0 : e1).c);
				gUsesMeth = true;
				return Em{"\001 auto " + r0 + " = " + recv.c + "; auto " + a0 + " = " + e0.c + "; auto " + a1 + " = " + e1.c + "; " + sm + "l_fold_o(std::move(" + r0 + "), " + (fi2 == 0 ? a1 + ", " + a0 : a0 + ", " + a1) + "); })", K::O, false, m->sty};
			}
			if ((mn == "first" || mn == "last") && n == 0) { gUsesMeth = true; return Em{sm + "l_end_o(" + recv.c + ", " + (mn == "last" ? "true" : "false") + ", " + where + ")", K::O, false, et}; }
			if (mn == "is_empty" && n == 0) return Em{"(" + recv.c + ").empty()", K::B};
			if (n == 1 && (lv || simpleObj(m->args[0])) && m->args[0]->sty && cppT(m->args[0]->sty) == cppT(et) && !mayBeNull(m->args[0]) && (mn == "contains" || (lv && dc && mn == "remove"))) {
				Em x = ex(m->args[0]);
				gUsesMeth = true;
				if (x.k == K::O) return mn == "contains" ? Em{"ys::list_has_o(" + cppT(et) + "(" + x.c + "), " + recv.c + ")", K::B} : Em{"(" + sm + "l_remove_o(" + recv.c + ", " + cppT(et) + "(" + x.c + "), " + where + "), 0)", K::N};
			}
			if (lv && dc && mn == "extend" && n == 1 && m->args[0]->sty && cppT(m->args[0]->sty) == cppT(recv.ty)) {
				Em x = ex(m->args[0]);
				gUsesMeth = true;
				if (x.k == K::LO) return Em{"(" + sm + "l_extend(" + recv.c + ", " + x.c + "), 0)", K::N};
			}
		}
		unsup("list method " + mn + " on a list of objects", m->line, m->col);
	}
	if (recv.k == K::SE) { // add / remove / discard as statements on a variable or field (the VM's setAdd is an insert; a loop runs over a snapshot)
		const std::string &mn = m->method;
		TypeP et = recv.ty->args[0];
		K ek = kindOf(et);
		if ((mn == "add" || mn == "remove" || mn == "discard") && m->args.size() == 1 && isPlace(m->object) && m == discardExpr) {
			TupSink ts(*this, mn == "add" ? m->args[0] : nullptr, "Cannot put ", m->args[0]->type == ExprType::TUPLE && ek == K::T ? "set()[" + vmTypeWord(et) + "]" : "", m->line, m->col);
			Em a = ex(m->args[0]);
			if (a.k != ek) unsup("set element of this kind", m->line, m->col);
			Sink sk{"ys::S_TYPED", "", m->line, m->col};
			std::string v = conv(a, ek, sk, m->line, m->col, et);
			if (mn == "add") return Em{"(" + recv.c + ".insert(" + v + "), 0)", K::N};
			if (mn == "discard") return Em{"(" + recv.c + ".erase(" + v + "), 0)", K::N};
			return Em{"(ys::sremove(" + recv.c + ", " + v + ", " + where + "), 0)", K::N};
		}
		if ((mn == "add_all" || mn == "remove_all") && m->args.size() == 1 && isPlace(m->object) && m == discardExpr && (ek == K::I || ek == K::S) && !bigT(et)) { // N1 (D196): the VM inserts / erases the items in order (methods_ext_misc.cpp)
			TempObj owner(*this, m->args[0]);
			Em a = ex(m->args[0]);
			if (!a.ty || a.ty->k != TK::List || a.ty->args.size() != 1 || cppT(a.ty->args[0]) != cppT(et) || a.k != (ek == K::I ? K::LI : K::G)) unsup("set " + mn + " with a list of another type", m->line, m->col);
			std::string t = tmp();
			return Em{"([&]() { " + owner.pre + "auto &&" + t + " = " + a.c + "; for (auto &e_ : " + t + ") " + recv.c + (mn == "add_all" ? ".insert(" : ".erase(") + (ek == K::I ? "e_" : "*e_") + "); return 0; }())", K::N};
		}
		static const std::map<std::string, std::string> algebra = {{"union", "ys::set_union"}, {"intersection", "ys::set_inter"}, {"difference", "ys::set_diff"}, {"symmetric_difference", "ys::set_symdiff"}};
		static const std::map<std::string, std::string> tests = {{"issubset", "ys::set_subset"}, {"is_subset", "ys::set_subset"}, {"issuperset", "ys::set_superset"}, {"is_superset", "ys::set_superset"}, {"isdisjoint", "ys::set_disjoint"}, {"is_disjoint", "ys::set_disjoint"}};
		auto al = algebra.find(mn);
		auto ts = tests.find(mn);
		if ((al != algebra.end() || ts != tests.end()) && m->args.size() == 1) { // the VM's own loops, in the same order (methods.cpp, methods_ext_misc.cpp)
			bool constGlobal = m->object->type == ExprType::VAR && isConstName(static_cast<VarExpr *>(m->object)->name) && binds.count(static_cast<VarExpr *>(m->object)->name) && binds[static_cast<VarExpr *>(m->object)->name].n == 1 && binds[static_cast<VarExpr *>(m->object)->name].isConst; // N6: a never-rebound `let const` global reads the same before and after the argument
			if (effectful(m->object) && effectful(m->args[0]) && !constGlobal) unsup("set method with two effectful operands", m->line, m->col);
			Em a = ex(m->args[0]);
			if (a.k != K::SE || cppT(a.ty) != cppT(recv.ty)) unsup("set method with a set of another type", m->line, m->col);
			if (al != algebra.end()) return Em{al->second + "(" + recv.c + ", " + a.c + ")", K::SE, false, recv.ty};
			return Em{ts->second + "(" + recv.c + ", " + a.c + ")", K::B};
		}
		if (mn == "to_list" && m->args.empty()) {
			K rk = kindOf(m->sty);
			if (!(rk == K::G || rk == K::LI)) unsup("set to_list() of this type", m->line, m->col);
			if (isList(ek) || ek == K::G || ek == K::LX) unsup("to_list() of a set of lists (the VM's list holds the very lists of the set)", m->line, m->col);
			return Em{"ys::set_to_list<" + cppT(m->sty) + ">(" + recv.c + ")", rk, false, m->sty};
		}
		if (mn == "clear" && m->args.empty() && isPlace(m->object)) return Em{"(ys::set_clear(" + recv.c + "), 0)", K::N}; // LT2: emptied the VM's way (moved out, then cleared: the table starts over)
		if (mn == "pop" && m->args.empty() && isPlace(m->object) && (ek == K::I || ek == K::S) && !bigT(et)) return Em{"ys::set_pop(" + recv.c + ", " + where + ")", ek, false, et}; // LT2: the VM takes the first element of its table
		if (mn == "join" && m->args.size() <= 1 && ek == K::S) { // LT2: the elements in the table's order, a str separator
			std::string sep = "std::string()";
			if (m->args.size() == 1) { Em a = ex(m->args[0]); if (a.k != K::S) unsup("set join with a separator that is not a str", m->line, m->col); sep = a.c; }
			return Em{"ys::set_join(" + recv.c + ", " + sep + ")", K::S};
		}
		{ Em nr; if (setMethodNative(m, recv, nr)) return nr; } // N8
		if (mn == "is_empty" && m->args.empty()) return Em{"(" + recv.c + ").empty()", K::B};
		if ((mn == "min" || mn == "max" || mn == "sum") && m->args.empty() && (ek == K::I || ek == K::S) && !bigT(et) && m->sty && kindOf(m->sty) == ek) { // the VM's own method on a set built from the elements
			std::string t = tmp(), loc2 = std::to_string(m->line) + ", " + std::to_string(m->col);
			Em r = fromV("ys::call_method(" + t + ", " + quote(mn) + ", {}, " + loc2 + ")", m->sty, m->line, m->col);
			return Em{"\001 ys::V " + t + " = ys::call_func(\"set\", {ys::vof(" + (ek == K::S ? "[&]() { std::vector<ys::Cp<std::string>> v_; for (auto &e_ : " + recv.c + ") v_.push_back(ys::mkc<std::string>(e_)); return v_; }()" : "std::vector<" + cppT(et) + ">((" + recv.c + ").begin(), (" + recv.c + ").end())") + ")}, " + loc2 + "); " + r.c + "; })", r.k, r.big, r.ty};
		}
		static const std::set<std::string> viaVm = {"any", "all", "select", "reject", "partition", "map", "All_Of", "Any_Of", "None_Of", "One_Of", "find", "average", "count", "fold", "reduce"};
		if (viaVm.count(mn) && (ek == K::I || ek == K::S) && !bigT(et) && !(m->res && !m->res->sig.empty() && m->res->sig[0] == '!')) { // N6: the VM's own method on a set rebuilt from the elements in table order (the result order is the VM's)
			std::string t = tmp(), loc2 = std::to_string(m->line) + ", " + std::to_string(m->col), list;
			for (size_t i = 0; i < m->args.size(); i++) list += (i ? ", " : "") + vOf(ex(m->args[i]), m->line, m->col);
			Em r = fromV("ys::call_method(" + t + ", " + quote(mn) + ", {" + list + "}, " + loc2 + ")", m->sty, m->line, m->col);
			return Em{"\001 ys::V " + t + " = ys::call_func(\"set\", {ys::vof(" + (ek == K::S ? "[&]() { std::vector<ys::Cp<std::string>> v_; for (auto &e_ : " + recv.c + ") v_.push_back(ys::mkc<std::string>(e_)); return v_; }()" : "std::vector<" + cppT(et) + ">((" + recv.c + ").begin(), (" + recv.c + ").end())") + ")}, " + loc2 + "); " + r.c + "; })", r.k, r.big, r.ty};
		}
		if (mn == "copy" && m->args.empty()) return Em{cppT(recv.ty) + "(" + recv.c + ")", K::SE, false, recv.ty}; // the VM copies the hash table itself (same order); `$s` re-inserts (scopy)
		unsup("set method " + mn, m->line, m->col);
	}
	if (recv.k == K::D) {
		const std::string &mn = m->method;
		TypeP kt = recv.ty->args[0], vt = recv.ty->args[1];
		K kk = kindOf(kt), vk = kindOf(vt);
		if (bigT(vt)) unsup("dict method on a dict with bigint values", m->line, m->col);
		if (mn == "pop" && m->args.size() == 1 && m == discardExpr && isPlace(m->object) && !isOrdered(recv.ty) && !bigT(kt) && (kk == K::I || kk == K::S)) { // `d.pop(k)` with the value dropped: the same as `del d[k]` (a missing key raises the same KeyError)
			Em pk = ex(m->args[0]);
			if (pk.k == kk && !pk.big) return Em{"(ys::dpop_drop(" + recv.c + ", " + pk.c + ", " + std::to_string(m->line) + ", " + std::to_string(m->col) + "), 0)", K::N};
		}
		if (dictCell(vt) && mn != "keys" && mn != "sorted_keys" && mn != "has_key" && mn != "is_empty") unsup("dict method " + mn + " on a dict of lists", m->line, m->col);
		const bool unionVals = (vk == K::NM || vk == K::U) && !isClassUnion(vt); // 8L: the VM's own method on a dict of scalar unions (merge, invert, has_value ...)
		if ((vk == K::NM || vk == K::U) && mn != "keys" && mn != "sorted_keys" && !(unionVals && mn != "get" && mn != "values" && mn != "items" && mn != "sorted_by_value" && mn != "clear")) unsup("dict method " + mn + " on a dict of unions", m->line, m->col);
		Sink sk{"ys::S_PARAM", "", m->line, m->col};
		if (mn == "keys" && m->args.empty()) {
			K rk = kindOf(m->sty);
			if (!(rk == K::G || rk == K::LI)) unsup("dict keys() of this type", m->line, m->col);
			return Em{"ys::dkeys<" + cppT(m->sty) + ">(" + recv.c + ")", rk, false, m->sty};
		}
		if (mn == "values" && m->args.empty()) {
			K rk = kindOf(m->sty);
			if (!(rk == K::G || rk == K::LI || rk == K::LF || rk == K::LB || rk == K::LO)) unsup("dict values() of this type", m->line, m->col);
			return Em{"ys::dvalues<" + (rk == K::LB ? std::string("std::vector<ys::B8>") : cppT(m->sty)) + ">(" + recv.c + ")", rk, false, m->sty};
		}
		if (mn == "items" && m->args.empty()) {
			if (kindOf(m->sty) != K::G || m->sty->args.size() != 1 || kindOf(m->sty->args[0]) != K::T) unsup("dict items() of this type", m->line, m->col);
			return Em{"ys::ditems<" + cppT(m->sty) + ">(" + recv.c + ")", K::G, false, m->sty};
		}
		if ((mn == "sorted_keys" || mn == "sorted_by_value") && m->args.size() <= 1 && (mn == "sorted_keys" || vk == K::I || vk == K::F || vk == K::B || vk == K::S)) { // stable sort, then reversed when asked
			std::string rv = "false";
			if (m->args.size() == 1) { Em a = ex(m->args[0]); if (a.k != K::B) unsup("dict " + mn + " argument", m->line, m->col); rv = a.c; }
			K rk = kindOf(m->sty);
			if (mn == "sorted_keys" && (rk == K::G || rk == K::LI)) return Em{"ys::dsorted_keys<" + cppT(m->sty) + ">(" + recv.c + ", " + rv + ")", rk, false, m->sty};
			if (mn == "sorted_by_value" && rk == K::G) return Em{"ys::dsorted_by_value<" + cppT(m->sty) + ">(" + recv.c + ", " + rv + ")", rk, false, m->sty};
		}
		if (mn == "clear" && m->args.empty() && isPlace(m->object) && m == discardExpr) return Em{"(ys::dclear(" + recv.c + "), 0)", K::N};
		if (mn == "get" && (m->args.size() == 1 || m->args.size() == 2)) {
			Em k = ex(m->args[0]);
			if (k.k != kk || k.big) unsup("dict get() with this key", m->line, m->col);
			if (m->args.size() == 2) {
				if (kindOf(m->sty) != vk) unsup("dict get() with a default of another type", m->line, m->col);
				Em dv = ex(m->args[1]);
				if (dv.big && !safeInt(m->args[1])) unsup("dict get() with a default that can overflow", m->line, m->col);
				if (m == slotGet && slotMade) return Em{slotName, vk, false, vt};
				if (m == slotGet) return Em{"(" + slotName + " ? *" + slotName + " : " + cppT(vt) + "(" + conv(dv, vk, sk, m->line, m->col, vt) + "))", vk, false, vt};
				std::string r = tmp(), tk = tmp(), td = tmp();
				if (kk == K::S && cppT(kt) == "std::string" && vt->k != TK::Class && isOneStrAt(k.c)) // sp10: `d.get(s[i], dflt)`: the key is one byte, looked up without making a string
					return Em{"\001 auto &&" + r + " = " + recv.c + "; char " + tk + " = ys::str_ch(" + k.c.substr(sizeof "ys::str_at1(" - 1) + "; " + cppT(vt) + " " + td + " = " + conv(dv, vk, sk, m->line, m->col, vt) + "; ys::dget_ch(" + r + ", " + tk + ", " + td + "); })", vk, false, vt};
				return Em{"\001 auto &&" + r + " = " + recv.c + "; " + operandT(cppT(kt), m->args[0], {m->args[1]}) + " " + tk + " = " + k.c + "; " + operandT(cppT(vt), m->args[1]) + " " + td + " = " + conv(dv, vk, sk, m->line, m->col, vt) + "; ys::dget(" + r + ", " + tk + ", " + td + "); })", vk, false, vt};
			}
			if (kindOf(m->sty) == K::O && vt->k == TK::Class) { std::string r = tmp(), tk = tmp(); return Em{"\001 auto &&" + r + " = " + recv.c + "; " + operandT(cppT(kt), m->args[0]) + " " + tk + " = " + k.c + "; ys::dget(" + r + ", " + tk + ", " + cppT(vt) + "()); })", K::O, false, m->sty}; } // a missing key: the null handle
			if (kindOf(m->sty) != K::P) unsup("dict get() result type", m->line, m->col);
			std::string r = tmp(), tk = tmp();
			return Em{"\001 auto &&" + r + " = " + recv.c + "; " + operandT(cppT(kt), m->args[0]) + " " + tk + " = " + k.c + "; ys::dget(" + r + ", " + tk + "); })", K::P, false, m->sty};
		}
		{ Em nr; if (dictMethodNative(m, recv, isPlace(m->object), m == discardExpr, nr)) return nr; } // N8
		if ((kk == K::I || kk == K::S) && (vk == K::I || vk == K::F || vk == K::B || vk == K::S || unionVals) && !bigT(kt)) { // any other method of a dict of scalars: the VM's own, on a copy of the dict, read back when it changes the dict
			bool mutating = m->res && !m->res->sig.empty() && m->res->sig[0] == '!' && !copyAsked(m);
			if (mutating && !isPlace(m->object)) unsup("in-place dict method on a temporary", m->line, m->col);
			std::string list;
			for (size_t i = 0; i < m->args.size(); i++) list += (i ? ", " : "") + vOf(ex(m->args[i]), m->line, m->col);
			std::string call = mcallText(m, mutating ? "" : "static_cast<const " + cppT(recv.ty) + " &>(", recv.c, mutating ? "" : ")", list, where);
			if (m->sty && m->sty->k == TK::None) return Em{"((void)" + call + ")", K::N};
			if (mutating && unionVals && m == discardExpr) return Em{"((void)" + call + ")", K::N}; // 8L: the result (the dict itself) is dropped
			return fromV(call, m->sty, m->line, m->col);
		}
		unsup("dict method " + mn, m->line, m->col);
	}
	if (recv.k == K::I || recv.k == K::F || recv.k == K::B || recv.k == K::NM || recv.k == K::RG || recv.k == K::T) { // (a tuple too: the VM's own method on a copy) a method of a number (or a range value, S21): the VM's own, on a copy (numbers are values)
		if (recv.k == K::F && m->args.empty() && (m->method == "floor" || m->method == "ceil" || m->method == "trunc") && m->sty && m->sty->k == TK::Int && !recv.big) { // a float inside the 64-bit range: the C++ function; anything else (nan, inf, a huge value: a big int or an error) is the VM's own method
			std::string x = tmp();
			Em slow = fromV("ys::call_method(ys_fv, " + quote(m->method) + ", {}, " + where + ")", m->sty, m->line, m->col);
			return Em{"[&](double " + x + ") -> ys::I { if (__builtin_expect(std::fabs(" + x + ") < 9.0e18, 1)) return ys::mk((long long)std::" + m->method + "(" + x + ")); ys::V ys_fv = ys::V::of(" + x + "); return " + slow.c + "; }(" + recv.c + ")", K::I, true};
		}
		if (recv.k == K::RG && recv.ty && recv.ty->k == TK::Bytes && !copyAsked(m)) { // the hot methods of a bytes as plain C++ on the object's vector (the VM's own errors come from the slow paths of the helpers)
			const std::string &mn = m->method;
			auto u8 = [&](const Em &e) { return e.k == K::FX && e.ty && cppT(e.ty) == "uint8_t"; };
			auto plainInt = [&](const Em &e) { return u8(e) || (e.k == K::I && !e.big); };
			const bool place = isPlace(m->object), asStmt = m == discardExpr || (m->sty && m->sty->k == TK::None);
			if (mn == "append" && m->args.size() == 1 && place && asStmt) {
				Em a = ex(m->args[0]);
				if (plainInt(a)) return Em{"((void)ys::bpush(" + recv.c + ", (int64_t)(" + a.c + "), " + where + "))", K::N};
			}
			if (mn == "pop" && m->args.empty() && place && m->sty && m->sty->k != TK::Bytes) return Em{"ys::bpop(" + recv.c + ", " + where + ")", K::FX, false, m->sty};
			if (mn == "clear" && m->args.empty() && place && asStmt) return Em{"((void)ys::bclear(" + recv.c + "))", K::N};
			if (mn == "extend" && m->args.size() == 1 && place && asStmt) {
				Em a = ex(m->args[0]);
				TypeP at = m->args[0]->sty;
				for (auto [made, direct] : {std::pair<std::string, std::string>{"ys::bytes_pslice(", "ys::bextend_slice("}, {"ys::bytes_str(", "ys::bextend_str("}}) { // `d[a:b]` and `bytes(text)` need no object of their own
					if (!(made == "ys::bytes_str(" ? m->args[0]->type == ExprType::CALL : m->args[0]->type == ExprType::INDEX)) continue;
					size_t i = a.c.find(made);
					if (i == 0 || (i != std::string::npos && i >= 7 && a.c.compare(i - 7, 7, "return ") == 0 && a.c.compare(0, 7, "[&]() {") == 0)) return Em{"((void)" + a.c.substr(0, i) + direct + recv.c + ", " + a.c.substr(i + made.size()) + ")", K::N};
				}
				if (a.k == K::RG && at && at->k == TK::Bytes) return Em{"((void)ys::bextend(" + recv.c + ", " + a.c + "))", K::N};
				if (a.k == K::LI && !a.big && at && at->k == TK::List && at->args.size() == 1 && !bigT(at->args[0])) return Em{"((void)ys::bextend_ints(" + recv.c + ", " + a.c + ", " + where + "))", K::N};
				if (a.k == K::LX && at && at->k == TK::List && at->args.size() == 1 && cppT(at->args[0]) == "uint8_t") return Em{"((void)ys::bextend_u8(" + recv.c + ", " + a.c + "))", K::N};
			}
			if ((mn == "find" || mn == "index" || mn == "count") && m->args.size() == 1 && m->sty && m->sty->k == TK::Int) {
				Em a = ex(m->args[0]);
				if (a.k == K::RG && m->args[0]->sty && m->args[0]->sty->k == TK::Bytes) return Em{std::string(mn == "count" ? "ys::bcount(" : "ys::bfind(") + recv.c + ", " + a.c + ")", K::I};
				if (mn != "count" && plainInt(a)) return Em{"ys::bfind_i(" + recv.c + ", (int64_t)(" + a.c + "), " + where + ")", K::I};
			}
			if (mn == "hex" && m->args.empty()) return Em{"ys::bytes_hex(" + recv.c + ")", K::S};
			if ((mn == "to_str" || mn == "decode") && m->args.empty()) return Em{"ys::bytes_to_str(" + recv.c + ", " + where + ")", K::S};
		}
		bool mutating = m->res && !m->res->sig.empty() && m->res->sig[0] == '!' && !copyAsked(m);
		if (mutating && recv.k == K::RG && recv.ty && recv.ty->k == TK::Bytes) { // an in-place method of a bytes: the VM's own, on the object of the variable
			if (!isPlace(m->object)) unsup("in-place bytes method on a temporary", m->line, m->col);
			std::string list;
			for (size_t i = 0; i < m->args.size(); i++) list += (i ? ", " : "") + vOf(ex(m->args[i]), m->line, m->col);
			std::string call = "ys::call_method((" + recv.c + ").v, " + quote(m->method) + ", {" + list + "}, " + where + ")";
			if (m->sty && m->sty->k == TK::None) return Em{"((void)" + call + ")", K::N};
			if (m->sty && m->sty->k == TK::Bytes) { // `-> self`: only as a statement (a bound result would have to be a copy)
				if (m != discardExpr) unsup("the result of an in-place bytes method that returns the bytes", m->line, m->col);
				return Em{"((void)" + call + ")", K::N};
			}
			return fromV(call, m->sty, m->line, m->col);
		}
		if (mutating && m->method == "append" && m->args.size() == 1 && m == discardExpr && recv.k == K::RG && recv.ty && recv.ty->k == TK::List && (libList(recv.ty) || jsonT(recv.ty)) && ownVmList(m->object)) {
			Em a = ex(m->args[0]);
			if (!(a.k == K::RG || a.k == K::NL || a.k == K::F || a.k == K::B || a.k == K::S || (a.k == K::I && (!a.big || safeInt(m->args[0]))))) unsup("append of this value to a list the VM holds", m->line, m->col);
			return Em{"((void)ys::V::push(" + recv.c + ", " + vOf(a, m->line, m->col) + "))", K::N};
		}
		if (mutating) unsup(libList(recv.ty) ? "in-place method on a list of file / Path objects (the list is the VM's own, shared by every copy)" : jsonT(recv.ty) || (recv.ty && recv.ty->k == TK::List) ? "in-place method on a list the VM holds (every copy of the variable is the same list)" : "in-place method on a number", m->line, m->col);
		if (recv.k == K::RG && !(recv.ty && recv.ty->k == TK::Tuple) && !libClassType(recv.ty) && !rangeKnown(m->object) && !(recv.ty && recv.ty->k == TK::Dict && jsonT(recv.ty))) unsup("method of a range of unknown element type", m->line, m->col);
		if (recv.k == K::I && !recv.big && m->method == "bit_length" && m->args.empty()) return Em{"ys::bit_length_i((ys::i64)(" + recv.c + "))", K::I}; // the VM's value, no method call by name
		std::string list, refDecls, refBack;
		for (size_t i = 0; i < m->args.size(); i++) list += (i ? ", " : "") + vOf(libClassType(recv.ty) ? libArg(m->args[i], refDecls, refBack) : ex(m->args[i]), m->line, m->col);
		std::string rv = tmp();
		std::string call = "\001 ys::V " + rv + " = " + (recv.k == K::NM ? "ys::vof(" + recv.c + ")" : recv.k == K::RG ? recv.c : recv.k == K::T ? vOf(recv, m->line, m->col) : "ys::V::of(" + recv.c + ")") + "; ys::call_method(" + rv + ", " + quote(m->method) + ", {" + list + "}, " + where + "); })";
		return withRefs(m->sty && m->sty->k == TK::None ? Em{"((void)" + call + ")", K::N} : fromV(call, m->sty, m->line, m->col), refDecls, refBack);
	}
	if (recv.k == K::LX) {
		const std::string &mn = m->method;
		TypeP et = recv.ty->args[0];
		bool lv = isPlace(m->object), dc = m == discardExpr;
		bool mutating = m->res && !m->res->sig.empty() && m->res->sig[0] == '!' && !copyAsked(m);
		if (lv && dc && mn == "append" && m->args.size() == 1) {
			Sink sk{"ys::S_ELEM", "", m->line, m->col};
			return Em{"(" + recv.c + ".push_back(" + convE(m->args[0], K::FX, sk, et) + "), 0)", K::N};
		}
		if (mutating && !lv) unsup("in-place list method on a temporary", m->line, m->col);
		std::string list;
		for (size_t i = 0; i < m->args.size(); i++) list += (i ? ", " : "") + vOf(ex(m->args[i]), m->line, m->col);
		std::string call = mcallText(m, mutating ? "" : "static_cast<const " + cppT(recv.ty) + " &>(", recv.c, mutating ? "" : ")", list, where);
		if (m->sty && m->sty->k == TK::None) return Em{"((void)" + call + ")", K::N};
		return fromV(call, m->sty, m->line, m->col);
	}
	if (!(recv.k == K::S || isList(recv.k) || recv.k == K::G)) unsup("method on this type", m->line, m->col);
	bool dictStr = false; // 8H: `d["k"].upper()` edits the stored string; dat() of a plain (non-const) dict variable is the string itself
	if (m->object->type == ExprType::INDEX && recv.k == K::S && strInPlaceMethod(m->method) && static_cast<IndexExpr *>(m->object)->base->sty && kindOf(static_cast<IndexExpr *>(m->object)->base->sty) == K::D) { // (a method that only reads, `split`, `count`, `find`, leaves the stored text alone)
		Expr *db = static_cast<IndexExpr *>(m->object)->base;
		VarInfo *dv = db->type == ExprType::VAR ? find(static_cast<VarExpr *>(db)->name) : nullptr;
		if (!dv || dv->k != K::D || dv->global || dv->boxed || dv->isAlias || dv->eref || isConstName(static_cast<VarExpr *>(db)->name) || m->object->sty->k != TK::Str) unsup("string method on a dict value (the VM changes the stored string in place; S15 n16)", m->line, m->col);
		dictStr = true;
	}
	// generics 6: a string a user function or method returns by value is a copy on the VM too (a string field, a local, a parameter, a fresh value): an in-place method edits the copy and
	// nothing else. Only a string element of a list (a cell twin, handled above) or a variable held in a list is the very object.
	auto copiedStr = [&](Expr *call) {
		if (recv.k != K::S || gConstSrc.count(call) || !call->res || !call->res->decl || (call->res->kind != Resolved::Method && call->res->kind != Resolved::UserFunction && call->res->kind != Resolved::ImportedFunction)) return false;
		auto it = fns.find(call->res->decl);
		if (it == fns.end() || !it->second.f) return false;
		FnInfo &fi = it->second;
		if (fi.ret != K::S || fi.cellTwin || fi.refTwin || fi.isVirtual || fi.wide || fi.retRef || fi.retGlob || fi.retFld || fi.retFldElem || fi.retElem >= 0 || fi.f->returnsRef) return false;
		bool shared = false;
		BoxScope boxScope(*this, fi.f); // D221: the callee's own names
		visitStmts(fi.f->body, [&](Stmt *st) {
			if (st->type != StmtType::RETURN) return;
			Expr *rv = static_cast<ReturnStmt *>(st)->value;
			if (twinShared(rv)) shared = true;
			if (rv && rv->type == ExprType::VAR) // a parameter handed back: a const one stays a const view on the VM (a write raises ConstError)
				for (auto &p : fi.f->params) if (p.name == static_cast<VarExpr *>(rv)->name) shared = true;
		}, [](Expr *) {});
		return !shared;
	};
	if ((m->object->type == ExprType::CALL || m->object->type == ExprType::METHOD_CALL) && m->object->res && m->object->res->decl && m->object->res->decl->returnsConst && m->res && !m->res->sig.empty() && m->res->sig[0] == '!' && ((m->sty && m->sty->k == TK::None) || m == discardExpr) && m->object->res->kind == Resolved::UserFunction && [&] { // only a function whose every `return` is a global variable (probed: a literal or a local that is returned stays a plain list on the VM)
			const FuncStmt *cf = m->object->res->decl;
			bool all = true, any = false;
			std::set<std::string> own;
			for (auto &pp : cf->params) own.insert(pp.name);
			visitStmts(cf->body, [&](Stmt *st) { if (st->type == StmtType::LET) own.insert(static_cast<LetStmt *>(st)->name); }, [](Expr *) {});
			visitStmts(cf->body, [&](Stmt *st) { if (st->type != StmtType::RETURN) return; any = true; Expr *rv = static_cast<ReturnStmt *>(st)->value; VarInfo *gv = rv && rv->type == ExprType::VAR ? find(static_cast<VarExpr *>(rv)->name) : nullptr; if (!gv || !gv->global || own.count(static_cast<VarExpr *>(rv)->name)) all = false; }, [](Expr *) {});
			return any && all;
		}())
		return Em{"((void)(" + recv.c + "), ys::raise(\"ConstError\", \"Cannot call mutating method '" + m->method + "' on const object\", " + std::to_string(m->line) + ", " + std::to_string(m->col) + "), 0)", K::N}; // the function returns `const list[...]`: the VM hands out a const view, a change raises
	if ((m->object->type == ExprType::CALL || m->object->type == ExprType::METHOD_CALL) && m->object->res && (m->object->res->kind == Resolved::Method || m->object->res->kind == Resolved::UserFunction || m->object->res->kind == Resolved::ImportedFunction || m->object->res->kind == Resolved::SuperCall) && (recv.k == K::S || (!m->res->sig.empty() && m->res->sig[0] == '!')) && !copiedStr(m->object))
		unsup("in-place method on the result of a user call (the VM returns the very object)", m->line, m->col);
	auto strField = [&](Expr *x) { // `r.name.upper()`: a declared string field of an object is changed in place, as on the VM; `kindOf` leaves unions and optionals out
		StaticRef sr;
		return x->type == ExprType::GET && x->sty && x->sty->k == TK::Str && classOfType(static_cast<GetExpr *>(x)->object->sty) && !staticRefOf(static_cast<GetExpr *>(x), sr);
	};
	if (m->object->type == ExprType::GET && recv.k == K::S && !strField(m->object) && !(m->sty && (m->sty->k == TK::List || m->sty->k == TK::Int || m->sty->k == TK::Bool) && m->method != "reserve" && m->method != "resize" && m->method != "append" && m->method != "sort" && m->method != "reverse")) unsup("in-place string method on a static or narrowed field", m->line, m->col);
	bool lvalue = isPlace(m->object) || dictStr || (recv.k == K::S && strField(m->object));
	bool disc = m == discardExpr;
	if (recv.k == K::S && m->object->type == ExprType::VAR && !m->args.empty() && aliasMutKind(m) && (recv.c.rfind("ys::unopt(", 0) == 0 || recv.c.rfind("std::get<", 0) == 0) && rebinds(effOf(m->args), m->object, true, true))
		unsup("a string of a union variable changed in place while its arguments give the variable a new value", m->line, m->col);
	if (recv.k == K::G) {
		const std::string &mn = m->method;
		TypeP et = recv.ty->args[0];
		K ek = kindOf(et);
		{ Em nr; if (listMethodNative(m, recv, lvalue, disc, nr)) return nr; } // N8
		bool mutating = m->res && !m->res->sig.empty() && m->res->sig[0] == '!' && !copyAsked(m);
		if (lvalue && disc && mn == "append" && m->args.size() == 1) {
			TupSink ts(*this, m->args[0]->type != ExprType::LIST || hasTypeWord(et) ? m->args[0] : nullptr, "Cannot put ", (m->args[0]->type == ExprType::TUPLE && ek == K::T) || (m->args[0]->type == ExprType::LIST && hasTypeWord(et)) ? "list()[" + vmTypeWord(et) + "]" : "", m->line, m->col);
			return Em{"(" + recv.c + ".push_back(" + handle(m->args[0], et) + "), 0)", K::N};
		}
		if (lvalue && disc && mn == "insert" && m->args.size() == 2) {
			Em i = ex(m->args[0]);
			if (i.k != K::I || i.big) unsup("insert index", m->line, m->col);
			TupSink ts(*this, hasTypeWord(et) ? m->args[1] : nullptr, "Cannot put ", hasTypeWord(et) ? "list()[" + vmTypeWord(et) + "]" : "", m->line, m->col);
			if (orderSeen({m->object, m->args[0], m->args[1]})) { const std::string r = tmp(), at = tmp(), v = tmp(); return Em{"\001 auto &&" + r + " = " + recv.c + "; const ys::i64 " + at + " = " + i.c + "; auto " + v + " = " + handle(m->args[1], et) + "; ys::list_insert(" + r + ", " + at + ", std::move(" + v + "), " + where + "); 0; })", K::N}; }
			return Em{"(ys::list_insert(" + recv.c + ", " + i.c + ", " + handle(m->args[1], et) + ", " + where + "), 0)", K::N};
		}
		if (lvalue && disc && mn == "clear" && m->args.empty()) return Em{"(" + recv.c + ".clear(), 0)", K::N};
		if (lvalue && disc && mn == "reverse" && m->args.empty()) return Em{"(ys::list_reverse(" + recv.c + "), 0)", K::N};
		if (lvalue && disc && mn == "sort" && m->args.empty() && ek == K::U && isClassUnion(et)) { // LT8K: a list of a union of objects: a stable sort, the left operand's own __less__ (hooks without calls: the order of evaluation cannot be seen)
			std::string chain;
			for (size_t i = 0; i < et->args.size(); i++) {
				if (et->args[i]->k == TK::None) unsup("sort of a union of objects that holds None", m->line, m->col);
				FnInfo *lt = dunderOn(et->args[i], "__less__");
				bool pure = lt && lt->ret == K::B && lt->f->params.size() == 1 && lt->f->params[0].sty && classOfType(lt->f->params[0].sty) && classRelated(et->args[i]->name, classOfType(lt->f->params[0].sty)->name);
				if (pure) pure = readsOnly(lt->f);
				if (!pure) unsup("list method sort on a union of objects whose __less__ is missing or has calls", m->line, m->col);
				chain += "if (a->index() == " + std::to_string(i) + ") return std::get<" + std::to_string(i) + ">(*a)->" + CN(lt->cls->name) + "::" + lt->cpp + "(std::visit([](const auto &y) -> " + cppT(lt->f->params[0].sty) + " { return y; }, *b)); ";
			}
			return Em{"(ys::list_sort_less(" + recv.c + ", [](const ys::Cp<" + cppT(et) + "> &a, const ys::Cp<" + cppT(et) + "> &b) -> bool { " + chain + "return false; }), 0)", K::N};
		}
		if (lvalue && disc && mn == "sort" && m->args.empty() && ek == K::U && !hasListAlt(et) && !bigT(et)) return Em{"(ys::list_sort_vm(" + recv.c + ", " + where + "), 0)", K::N}; // LT8I: a list of scalar unions: the VM's own sort (its order of comparisons, its TypeError)
		if (lvalue && disc && mn == "sort" && m->args.empty() && ek == K::S) return Em{"(ys::list_sort_str(" + recv.c + "), 0)", K::N};
		if (lvalue && disc && mn == "sort" && m->args.empty() && ek == K::T && et->k == TK::Tuple && !et->args.empty() && [&] { for (TypeP a : et->args) if (a->k != TK::Int || bigT(a)) return false; return true; }()) return Em{"(ys::list_sort_str(" + recv.c + "), 0)", K::N}; // sp9: a list of int tuples: the whole tuple, std::tuple's own order, stable
		if (lvalue && disc && mn == "sort" && m->args.empty() && (ek == K::LI || ek == K::LF || ek == K::LB)) return Em{"(ys::list_sort_cells(" + recv.c + "), 0)", K::N}; // LT-B5: a list of lists: the cells are moved, compared element by element
		if (lvalue && disc && mn == "sort" && m->args.size() == 3 && (ek == K::LI || ek == K::LF || ek == K::LB)) { // a list of lists with a comparator (docs/longtail.md batch 3)
			Em rv = ex(m->args[0]), mv = ex(m->args[1]), fn = ex(m->args[2]);
			if (rv.k != K::B || mv.k != K::B || fn.k != K::FN) unsup("sort of a list of lists with these arguments", m->line, m->col);
			return Em{"(ys::list_sort_cells_cmp(" + recv.c + ", " + fn.c + ", " + rv.c + ", " + mv.c + "), 0)", K::N};
		}
		if (lvalue && disc && mn == "extend" && m->args.size() == 1) {
			Em o = ex(m->args[0]);
			if (o.k != K::G) unsup("extend with this type", m->line, m->col);
			return Em{"(ys::list_extend_c(" + recv.c + ", " + o.c + "), 0)", K::N};
		}
		if (lvalue && mn == "pop" && m->args.empty() && bigT(et)) return Em{"ys::num_I(ys::dr(ys::list_pop(" + recv.c + ", " + where + ")))", K::I, true, et};
		if (lvalue && mn == "pop" && m->args.size() == 1 && !bigT(et) && (ek == K::S || ek == K::T || ek == K::NM || ek == K::U || heldKind(ek))) {
			Em i = ex(m->args[0]);
			if (i.k != K::I || i.big) unsup("pop index", m->line, m->col);
			return Em{"ys::dr(ys::list_pop_at(" + recv.c + ", " + i.c + ", " + where + "))", ek, false, et}; // a copy, as pop() returns
		}
		if (mn == "is_empty" && m->args.empty()) return Em{"(" + recv.c + ").empty()", K::B};
		if ((mn == "first" || mn == "last") && m->args.empty() && ek == K::U && !bigT(et) && m->sty && cppT(m->sty) == cppT(et)) { gUsesMeth = true; return Em{"ys::dr(ys::sm::l_end_o(" + recv.c + ", " + (mn == "last" ? "true" : "false") + ", " + where + "))", ek, false, et}; } // a list of a union: the element's value (an object is the same handle)
		if (lvalue && mn == "pop" && m->args.empty()) return Em{"ys::dr(ys::list_pop(" + recv.c + ", " + where + "))", ek, false, et}; // the VM returns a copy
		if (mn == "sorted" && m->args.empty() && ek == K::S) return Em{"ys::list_sorted_str(" + recv.c + ")", K::G, false, recv.ty};
		bool variadicVar = false; // `cells.to_list()` of the function's own `*cells`: the tuple is the callee's, its element cells are not held elsewhere (as `list(songs)`, 8L)
		if (mn == "to_list" && m->args.empty() && m->object->type == ExprType::VAR && cur && cur->f) for (auto &p : cur->f->params) if (p.isVariadic && p.name == static_cast<VarExpr *>(m->object)->name) variadicVar = true;
		if ((mn == "copy" || variadicVar) && m->args.empty()) return Em{"std::vector<" + std::string("ys::Cp<") + cppT(et) + ">>(" + recv.c + ")", K::G, false, recv.ty};
		if (mn == "reversed" && m->args.empty() && !mutating) return Em{"ys::list_reversed(" + recv.c + ")", K::G, false, recv.ty};
		if (ek == K::U && isClassUnion(et) && (mn == "any" || mn == "all" || mn == "none") && m->args.size() == 1 && m->args[0]->sty && m->args[0]->sty->k == TK::Func && m->args[0]->sty->args.size() == 1 && m->args[0]->sty->ret && m->args[0]->sty->ret->k == TK::Bool && cppT(m->args[0]->sty->args[0]) == cppT(et)) { // a test over the elements of a list of variants that hold objects: the function is called with each element in order
			Em f = ex(m->args[0]);
			if (f.k != K::FN || !(m->args[0]->type == ExprType::LAMBDA || m->args[0]->type == ExprType::VAR)) unsup("list method " + mn + " with this function", m->line, m->col);
			gUsesMeth = true;
			return Em{"ys::sm::l_" + mn + "_f(" + recv.c + ", " + f.c + ")", K::B};
		}
		const bool onceUse = m == printArg || forColls.count(m) > 0; // a temporary list read once (printed, looped over): nothing can see the shared element strings later
		if (lvalue && mn == "reverse" && m->args.empty() && (disc || onceUse) && !bigT(et)) // 8L: the cells swap places in the receiver; the value (the receiver itself) is only printed or dropped
			return disc ? Em{"(std::reverse(" + recv.c + ".begin(), " + recv.c + ".end()), 0)", K::N} : Em{"\001 std::reverse(" + recv.c + ".begin(), " + recv.c + ".end()); " + cppT(recv.ty ? recv.ty : m->sty) + "(" + recv.c + "); })", K::G, false, recv.ty ? recv.ty : m->sty};
		if (lvalue && mn == "compact" && m->args.empty() && (disc || onceUse)) { // the None elements leave the receiver; the others stay the cells they are
			gUsesMeth = true;
			return disc ? Em{"(ys::list_compact(" + recv.c + "), 0)", K::N} : Em{"\001 ys::list_compact(" + recv.c + "); " + cppT(recv.ty ? recv.ty : m->sty) + "(" + recv.c + "); })", K::G, false, recv.ty ? recv.ty : m->sty};
		}
		if (mutating && ek != K::T && ek != K::NM && !bigT(et) && !(ek == K::S && mn == "sort" && (lvalue || onceUse)) && !(onceUse && !lvalue)) unsup("list method " + mn + " on a list of lists or strings (the VM keeps the element objects)", m->line, m->col);
		std::string tpre; // an in-place method on a temporary (`d.keys().sort()`): it edits a local copy, the result is read back from the VM's list
		if (mutating && !lvalue) { std::string t = tmp(); tpre = "auto " + t + " = " + recv.c + "; "; recv.c = t; }
		bool freshRows = mn == "transpose" && m->args.empty() && (isList(ek) || ek == K::LX || (ek == K::G && et->args.size() == 1 && bigT(et->args[0]))); // new rows of immutable elements
		if (kindOf(m->sty) == K::G && !freshRows && !((disc || onceUse) && ek == K::S && mn == "sort") && !onceUse && !(strFrozen && ek == K::S && m->sty->args.size() == 1 && kindOf(m->sty->args[0]) == K::S) /* no string is changed in place anywhere: shared cells cannot be told from copies (D221) */ && !((ek == K::T || ek == K::NM || bigT(et)) && m->sty->args.size() == 1 && (bigT(et) ? bigT(m->sty->args[0]) : kindOf(m->sty->args[0]) == ek))) unsup("list method " + mn + " returning a list of lists or strings (element sharing not probed)", m->line, m->col);
		std::string list;
		if (noVmForm(recv.ty)) unsup("list method " + mn + " on a list of functions, bitsets or ordered maps", m->line, m->col);
		for (size_t i = 0; i < m->args.size(); i++) list += (i ? ", " : "") + vOf(ex(m->args[i]), m->line, m->col);
		if (ek == K::SE) unsup("list method " + mn + " on a list of sets", m->line, m->col); // (a set does not cross the bridge)
		std::string call = mcallText(m, mutating ? "" : "ys::cv(", recv.c, mutating ? "" : ")", list, where);
		if (m->sty && m->sty->k == TK::None) return Em{tpre.empty() ? "((void)" + call + ")" : "\001 " + tpre + "(void)" + call + "; })", K::N};
		if (!tpre.empty()) { Em r = fromV(call, m->sty, m->line, m->col); r.c = "\001 " + tpre + r.c + "; })"; return r; }
		return fromV(call, m->sty, m->line, m->col);
	}
	if (isList(recv.k) && lvalue && disc && m->method == "append" && m->args.size() == 1) {
		K ek = elemOf(recv.k);
		Sink sk{"ys::S_ELEM", "", m->line, m->col};
		std::string v = convE(m->args[0], ek, sk);
		return Em{"(" + recv.c + ".push_back(" + (ek == K::B ? "(ys::B8)(" + v + ")" : v) + "), 0)", K::N};
	}
	if (isList(recv.k) && lvalue && m->method == "resize" && m->args.size() == 1 && m->object->type == ExprType::VAR) { // LT1: the VM's checks in its order; the list must be typed (a `:=` list may be untyped)
		VarInfo *vi = find(static_cast<VarExpr *>(m->object)->name);
		if (!vi || (vi->locked && !vi->viaRef) || vi->boxed || vi->isAlias || vi->eref || bigT(m->object->sty)) unsup("resize of a list that may be untyped", m->line, m->col);
		Em n = ex(m->args[0]);
		if (n.k != K::I || n.big) unsup("resize with this size", m->line, m->col);
		K ek = elemOf(recv.k);
		std::string spec = std::string("list()[") + (ek == K::I ? "int()" : ek == K::F ? "float()" : "bool()") + "]";
		return Em{"(ys::list_resize(" + recv.c + ", " + n.c + ", " + quote(spec) + ", " + std::to_string(m->line) + ", " + std::to_string(m->col) + "), 0)", K::N};
	}
	if (isList(recv.k) && lvalue && disc && m->method == "clear" && m->args.empty()) return Em{"(" + recv.c + ".clear(), 0)", K::N};
	if (isList(recv.k) && m->method == "is_empty" && m->args.empty()) return Em{"(" + recv.c + ").empty()", K::B};
	if (isList(recv.k) && lvalue && m->method == "pop" && m->args.empty() && kindOf(m->sty) == elemOf(recv.k)) {
		K ek = elemOf(recv.k);
		std::string c = "ys::list_pop(" + recv.c + ", " + where + ")";
		return Em{ek == K::B ? "(bool)" + c : c, ek};
	}
	if (recv.k == K::S || recv.k == K::LI || recv.k == K::LF) { Em nr; if ((recv.k == K::S ? strMethodNative(m, recv, lvalue, disc, nr) : listMethodNative(m, recv, lvalue, disc, nr))) return nr; } // N8
	std::string list;
	if ((recv.k == K::LI || recv.k == K::LB) && m->res && !m->res->sig.empty() && m->res->sig[0] == '!') for (auto *a : m->args) if (a->sty && (a->sty->k == TK::Float || (a->sty->k == TK::List && a->sty->args.size() == 1 && a->sty->args[0]->k == TK::Float))) unsup("a float put into a list of ints through the VM (the VM raises a TypeError, the native list does not check)", m->line, m->col);
	for (size_t i = 0; i < m->args.size(); i++) list += (i ? ", " : "") + vOf(ex(m->args[i]), m->line, m->col);
	if (recv.k == K::S && lvalue && (strChange(m->object, m->args) & 1)) { // an argument can give the variable a new string: the method works on the one it had
		std::string bind, place, as;
		if (!(pinsOn(), strPins) || !holdPlace(m->object, bind, place)) unsup("a string method whose arguments can give the variable a new string", m->line, m->col);
		for (size_t i = 0; i < m->args.size(); i++) {
			const std::string t = tmp();
			bind += "ys::V " + t + " = " + vOf(ex(m->args[i]), m->line, m->col) + "; ";
			as += (i ? ", " : "") + t;
		}
		const std::string held = "ys::mcall(" + place + ", " + quote(m->method) + ", {" + as + "}, " + where + ")";
		Em r = m->sty && m->sty->k == TK::None ? Em{"((void)" + held + ")", K::N} : fromV(held, m->sty, m->line, m->col);
		r.c = "\001 " + bind + r.c + "; })";
		return r;
	}
	if (noVmForm(recv.ty)) unsup("method " + m->method + " of this type", m->line, m->col);
	std::string call = mcallText(m, lvalue ? "" : std::string(cppOf(recv.k)) + "(", recv.c, lvalue ? "" : ")", list, where);
	if (m->sty && m->sty->k == TK::None) return Em{"((void)" + call + ")", K::N};
	return fromV(call, m->sty, m->line, m->col);
}

} // namespace ysemit

namespace ysemit {
// sorted / reversed / enumerate / zip of lists of int, float or str (list[str] holds cells: the VM's copy shares the strings, so does this one)
bool Emitter::builtinListFn(CallExpr *c, Em &out) {
	const std::string &n = c->name;
	auto natList = [&](Expr *x) { TypeP t = x->sty; if (!t || t->k != TK::List || t->args.size() != 1 || bigT(t->args[0])) return false; K k = kindOf(t); return (k == K::LI && t->args[0]->k == TK::Int) || (k == K::LF && t->args[0]->k == TK::Float) || (k == K::G && t->args[0]->k == TK::Str); };
	if (n == "sorted" || n == "reversed") {
		if (c->args.size() != 1 || !natList(c->args[0]) || kindOf(c->sty) != kindOf(c->args[0]->sty) || cppT(c->sty) != cppT(c->args[0]->sty)) return false;
		Em a = ex(c->args[0]);
		if (a.k != kindOf(c->args[0]->sty)) return false;
		gUsesMeth = true;
		if (a.k == K::G) out = Em{n == "sorted" ? "ys::list_sorted_str(" + a.c + ")" : "ys::list_reversed(" + a.c + ")", K::G, false, c->sty};
		else out = Em{n == "sorted" ? "ys::sm::l_sorted(" + a.c + ", false)" : "ys::sm::l_reversed(" + a.c + ")", a.k, false, c->sty};
		return true;
	}
	// the result is a list of tuples: its element type is the checker's
	if (kindOf(c->sty) != K::G || c->sty->args.size() != 1 || c->sty->args[0]->k != TK::Tuple || kindOf(c->sty->args[0]) != K::T) return false;
	const std::string R = cppT(c->sty), TT = cppT(c->sty->args[0]);
	if (n == "enumerate") {
		if (c->args.size() != 1 || !natList(c->args[0]) || c->sty->args[0]->args.size() != 2 || c->sty->args[0]->args[0]->k != TK::Int || c->sty->args[0]->args[1]->k != c->args[0]->sty->args[0]->k) return false;
		Em a = ex(c->args[0]);
		if (a.k != kindOf(c->args[0]->sty)) return false;
		gUsesMeth = true;
		out = Em{"ys::sm::l_enumerate<" + R + ", " + TT + ">(" + a.c + ")", K::G, false, c->sty};
		return true;
	}
	if (n == "zip") {
		if (c->args.size() < 2 || c->args.size() > 3 || c->sty->args[0]->args.size() != c->args.size()) return false;
		std::vector<Em> as;
		for (size_t i = 0; i < c->args.size(); i++) if (!natList(c->args[i]) || c->sty->args[0]->args[i]->k != c->args[i]->sty->args[0]->k) return false;
		std::string decls, names;
		bool impure = false;
		for (auto *x : c->args) if (!simpleObj(x)) impure = true;
		for (size_t i = 0; i < c->args.size(); i++) {
			TempObj owner(*this, c->args[i]);
			Em a = ex(c->args[i]);
			if (a.k != kindOf(c->args[i]->sty)) return false;
			std::string t = tmp();
			decls += owner.pre + "auto &&" + t + " = " + a.c + "; ";
			names += (i ? ", " : "") + t;
		}
		gUsesMeth = true;
		out = Em{"\001 " + decls + "ys::sm::l_zip<" + R + ", " + TT + ">(" + names + "); })", K::G, false, c->sty};
		(void)impure;
		return true;
	}
	return false;
}

bool Emitter::selfFreeFn(const FuncStmt *f, std::set<const FuncStmt *> &seen) {
	if (!f) return false;
	if (!seen.insert(f).second) return true;
	bool ok = true;
	std::function<void(Expr *)> ef;
	ef = [&](Expr *x) {
		if (!ok) return;
		if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == "self") ok = false;
		else if (x->type == ExprType::LAMBDA) visitStmts(static_cast<LambdaExpr *>(x)->body, [](Stmt *) {}, ef);
		else if (x->type == ExprType::METHOD_CALL && x->res) {
			auto *mc = static_cast<MethodCallExpr *>(x);
			bool viaObj = mc->object->type == ExprType::VAR && static_cast<VarExpr *>(mc->object)->name == "obj";
			if (x->res->kind == Resolved::SuperCall || (viaObj && x->res->kind == Resolved::StaticMethod)) {
				for (auto &c : classOrder)
					for (FuncStmt *g : c->methods)
						if (g->name == mc->method && !selfFreeFn(g, seen)) ok = false; // every method of that name: the run-time class decides
			}
		}
	};
	visitStmts(const_cast<FuncStmt *>(f)->body, [](Stmt *) {}, ef);
	return ok;
}

bool Emitter::selfFreeName(const std::string &method) {
	for (auto &c : classOrder)
		for (FuncStmt *g : c->methods)
			if (g->name == method) { std::set<const FuncStmt *> seen; if (!selfFreeFn(g, seen)) return false; }
	return true;
}


bool Emitter::memberNamed(const std::string &n) {
	bool hit = false;
	std::function<void(Expr *)> ef;
	ef = [&](Expr *x) {
		if (x->type == ExprType::GET && static_cast<GetExpr *>(x)->name == n) hit = true;
		else if (x->type == ExprType::LAMBDA) visitStmts(static_cast<LambdaExpr *>(x)->body, [](Stmt *) {}, ef);
	};
	for (auto &kv : fns) if (kv.first) visitStmts(kv.first->body, [](Stmt *) {}, ef);
	if (prog0) visitStmts(*prog0, [](Stmt *) {}, ef);
	return hit;
}

} // namespace ysemit
