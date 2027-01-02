// Emitter analysis passes: modules, scopes, purity, escape, ownership and ref analyses, class collection, function preparation.
// Part of the native backend emitter for `#mode=strict` files (see strict_emit_internal.hpp for the split).
#include "ylang/str_twins.hpp"
#include "strict_emit_internal.hpp"

namespace ysemit {

	// S23: the VM runs `ymm script words...`: `main(*args)` gets the script name and each word, `main(args)` ONE list of the words (the others take their defaults); a first parameter
	// that a list does not fit is a TypeError at the call, a later one without a default a MissingArgumentError (probed: build/tmp/p/m*.ymm)
std::string Emitter::vmTypeName(TypeP t, FuncStmt *f) {
		switch (t->k) {
		case TK::Int: return "int()";
		case TK::Float: return "float()";
		case TK::Bool: return "bool()";
		case TK::Str: return "string()";
		case TK::Dict: return "dict()";
		case TK::Tuple: return "tuple()";
		case TK::List: if (t->args.size() == 1) return "list()[" + vmTypeName(t->args[0], f) + "]"; break;
		default: break;
		}
		unsup("main with a parameter of type " + t->str(), f->line, f->col);
		return "";
	}

std::string Emitter::mainCall(FuncStmt *f, const std::string &script) {
		if (f->params.empty()) return "    " + FNC("main", 0) + "();\n";
		auto &p0 = f->params[0];
		std::string pre, args;
		auto line = std::to_string(f->line), col = std::to_string(f->col);
		if (p0.isKwargs) unsup("main with parameters", f->line, f->col);
		if (p0.isVariadic) {
			if (kindOf(p0.sty) != K::S || bigT(p0.sty)) unsup("main with parameters", f->line, f->col);
			args = "[] { auto w = ys::main_words(); w.insert(w.begin(), " + quote(script) + "); return ys::strvec(w); }()";
		} else {
			TypeP t = p0.sty;
			K pk = kindOf(t);
			if (bigT(t) || (pk == K::G && bigT(t->args[0]))) unsup("main with parameters", f->line, f->col);
			if (!(pk == K::LI || pk == K::LF || pk == K::LB || pk == K::G)) {
				return "    ys::raise(\"TypeError\", " + quote("Type mismatch for '" + p0.name + "': expected " + vmTypeName(t, f) + ", got list()") + ", " + line + ", " + col + ");\n";
			}
			if (pk == K::G && kindOf(t->args[0]) == K::S) args = "ys::strvec(ys::main_words())";
			else args = "(ys::has_words() ? (ys::raise(\"TypeError\", " + quote("Type mismatch for '" + p0.name + "': expected " + vmTypeName(t, f) + ", got list()[string()]") + ", " + line + ", " + col + "), " + cppK(pk, t) + "{}) : " + cppK(pk, t) + "{})";
		}
		pre = "    auto _m0 = " + args + ";\n";
		std::string call = FNC("main", 0) + "(_m0";
		for (size_t i = 1; i < f->params.size(); i++) {
			auto &p = f->params[i];
			if (p.mode == CopyMode::REF) unsup("main with parameters", f->line, f->col);
			if (p.isVariadic) { TypeP lt = variadicList(p); if (!lt) unsup("main with parameters", f->line, f->col); call += ", " + cppT(lt) + "{}"; continue; }
			if (p.isKwargs) { TypeP dt = kwargsDict(p); if (!dt) unsup("main with parameters", f->line, f->col); call += ", " + cppT(dt) + "{}"; continue; }
			if (!p.defaultValue) return pre + "    ys::raise(\"MissingArgumentError\", " + quote("Missing required argument '" + p.name + "'") + ", " + line + ", " + col + ");\n";
			visit(p.defaultValue, [&](Expr *x) {
				if ((x->type == ExprType::VAR && !(static_cast<VarExpr *>(x)->name == "None" && x->sty && x->sty->k == TK::None)) || x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL) unsup("main with a default value that is not a constant", f->line, f->col);
			});
			call += ", " + conv(ex(p.defaultValue), kindOf(p.sty), Sink{"ys::S_PARAM", p.name, f->line, f->col}, f->line, f->col, p.sty);
		}
		return pre + "    " + call + ");\n";
	}

void Emitter::loadModules(const std::vector<Stmt *> &prog, int line, int col) {
		std::vector<ImportStmt *> imps;
		auto sf = [&](Stmt *x) { if (x->type == StmtType::IMPORT) imps.push_back(static_cast<ImportStmt *>(x)); };
		auto ef = [](Expr *) {};
		for (Stmt *st : prog) {
			if (st->type == StmtType::IMPORT) sf(st);
			else if (st->type == StmtType::FUNC) visitStmts(static_cast<FuncStmt *>(st)->body, sf, ef);
			else if (st->type == StmtType::CLASS) {
				auto *c = static_cast<ClassStmt *>(st);
				for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody})
					for (Stmt *m : *body) if (m->type == StmtType::FUNC) visitStmts(static_cast<FuncStmt *>(m)->body, sf, ef);
			}
		}
		for (ImportStmt *im : imps) {
			const std::string &lib = im->libName;
			if (!(lib.size() > 4 && (lib.compare(lib.size() - 4, 4, ".ymm") == 0 || lib.find('/') != std::string::npos))) continue;
			if (modId.count(lib)) {
				if (modId[lib] < 0 && !cycHit && std::find(prog.begin(), prog.end(), static_cast<Stmt *>(im)) != prog.end()) { cycHit = true; cycLib = lib; cycLine = im->line; cycCol = im->col; }
				continue;
			}
			const StrictModuleSource *src = strictModuleSource(lib);
			if (!src && line == 0 && col == 0 && std::find(prog.begin(), prog.end(), static_cast<Stmt *>(im)) != prog.end()) // a top-level import of the file itself
				if (const StrictBadModule *bm = strictBadModule(lib)) {
					if (!badHit) { badHit = bm; badLib = lib; badLine = im->line; badCol = im->col; }
					continue;
				}
			if (!src || src->ambiguous) unsup("import of " + lib + " (module not available or named two files)", im->line, im->col);
			if (auto first = modFile.find(src->full); first != modFile.end() && modId[first->second] >= 0) { modId[lib] = modId[first->second]; continue; }
			modFile[src->full] = lib;
			modId[lib] = -1; // being loaded: a cycle stops here
			loadModules(src->program, im->line, im->col);
			ModInfo mi;
			mi.path = lib;
			mi.program = src->program;
			mi.privateNames = src->privateNames;
			mi.keyNames = src->keyNames;
			mi.keysOk = src->keysOk;
			mi.id = (int)mods.size();
			modId[lib] = mi.id;
			mods.push_back(mi);
		}
	}

std::string Emitter::fileImport(ImportStmt *im, bool scoped) {
		auto it = modId.find(im->libName);
		if (it == modId.end() || it->second < 0) unsup("import of " + im->libName, im->line, im->col);
		ModInfo &m = mods[it->second];
		std::set<std::string> names(im->symbols.begin(), im->symbols.end());
		bool star = names.count("*") > 0;
		for (Stmt *st : m.program) {
			if (st->type == StmtType::LET) {
				auto *l = static_cast<LetStmt *>(st);
				if ((star || names.count(l->name)) && !l->isConst && !splitVars.count(l)) unsup("import of the variable " + l->name + " (a copy taken at import time; only constants are native)", im->line, im->col);
				if (scoped && (star || names.count(l->name))) unsup("import of a variable inside a scope", im->line, im->col);
			} else if (st->type == StmtType::MULTI_LET) {
				auto *l = static_cast<MultiLetStmt *>(st);
				for (size_t i = 0; i < l->names.size(); i++)
					if (star || names.count(l->names[i])) unsup("import of a variable from a multiple let", im->line, im->col);
			}
		}
		return "ymod_" + std::to_string(m.id) + "();";
	}

	// the C++ value of a number literal of fixed-width type t (a suffix literal, or a plain literal that took the type)
std::string Emitter::fxLit(NumberExpr *n, TypeP t) {
		uint8_t k = fxK(t);
		std::string raw;
		for (char ch : n->raw) if (ch != '_') raw += ch;
		std::string T = fxCpp(k);
		if (fwIsFloat(k)) {
			double d = n->val;
			if (!n->isFloat && !raw.empty()) { // an int literal that took a float kind (`let x: float32 = 5`)
				errno = 0;
				char *end = nullptr;
				d = (double)strtoll(raw.c_str(), &end, 0);
				if (errno != 0 || (end && *end)) unsup("integer literal " + raw, n->line, n->col);
			}
			return "((" + T + ")(" + floatLit(d) + "))";
		}
		if (n->isFloat || raw.empty()) unsup("literal " + raw + " of type " + t->str(), n->line, n->col);
		bool neg = raw[0] == '-';
		errno = 0;
		char *end = nullptr;
		if (neg) {
			long long v = strtoll(raw.c_str(), &end, 0);
			if (errno != 0 || (end && *end)) unsup("integer literal " + raw, n->line, n->col);
			return "((" + T + ")" + intLit(v) + ")";
		}
		unsigned long long v = strtoull(raw.c_str(), &end, 0);
		if (errno != 0 || (end && *end)) unsup("integer literal " + raw, n->line, n->col);
		return "((" + T + ")" + std::to_string(v) + "ULL)";
	}

std::string Emitter::floatLit(double d) {
		if (std::isnan(d)) return "__builtin_nan(\"\")";
		if (std::isinf(d)) return d < 0 ? "(-__builtin_inf())" : "__builtin_inf()";
		char buf[64];
		for (int prec = 1; prec <= 17; prec++) { // the shortest decimal that reads back to the same bits (17 digits always do)
			snprintf(buf, sizeof buf, "%.*g", prec, d);
			if (strtod(buf, nullptr) == d) break;
		}
		std::string t = buf;
		if (!strpbrk(buf, ".eE")) t += ".0"; // a double literal always has `.` or an exponent
		return d < 0 || std::signbit(d) ? "(" + t + ")" : t;
	}

VarInfo *Emitter::find(const std::string &n) {
		for (size_t i = scopes.size(); i-- > 0;) {
			if (i >= hideLo && i < hideHi) continue;
			auto it = scopes[i].find(n);
			if (it != scopes[i].end()) return &it->second;
		}
		return nullptr;
	}

VarInfo &Emitter::declare(const std::string &n, K k, bool locked, int line, int col, TypeP ty) {
		if (scopes.back().count(n) && !redeclNames.count(n)) {
			// LT1: a plain scalar local declared again in its own (function or block) scope is a new variable of the VM (the new type may differ; the initialiser reads the old one)
			auto isPlain = [](K x) { return x == K::I || x == K::F || x == K::B || x == K::S; };
			const VarInfo &o = scopes.back()[n];
			if (scopes.size() == 1 || !(isPlain(o.k) || ((isList(o.k) || o.k == K::G || o.k == K::LX) && o.ty && !holdsObj(o.ty))) || !isPlain(k) || o.boxed || o.isAlias || o.viaRef || o.eref || o.global || o.dyn || o.typedBig || bigT(o.ty) || bigT(ty) || constNames.count(n) || boxedNames.count(n))
				unsup("a name declared twice in one scope: '" + n + "'", line, col);
		}
		VarInfo v;
		v.cpp = VN(n);
		if (find(n)) v.cpp += "_s" + std::to_string(++uniq); // a name that hides an outer one: its initialiser reads the OUTER one (S15 n02), C++ `T v_x = v_x * 2` would read itself
		v.k = k;
		v.ty = ty;
		v.boxed = isCellKind(k) && boxedNames.count(n);
		v.locked = locked;
		v.global = scopes.size() == 1;
		return scopes.back()[n] = v;
	}

	// ---------------------------------------------------------------------------------------------- AST walking
void Emitter::kids(Expr *e, const std::function<void(Expr *)> &f) { sw::kids(e, f); }

void Emitter::visitStmt(Stmt *s, const std::function<void(Stmt *)> &sf, const std::function<void(Expr *)> &ef) {
		if (!s) return;
		sf(s);
		auto E = [&](Expr *e) { visit(e, ef); };
		auto B = [&](const std::vector<Stmt *> &b) { visitStmts(b, sf, ef); };
		switch (s->type) {
		case StmtType::LET: E(static_cast<LetStmt *>(s)->value); break;
		case StmtType::MULTI_LET: for (auto *v : static_cast<MultiLetStmt *>(s)->values) E(v); break;
		case StmtType::ASSIGN: E(static_cast<AssignStmt *>(s)->target); E(static_cast<AssignStmt *>(s)->value); break;
		case StmtType::MULTI_ASSIGN:
			for (auto *v : static_cast<MultiAssignStmt *>(s)->targets) E(v);
			for (auto *v : static_cast<MultiAssignStmt *>(s)->values) E(v);
			break;
		case StmtType::RETURN: E(static_cast<ReturnStmt *>(s)->value); break;
		case StmtType::EXPR: E(static_cast<ExprStmt *>(s)->expr); break;
		case StmtType::ASSERT: E(static_cast<AssertStmt *>(s)->condition); E(static_cast<AssertStmt *>(s)->message); break;
		case StmtType::THROW: E(static_cast<ThrowStmt *>(s)->message); break;
		case StmtType::DELETE: E(static_cast<DeleteStmt *>(s)->target); break;
		case StmtType::SKIP: E(static_cast<SkipStmt *>(s)->count); break;
		case StmtType::IF: {
			auto *i = static_cast<IfStmt *>(s);
			E(i->condition);
			B(i->body);
			for (auto &el : i->elifs) { E(el.first); B(el.second); }
			B(i->elseBody);
			break;
		}
		case StmtType::WHILE: E(static_cast<WhileStmt *>(s)->condition); B(static_cast<WhileStmt *>(s)->body); break;
		case StmtType::SWITCH: {
			auto *w = static_cast<SwitchStmt *>(s);
			E(w->target);
			for (auto &c : w->cases) { E(c.value); B(c.body); }
			B(w->defaultBody);
			break;
		}
		case StmtType::DO_WHILE: E(static_cast<DoWhileStmt *>(s)->condition); B(static_cast<DoWhileStmt *>(s)->body); break;
		case StmtType::FOR: {
			auto *f = static_cast<ForStmt *>(s);
			B(f->inits); E(f->condition); B(f->steps); B(f->body);
			break;
		}
		case StmtType::FOR_EACH: {
			auto *f = static_cast<ForEachStmt *>(s);
			for (auto *c : f->collections) E(c);
			B(f->body);
			break;
		}
		case StmtType::TRY: {
			auto *t = static_cast<TryStmt *>(s);
			B(t->tryBlock);
			for (auto &c : t->catches) B(c.body);
			B(t->elseBlock); B(t->finallyBlock);
			break;
		}
		default: break;
		}
	}

	// an upper bound of |value| of an int-typed expression (HUGE_VAL: unknown); an operation whose bound stays below 2**62 cannot overflow
double Emitter::mag(Expr *e) {
		switch (e->type) {
		case ExprType::NUMBER: { auto *n = static_cast<NumberExpr *>(e); return std::fabs(n->val); }
		case ExprType::BOOL: return 1;
		case ExprType::VAR: { VarInfo *v = find(static_cast<VarExpr *>(e)->name); return v ? v->bound : HUGE_VAL; }
		case ExprType::CALL: {
			auto *c = static_cast<CallExpr *>(e);
			if (c->res && c->res->kind == Resolved::Builtin && c->res->name == "length") return 1099511627776.0;
			return HUGE_VAL;
		}
		case ExprType::BINARY: {
			auto *b = static_cast<BinExpr *>(e);
			if (!b->left || kindOf(b->sty) != K::I || kindOf(b->left->sty) == K::F || kindOf(b->right->sty) == K::F) return HUGE_VAL; // `//` of floats is an int of any size
			double l = mag(b->left), r = mag(b->right);
			switch (b->op) {
			case TokenType::PLUS: case TokenType::MINUS: return l + r;
			case TokenType::STAR: return l * r;
			case TokenType::FLOOR_DIV: return l;
			case TokenType::MOD: return r;
			default: return HUGE_VAL;
			}
		}
		case ExprType::TERNARY: { auto *t = static_cast<TernaryExpr *>(e); return std::max(mag(t->trueBranch), mag(t->falseBranch)); }
		default: return HUGE_VAL;
		}
	}

	// does evaluating e run user code, raise, or read a global (the order of two such operands matters)
	// LT8K: a method body that only reads: no assignment, no ++/--, no division / index / f-string (they can raise), calls only to user functions / methods that are
	// themselves like that (for a method: every method of that name in the program, an override included). Its calls cannot be seen in any order.
bool Emitter::readsOnly(FuncStmt *f, int depth) {
		if (!f || depth > 6) return false;
		bool ok = true;
		visitStmts(f->body, [&](Stmt *s) { if (s->type == StmtType::ASSIGN) ok = false; }, [&](Expr *x) {
			switch (x->type) {
			case ExprType::INC_DEC: case ExprType::INDEX: case ExprType::FSTRING: case ExprType::LAMBDA: ok = false; break;
			case ExprType::BINARY: {
				auto op = static_cast<BinExpr *>(x)->op;
				if (op == TokenType::SLASH || op == TokenType::FLOOR_DIV || op == TokenType::MOD || op == TokenType::BITWISE_SHL || op == TokenType::BITWISE_SHR || op == TokenType::POW) ok = false;
				if ((op == TokenType::PLUS || op == TokenType::MINUS || op == TokenType::STAR) && x->sty && x->sty->k == TK::Fixed) ok = false;
				break;
			}
			case ExprType::CALL: case ExprType::METHOD_CALL: {
				const Resolved *r = x->res;
				if (!r || !r->decl) { ok = false; break; }
				if (userFn(r)) { if (!readsOnly(const_cast<FuncStmt *>(r->decl), depth + 1)) ok = false; break; }
				if (r->kind != Resolved::Method) { ok = false; break; }
				for (auto &kv : fns) if (kv.second.cls && kv.first->name == r->decl->name && !readsOnly(const_cast<FuncStmt *>(kv.first), depth + 1)) ok = false;
				break;
			}
			default: break;
			}
		});
		return ok;
	}

// the same without the reads of globals: enough where neither operand calls anything (nobody writes a global between the two reads)
bool Emitter::otherCalls(Expr *e, bool pure) {
	bool r = false;
	visit(e, [&](Expr *y) { if ((y->type == ExprType::CALL && !verCalc.count(y) && !(pure && y->res && y->res->kind == Resolved::Builtin && y->sty && y->sty->k == TK::Int)) || y->type == ExprType::METHOD_CALL) r = true; });
	return r;
}
bool Emitter::raises(Expr *e) { globalReads = false; const bool r = effectful(e); globalReads = true; return r; }
static const std::set<std::string> &readOnlyMethods();
bool Emitter::orderSeen(const std::vector<Expr *> &xs) {
	if (std::count_if(xs.begin(), xs.end(), [&](Expr *x) { return x && raises(x); }) > 1) return true;
	for (Expr *w : xs) for (Expr *r : xs) if (w != r && turnSeen(r, w)) return true;
	return false;
}
// the arguments that the call x gives by reference: `f(@a)`, and `f(a)` for a parameter `@x`
void Emitter::eachRefArg(Expr *x, const std::function<void(Expr *)> &fn) {
	if (x->type != ExprType::CALL && x->type != ExprType::METHOD_CALL) return;
	const auto &as = x->type == ExprType::CALL ? static_cast<CallExpr *>(x)->args : static_cast<MethodCallExpr *>(x)->args;
	const FuncStmt *d = x->res && fns.count(x->res->decl) ? x->res->decl : nullptr;
	for (size_t i = 0; i < as.size(); i++) {
		const bool marked = x->type == ExprType::CALL && i < static_cast<CallExpr *>(x)->modes.size() && static_cast<CallExpr *>(x)->modes[i] == CopyMode::REF;
		if (marked || (d && i < d->params.size() && d->params[i].mode == CopyMode::REF)) fn(as[i]);
	}
}
// `f(o.n, o.bump())`, `f($a, cut(@a))`, `(k, next(@k))`: only one of the two acts, but the other reads what it changes. (A reader that is a plain list, dict or object sees the
// change in both orders: it is named here too, the call then keeps it as a place.)
bool Emitter::turnSeen(Expr *reader, Expr *writer) {
	if (!reader || !writer) return false;
	std::set<std::string> touched, parts, types; // variables and fields the writer names with `@`, steps with `++` or changes by a built-in method; the types of what such a method changes
	auto touch = [&](Expr *p) {
		try { if (p->sty) types.insert(cppT(p->sty)); } catch (...) {}
		for (; p; p = p->type == ExprType::GET ? static_cast<GetExpr *>(p)->object : p->type == ExprType::INDEX ? static_cast<IndexExpr *>(p)->base : nullptr) {
			if (p->type == ExprType::GET) parts.insert(static_cast<GetExpr *>(p)->name);
			else if (p->type == ExprType::VAR) touched.insert(static_cast<VarExpr *>(p)->name);
		}
	};
	visit(writer, [&](Expr *x) {
		eachRefArg(x, touch);
		if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF) touch(static_cast<OwnershipExpr *>(x)->expr);
		else if (x->type == ExprType::INC_DEC) touch(static_cast<IncDecExpr *>(x)->expr);
		else if (x->type == ExprType::METHOD_CALL && x->res && x->res->kind == Resolved::BuiltinMethod && !readOnlyMethods().count(static_cast<MethodCallExpr *>(x)->method)) touch(static_cast<MethodCallExpr *>(x)->object);
	});
	const Eff e = effOf({writer});
	if (!e.all && touched.empty() && e.names.empty() && e.fields.empty() && e.refT.empty() && e.t.empty() && e.ip.empty()) return false;
	auto typed = [&](Expr *x) { // a value of this type is changed somewhere
		try { const std::string t = x->sty ? cppT(x->sty) : std::string(); return t.empty() || types.count(t) || e.ip.count(t) || e.refT.count(t); } catch (...) { return true; }
	};
	bool r = false;
	visit(reader, [&](Expr *x) {
		if (r) return;
		if (x->type == ExprType::VAR) {
			const std::string &n = static_cast<VarExpr *>(x)->name;
			VarInfo *v = find(n);
			if (touched.count(n)) r = true;
			else if (v && (v->global || v->boxed || v->capBoxed || v->isAlias || v->viaRef)) r = e.all || e.names.count(n) || typed(x);
		} else if (x->type == ExprType::GET) {
			if (x->res && x->res->kind == Resolved::EnumMember) return;
			r = e.all || e.fields.count(static_cast<GetExpr *>(x)->name) || parts.count(static_cast<GetExpr *>(x)->name) || typed(x);
		} else if (x->type == ExprType::INDEX) r = e.all || typed(static_cast<IndexExpr *>(x)->base);
		else if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode != CopyMode::REF && x->sty && kindOf(x->sty) != K::I && kindOf(x->sty) != K::F && kindOf(x->sty) != K::B) r = e.all || !e.fields.empty() || !e.ip.empty() || typed(x); // a copy reads all that it holds
	});
	return r;
}
bool Emitter::effectful(Expr *e) {
		bool r = false;
		visit(e, [&](Expr *x) {
			switch (x->type) {
			case ExprType::INDEX: {
				auto *ix = static_cast<IndexExpr *>(x);
				if (const K bk = ix->base->sty ? kindOf(ix->base->sty) : K::X; (bk == K::TO || bk == K::T || bk == K::TR) && ix->index->type == ExprType::NUMBER) break; // 8J: a literal index of a tuple (the emitter has bounded it)
				if (verFast.count(x)) break; // D226: an access of the unchecked copy of a versioned loop: inside the list, raises nothing
				r = true;
				break;
			}
			case ExprType::CALL: if (!verCalc.count(x) && !plainNumFn(static_cast<CallExpr *>(x))) r = true; break; // (the exact copy of a helper raises nothing)
			case ExprType::METHOD_CALL: case ExprType::INC_DEC: case ExprType::FSTRING: r = true; break;
			case ExprType::BINARY: {
				auto op = static_cast<BinExpr *>(x)->op;
				if (verCalc.count(x)) break; // D236: an int operation proven to stay inside its type
				if (proofsOn && x->sty && x->sty->k == TK::Int && (((op == TokenType::BITWISE_SHL || op == TokenType::BITWISE_SHR) && factSafe(x)) || ((op == TokenType::FLOOR_DIV || op == TokenType::MOD) && factNonneg(x)))) break; // proven: a count of 0..62, a positive divisor
				if (op == TokenType::SLASH || op == TokenType::FLOOR_DIV || op == TokenType::MOD || op == TokenType::BITWISE_SHL || op == TokenType::BITWISE_SHR || op == TokenType::POW) r = true;
				if ((op == TokenType::PLUS || op == TokenType::MINUS || op == TokenType::STAR) && x->sty && x->sty->k == TK::Fixed) r = true; // a fixed-width result that does not fit raises
				break;
			}
			case ExprType::VAR: {
				VarInfo *v = find(static_cast<VarExpr *>(x)->name);
				if (v && v->global && globalReads) r = true;
				break;
			}
			default: break;
			}
		});
		return r;
	}

void Emitter::computeTO(const std::vector<Stmt *> &program) {
		std::set<Expr *> bad;
		auto idxOf = [&](Expr *x) -> Expr * { return x && x->type == ExprType::INDEX ? x : nullptr; };
		auto forAll = [&](const std::function<void(Stmt *)> &sf, const std::function<void(Expr *)> &ef) {
			for (Stmt *st : program) {
				if (st->type == StmtType::FUNC) visitStmts(static_cast<FuncStmt *>(st)->body, sf, ef);
				else if (st->type == StmtType::CLASS) {
					auto *cs = static_cast<ClassStmt *>(st);
					for (auto *bd : {&cs->publicBody, &cs->privateBody, &cs->protectedBody})
						for (Stmt *mb : *bd) if (mb->type == StmtType::FUNC) visitStmts(static_cast<FuncStmt *>(mb)->body, sf, ef);
				}
			}
		};
		auto written = [&](Expr *x) { // every object on the way to the written place: `t[0].xs[1] = v` changes the object t[0]
			while (x) {
				bad.insert(x);
				x = x->type == ExprType::GET ? static_cast<GetExpr *>(x)->object : x->type == ExprType::INDEX ? static_cast<IndexExpr *>(x)->base : nullptr;
			}
		};
		forAll([&](Stmt *st) {
			if (st->type == StmtType::ASSIGN) written(static_cast<AssignStmt *>(st)->target);
			else if (st->type == StmtType::MULTI_ASSIGN) for (Expr *t : static_cast<MultiAssignStmt *>(st)->targets) written(t);
			else if (st->type == StmtType::DELETE) written(static_cast<DeleteStmt *>(st)->target);
			else if (st->type == StmtType::FOR_EACH) {
				auto *f = static_cast<ForEachStmt *>(st);
				for (size_t i = 0; i < f->isRef.size(); i++) if (f->isRef[i]) for (Expr *c : f->collections) written(c);
			}
		}, [&](Expr *x) {
			if (x->type == ExprType::INC_DEC) written(static_cast<IncDecExpr *>(x)->expr);
			else if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF) written(static_cast<OwnershipExpr *>(x)->expr);
			else if (x->type == ExprType::METHOD_CALL) {
				auto *m = static_cast<MethodCallExpr *>(x);
				if (m->object->type != ExprType::VAR && m->res && ((!m->res->sig.empty() && m->res->sig[0] == '!') || (m->object->sty && m->object->sty->k == TK::Str && strMutatingMethod(m->method)))) written(m->object);
			}
		});
		forAll([&](Stmt *) {}, [&](Expr *x) {
			if (x->type == ExprType::GET && !bad.count(x)) { if (Expr *i = idxOf(static_cast<GetExpr *>(x)->object)) toIdxOk.insert(i); }
			else if (x->type == ExprType::BINARY && (static_cast<BinExpr *>(x)->op == TokenType::IS || static_cast<BinExpr *>(x)->op == TokenType::IS_NOT)) {
				if (Expr *i = idxOf(static_cast<BinExpr *>(x)->left)) toIdxOk.insert(i);
				if (Expr *i = idxOf(static_cast<BinExpr *>(x)->right)) toIdxOk.insert(i);
			}
		});
	}

void Emitter::computeSO(const std::vector<Stmt *> &program) {
		std::set<Expr *> badIdx;
		auto forAll = [&](const std::function<void(Stmt *)> &sf, const std::function<void(Expr *)> &ef) {
			for (Stmt *st : program) {
				if (st->type == StmtType::FUNC) visitStmts(static_cast<FuncStmt *>(st)->body, sf, ef);
				else if (st->type == StmtType::CLASS) {
					auto *cs = static_cast<ClassStmt *>(st);
					for (auto *bd : {&cs->publicBody, &cs->privateBody, &cs->protectedBody})
						for (Stmt *mb : *bd) if (mb->type == StmtType::FUNC) visitStmts(static_cast<FuncStmt *>(mb)->body, sf, ef);
				}
			}
		};
		auto okE = [&](Expr *x) { if (x && x->sty && objKeyed(x->sty) && (x->type == ExprType::VAR || x->type == ExprType::SET || x->type == ExprType::DICT)) soOk.insert(x); };
		forAll([&](Stmt *st) {
			if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->value && (static_cast<LetStmt *>(st)->value->type == ExprType::SET || static_cast<LetStmt *>(st)->value->type == ExprType::DICT)) okE(static_cast<LetStmt *>(st)->value);
			else if (st->type == StmtType::ASSIGN) {
				auto *a = static_cast<AssignStmt *>(st);
				if (a->op == TokenType::ASSIGN && a->target->type == ExprType::INDEX) okE(static_cast<IndexExpr *>(a->target)->base);
			}
			else if (st->type == StmtType::FOR_EACH && static_cast<ForEachStmt *>(st)->collections.size() == 1) okE(static_cast<ForEachStmt *>(st)->collections[0]);
		}, [&](Expr *x) {
			if (x->type == ExprType::CALL) {
				auto *c = static_cast<CallExpr *>(x);
				if (!c->callee && (c->name == "length" || isPrintFn(c->name)) && c->res && c->res->kind == Resolved::Builtin) for (Expr *a : c->args) okE(a);
			} else if (x->type == ExprType::BINARY && (static_cast<BinExpr *>(x)->op == TokenType::IS_IN || static_cast<BinExpr *>(x)->op == TokenType::IS_NOT_IN)) okE(static_cast<BinExpr *>(x)->right);
			else if (x->type == ExprType::INDEX) okE(static_cast<IndexExpr *>(x)->base);
		});
	}

// D217: the body of `d` only reads the parameter `name`: every use is one of the read forms below, so no element of the container can be changed, stored or returned through it.
// Anything else (a call or method call on it, a loop variable that is used, a store, a literal / lambda / nested function that may hold it) keeps the answer false.
bool Emitter::tameParam(const FuncStmt *d, const std::string &name) { return tameBody(d->body, name); }
// the queries of one top-level tameBody call share a set: a body met again (a recursion, a method used twice) is taken as tame, and any body found not tame makes the whole answer false
static std::set<std::pair<const void *, std::string>> gTameSeen;
static int gTameDepth = 0;
bool Emitter::tameBody(const std::vector<Stmt *> &body, const std::string &name) {
	struct Depth { Depth() { gTameDepth++; } ~Depth() { if (--gTameDepth == 0) gTameSeen.clear(); } } depth;
	if (!gTameSeen.insert({&body, name}).second) return true;
	bool ok = true;
	std::set<Expr *> good;
	auto chain = [&](Expr *e) -> Expr * { while (e && (e->type == ExprType::INDEX || e->type == ExprType::GET)) e = e->type == ExprType::INDEX ? static_cast<IndexExpr *>(e)->base : static_cast<GetExpr *>(e)->object; return e; };
	auto isMe = [&](Expr *e) { return e && e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == name; };
	auto scalar = [](TypeP t) { return t && (t->k == TK::Int || t->k == TK::Float || t->k == TK::Bool); };
	auto valueT = [&](TypeP t) { return scalar(t) || (t && (t->k == TK::Str || t->k == TK::None)); }; // a read of one of these is a copy: it cannot reach the object again
	auto allow = [&](Expr *e) { Expr *r = chain(e); if (isMe(r)) good.insert(r); };
	// a method that the receiver `m->object` (rooted at the name) runs and that only reads `self`: the method and every override
	auto methodReads = [&](MethodCallExpr *m) {
		if (!m->res || m->res->kind != Resolved::Method || !m->res->decl || gMutCalls.count(m) || gConstOverrides.count(m) || !valueT(m->sty)) return false;
		for (auto &kv : classes) {
			bool below = false;
			for (const CInfo *b : kv.second.mro) below = below || b->name == m->res->owner;
			if (!below) continue;
			for (FuncStmt *f : kv.second.methods) if (f->name == m->method && !tameBody(f->body, "self")) return false;
		}
		return true;
	};
	// an argument that is the name (or a part of it): a value read is a copy; an object goes to a function whose parameter the body only reads
	auto argOk = [&](Expr *call, size_t i, Expr *a) {
		if (a->type == ExprType::OWNERSHIP) return;
		if (a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON) return; // a named argument
		if (!isMe(chain(a))) return;
		if (valueT(a->sty)) { allow(a); return; }
		const Resolved *r = call->res;
		const FuncStmt *d = r && (r->kind == Resolved::UserFunction || r->kind == Resolved::Method || r->kind == Resolved::ImportedFunction || r->kind == Resolved::Constructor) ? r->decl : nullptr;
		if (!d) return;
		for (size_t k = 0; k <= i && k < d->params.size(); k++) if (d->params[k].isVariadic || d->params[k].isKwargs) return;
		if (i >= d->params.size() || d->params[i].mode != CopyMode::SHALLOW) return;
		if (tameBody(d->body, d->params[i].name)) allow(a);
	};
	visitStmts(body, [&](Stmt *st) {
		switch (st->type) {
		case StmtType::LET: case StmtType::ASSIGN: case StmtType::EXPR: case StmtType::IF: case StmtType::WHILE: case StmtType::FOR: case StmtType::BREAK: case StmtType::CONTINUE: case StmtType::TRY: case StmtType::THROW: break;
		case StmtType::RETURN: { Expr *v = static_cast<ReturnStmt *>(st)->value; if (v && valueT(v->sty) && v->type != ExprType::BINARY) allow(v); break; } // a returned string is a copy
		case StmtType::FOR_EACH: {
			auto *f = static_cast<ForEachStmt *>(st);
			if (f->collections.size() == 1 && isMe(f->collections[0]) && f->loopVars.size() == 1 && !f->isRef[0] && f->varStys.size() == 1 && (scalar(f->varStys[0]) || (f->varStys[0] && f->varStys[0]->k == TK::Str))) good.insert(f->collections[0]);
			else if (f->collections.size() == 1 && chain(f->collections[0]) != f->collections[0] && isMe(chain(f->collections[0])) && loopReads(f)) allow(f->collections[0]); // `for e in room.exits`: the inner loop only reads its variables
			break;
		}
		default: ok = false; break;
		}
		if (st->type == StmtType::ASSIGN) { Expr *t = static_cast<AssignStmt *>(st)->target; if (chain(t) && isMe(chain(t))) { ok = false; } }
	}, [&](Expr *x) {
		switch (x->type) {
		case ExprType::INDEX: case ExprType::GET: if (scalar(x->sty)) allow(x); break;
		case ExprType::CALL: {
			auto *c = static_cast<CallExpr *>(x);
			if (!c->callee && c->res && c->res->kind == Resolved::Builtin && (c->name == "length" || c->name == "len" || isPrintFn(c->name))) for (Expr *a : c->args) allow(a);
			else for (size_t i = 0; i < c->args.size(); i++) argOk(c, i, c->args[i]);
			break;
		}
		case ExprType::METHOD_CALL: {
			auto *m = static_cast<MethodCallExpr *>(x);
			static const std::set<std::string> reads = {"size", "is_empty", "contains", "startswith", "endswith", "find", "count", "isdigit", "isalpha", "isalnum", "isspace", "has_key"};
			if (isMe(chain(m->object))) {
				const bool user = m->res && m->res->decl;
				if (user ? methodReads(m) : (reads.count(m->method) && scalar(m->sty))) allow(m->object);
			}
			for (size_t i = 0; i < m->args.size(); i++) argOk(m, i, m->args[i]);
			break;
		}
		case ExprType::FSTRING:
			for (Expr *part : static_cast<FStringExpr *>(x)->parts) { Expr *o = part; if (o->type == ExprType::BINARY && static_cast<BinExpr *>(o)->op == TokenType::COLON) o = static_cast<BinExpr *>(o)->left; if (valueT(o->sty)) allow(o); }
			break;
		case ExprType::BINARY: {
			auto *b = static_cast<BinExpr *>(x);
			if (scalar(x->sty)) { allow(b->left); allow(b->right); }
			else if (b->op != TokenType::AND && b->op != TokenType::OR && b->op != TokenType::COLON) { // `a.name + "x"`: a new string
				if (b->left->sty && b->left->sty->k == TK::Str) allow(b->left);
				if (b->right->sty && b->right->sty->k == TK::Str) allow(b->right);
			}
			break;
		}
		case ExprType::INC_DEC: if (isMe(chain(static_cast<IncDecExpr *>(x)->expr))) ok = false; break; // `p.n++` writes through p
		case ExprType::VAR: case ExprType::NUMBER: case ExprType::BOOL: case ExprType::STRING: case ExprType::TERNARY: case ExprType::LIST: case ExprType::RANGE: case ExprType::SLICE: case ExprType::COMPREHENSION: break;
		default: ok = false; break; // dict / set / tuple / lambda literals are not walked by kids(): a use inside could be hidden
		}
	});
	if (!ok) return false;
	visitStmts(body, [](Stmt *) {}, [&](Expr *x) { if (isMe(x) && !good.count(x)) { ok = false; } });
	return ok;
}

// a constructor's `let self.f = name`
bool Emitter::fieldFromParam(const FuncStmt *d, const std::string &name) {
	bool yes = false;
	if (d->name == "__construct__")
		visitStmts(d->body, [&](Stmt *st) {
			if (st->type != StmtType::LET) return;
			auto *l = static_cast<LetStmt *>(st);
			if (l->name.compare(0, 5, "self.") == 0 && l->value && l->value->type == ExprType::VAR && static_cast<VarExpr *>(l->value)->name == name) yes = true;
		}, [](Expr *) {});
	return yes;
}

// a loop that changes nothing through its variables: each one is a plain value, `const` (its uses are const sources themselves) or only read
bool Emitter::loopReads(const ForEachStmt *f) {
	for (size_t i = 0; i < f->loopVars.size(); i++) {
		if (i < f->isConst.size() && f->isConst[i]) { // a const variable is not written, but a call on it can reach an override that writes: ConstError on the VM
			bool over = false;
			visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) { if (x->type != ExprType::METHOD_CALL || !gConstOverrides.count(x)) return;
				Expr *r = static_cast<MethodCallExpr *>(x)->object;
				while (r && (r->type == ExprType::INDEX || r->type == ExprType::GET)) r = r->type == ExprType::INDEX ? static_cast<IndexExpr *>(r)->base : static_cast<GetExpr *>(r)->object;
				if (r && r->type == ExprType::VAR && static_cast<VarExpr *>(r)->name == f->loopVars[i]) over = true; // (a call on a name the body binds anew is that loop's business)
			});
			if (over) return false;
			continue;
		}
		TypeP t = i < f->varStys.size() ? f->varStys[i] : nullptr;
		if (i < f->isRef.size() && f->isRef[i]) return false;
		if (t && (t->k == TK::Int || t->k == TK::Float || t->k == TK::Bool)) continue;
		if (!tameBody(f->body, f->loopVars[i])) return false;
	}
	return true;
}

// D217: a whole const container (not a module's member or a class name)
bool Emitter::srcCont(Expr *x) {
	if (!x || !x->sty || !gConstSrc.count(x) || !(x->type == ExprType::VAR || x->type == ExprType::INDEX || x->type == ExprType::GET)) return false;
	if (x->type == ExprType::GET && (!static_cast<GetExpr *>(x)->object->sty || static_cast<GetExpr *>(x)->object->sty->k == TK::Module)) return false;
	return (x->sty->k == TK::List || x->sty->k == TK::Dict) && cellType(x->sty);
}

// D217: how the argument `x` of `call` (position i, or `%name = x`) is passed: 0 as it is, 1 the callee can change, store or return an element: it gets a marked copy, 2 not coverable
int Emitter::argMarks(Expr *x, Expr *call, size_t i) {
	std::string nm;
	if (x && x->type == ExprType::BINARY && static_cast<BinExpr *>(x)->op == TokenType::COLON) {
		Expr *n = static_cast<BinExpr *>(x)->left;
		if (n->type == ExprType::STRING) nm = static_cast<StringExpr *>(n)->val;
		x = static_cast<BinExpr *>(x)->right;
	}
	if (!x || !x->sty || !gConstSrc.count(x) || !(x->type == ExprType::VAR || x->type == ExprType::INDEX || x->type == ExprType::GET)) return 0;
	const bool obj = x->sty->k == TK::Class && classOfType(x->sty) && kindOf(x->sty) == K::O, cont = srcCont(x); // a user class (a FileStream is not marked by the VM)
	if ((!obj && !cont) || (obj && gValCls.count(classOfType(x->sty)->name))) return 0;
	const FuncStmt *d = call->res ? call->res->decl : nullptr;
	if (call->res && (call->res->kind == Resolved::FunctionValue || call->res->kind == Resolved::BoundMethod || call->res->kind == Resolved::UnboundMethod) && cont && !flatNoMark(x->sty)) return 2; // a call through a function value: the callee is unknown (an object given to one is marked by callValue)
	if (!d || call->res->kind == Resolved::Builtin) return 0;
	if (!nm.empty()) { for (i = 0; i < d->params.size() && d->params[i].name != nm; i++) {} }
	for (size_t k = 0; k <= i && k < d->params.size(); k++) if (d->params[k].isVariadic || d->params[k].isKwargs) return 2;
	if (i >= d->params.size()) return 0;
	const ParamSpec &p = d->params[i];
	if (p.mode != CopyMode::SHALLOW) return 0; // `@` / `$` are other rules
	if (p.isConst) { // a const parameter marks what it gets by itself, except for `let self.f = p`: the field shows the marks the caller's elements had
		if (!cont || !fieldFromParam(d, p.name)) return 0;
		return taggedCont(x->sty) ? 1 : flatNoMark(x->sty) ? 0 : 2;
	}
	if (tameParam(d, p.name)) return 0;
	if (cont && !taggedCont(x->sty)) return flatNoMark(x->sty) ? 0 : 2;
	return 1;
}

// D217: a list / dict of flat strings (native `std::string` elements) has no cell to carry a mark. That only shows when the program changes a string in place through an index
// (`xs[i].upper()`, also through a parameter): a program without such a call cannot tell
bool Emitter::flatNoMark(TypeP t) {
	if (t && !t->args.empty() && (t->k == TK::List || t->k == TK::Dict)) if (const SType *c = classOfType(t->args.back()); c && gValCls.count(c->name)) return true; // objects held in place: nothing writes to them
	if (!t || taggedCont(t) || idxStrMut || idxStrMutTypes.count(t->str())) return false; // only a string changed in place through an index of this very type can show
	return (t->k == TK::List && t->args.size() == 1 && t->args[0]->k == TK::Str) || (t->k == TK::Dict && t->args.size() == 2 && t->args[1]->k == TK::Str);
}

bool Emitter::fieldNeverMutated(const std::string &cls, const std::string &name) {
	const std::string key = cls + "." + name;
	auto it = fieldRO.find(key);
	if (it != fieldRO.end()) return it->second;
	std::set<const Expr *> safe, tgt;
	std::vector<const std::vector<Stmt *> *> bodies = {progPtr};
	for (auto &kv : classes) for (FuncStmt *m : kv.second.methods) bodies.push_back(&m->body);
	// a lambda body is not reached by the walker: every body found is scanned in turn
	for (size_t bi = 0; bi < bodies.size(); bi++) {
		visitStmts(*bodies[bi], [&](Stmt *st) {
			if (st->type == StmtType::ASSIGN) { auto *a = static_cast<AssignStmt *>(st); if (a->target->type == ExprType::GET) safe.insert(a->target); else tgt.insert(a->target); }
			else if (st->type == StmtType::MULTI_ASSIGN) for (Expr *t : static_cast<MultiAssignStmt *>(st)->targets) { if (t->type == ExprType::GET) safe.insert(t); else tgt.insert(t); }
			else if (st->type == StmtType::FOR_EACH) { auto *f = static_cast<ForEachStmt *>(st); bool ref = false; for (bool r : f->isRef) ref = ref || r; if (!ref) for (Expr *c : f->collections) safe.insert(c); }
			else if (st->type == StmtType::LET) { auto *l = static_cast<LetStmt *>(st); if (l->value && l->value->type == ExprType::GET) safe.insert(l->value); }
		}, [&](Expr *e) {
			if (e->type == ExprType::LAMBDA) bodies.push_back(&static_cast<LambdaExpr *>(e)->body);
			if (e->type == ExprType::INC_DEC) tgt.insert(static_cast<IncDecExpr *>(e)->expr);
			if (e->type == ExprType::INDEX && !tgt.count(e)) safe.insert(static_cast<IndexExpr *>(e)->base);
			else if (e->type == ExprType::METHOD_CALL && readOnlyMethods().count(static_cast<MethodCallExpr *>(e)->method)) safe.insert(static_cast<MethodCallExpr *>(e)->object);
			else if (e->type == ExprType::CALL && !static_cast<CallExpr *>(e)->callee && (static_cast<CallExpr *>(e)->name == "length" || static_cast<CallExpr *>(e)->name == "string" || isPrintFn(static_cast<CallExpr *>(e)->name))) for (Expr *a : static_cast<CallExpr *>(e)->args) safe.insert(a);
			else if (e->type == ExprType::FSTRING) for (Expr *p : static_cast<FStringExpr *>(e)->parts) safe.insert(p);
			else if (e->type == ExprType::BINARY) { safe.insert(static_cast<BinExpr *>(e)->left); safe.insert(static_cast<BinExpr *>(e)->right); }
			else if (e->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(e)->mode != CopyMode::REF) safe.insert(static_cast<OwnershipExpr *>(e)->expr);
			else if (e->type == ExprType::LIST) for (Expr *x : static_cast<ListExpr *>(e)->elements) safe.insert(x); // (the list it builds holds the same list: shown by the type of the list, see the note in NATIVE-apps.md)
			else if (e->type == ExprType::COMPREHENSION) { auto *c = static_cast<CompExpr *>(e); safe.insert(c->valueExpr ? c->valueExpr : c->expression); }
			else if (e->type == ExprType::CALL || e->type == ExprType::METHOD_CALL) { // an argument that the callee only reads: a const parameter
				const Resolved *r = e->res;
				const FuncStmt *d = r && (r->kind == Resolved::UserFunction || r->kind == Resolved::Method || r->kind == Resolved::ImportedFunction) ? r->decl : nullptr;
				const auto &as = e->type == ExprType::CALL ? static_cast<CallExpr *>(e)->args : static_cast<MethodCallExpr *>(e)->args;
				if (d) for (size_t i = 0; i < as.size() && i < d->params.size(); i++) if (d->params[i].isConst && !d->params[i].isVariadic) safe.insert(as[i]);
			}
		});
	}
	bool ok = true;
	for (size_t bi = 0; bi < bodies.size(); bi++)
		visitStmts(*bodies[bi], [](Stmt *) {}, [&](Expr *e) {
			if (e->type == ExprType::GET && static_cast<GetExpr *>(e)->name == name && !safe.count(e)) {
				const SType *oc = classOfType(static_cast<GetExpr *>(e)->object->sty);
				if (!oc || classRelated(oc->name, cls)) ok = false;
			}
		});
	return fieldRO[key] = ok;
}

bool Emitter::taggedCont(TypeP t) {
	std::string s = cppK(kindOf(t), t);
	return s.find("<ys::Cp<") != std::string::npos || s.find("<ys::op<") != std::string::npos || s.find(", ys::Cp<") != std::string::npos || s.find(", ys::op<") != std::string::npos;
}

// D217: a const source container that is returned, bound by `let` or stored whole: the copy holds const views of the elements
std::string Emitter::ctagCont(Expr *x, const std::string &c) {
	if (!constTags) return c;
	if (!srcCont(x)) return x && x->sty && (x->sty->k == TK::List || x->sty->k == TK::Dict) && taggedCont(x->sty) && mayBeConst(x->sty) && (c.empty() || c[0] != '\001') ? ctagHeld(x, c) : c;
	if (!taggedCont(x->sty) && flatNoMark(x->sty)) return c;
	if (!taggedCont(x->sty)) unsup("a const list / dict whose elements cannot carry the const mark here (flat strings)", x->line, x->col); // (a statement expression is wrapped as it is: the pass that lowers it works on the text)
	markDone.insert(x);
	return "ys::ctag(" + c + ")";
}

void Emitter::computeNarrowConst(const std::vector<Stmt *> &program) {
	std::vector<const FuncStmt *> all;
	for (Stmt *st : program) if (st->type == StmtType::FUNC) all.push_back(static_cast<FuncStmt *>(st));
	for (auto &kv : classes) for (FuncStmt *m : kv.second.methods) all.push_back(m);
	for (const FuncStmt *f : all) {
		std::set<std::string> cn;
		for (auto &p : f->params) if (p.isConst) cn.insert(p.name);
		std::vector<const LetStmt *> narrows;
		visitStmts(f->body, [&](Stmt *st) {
			if (st->type == StmtType::LET) { auto *l = static_cast<LetStmt *>(st); if (l->isConst) cn.insert(l->name); if (l->asNarrow) narrows.push_back(l); }
			else if (st->type == StmtType::FOR_EACH) { auto *fe = static_cast<ForEachStmt *>(st); for (size_t i = 0; i < fe->loopVars.size(); i++) if (i < fe->isConst.size() && fe->isConst[i]) cn.insert(fe->loopVars[i]); }
		}, [](Expr *) {});
		for (const LetStmt *l : narrows) {
			if (l->isConst || !l->sty || l->sty->k != TK::Class || !classOfType(l->sty) || !l->value || l->value->type == ExprType::OWNERSHIP) continue;
			Expr *r = l->value;
			while (r && (r->type == ExprType::INDEX || r->type == ExprType::GET)) r = r->type == ExprType::INDEX ? static_cast<IndexExpr *>(r)->base : static_cast<GetExpr *>(r)->object;
			if (!r || r == l->value || r->type != ExprType::VAR || !cn.count(static_cast<VarExpr *>(r)->name)) continue; // (a const name itself is the checker's business)
			bool written = false;
			visitStmts(f->body, [&](Stmt *st) {
				if (st->type != StmtType::ASSIGN) return;
				Expr *t = static_cast<AssignStmt *>(st)->target;
				while (t && (t->type == ExprType::INDEX || t->type == ExprType::GET)) t = t->type == ExprType::INDEX ? static_cast<IndexExpr *>(t)->base : static_cast<GetExpr *>(t)->object;
				if (t && t != static_cast<AssignStmt *>(st)->target && t->type == ExprType::VAR && static_cast<VarExpr *>(t)->name == l->name) written = true;
			}, [&](Expr *e) {
				if (e->type == ExprType::METHOD_CALL && (gMutCalls.count(e) || gConstOverrideCls.count(e)) && static_cast<MethodCallExpr *>(e)->object->type == ExprType::VAR && static_cast<VarExpr *>(static_cast<MethodCallExpr *>(e)->object)->name == l->name) written = true;
			});
			if (written) { narrowConst.insert(l); constTags = true; }
		}
	}
}

void Emitter::computeConstTags(const std::vector<Stmt *> &program) {
	if (!gConstCaps.empty()) constTags = true; // a closure that holds a const object
	if (!gConstOverrides.empty()) constTags = true; // a call on a const receiver that a subclass overrides with a writer: the handles carry the bit
	std::function<bool(Expr *)> src = [&](Expr *x) {
		if (x && x->type == ExprType::TERNARY) return src(static_cast<TernaryExpr *>(x)->trueBranch) || src(static_cast<TernaryExpr *>(x)->falseBranch);
		if (x && x->type == ExprType::BINARY && (static_cast<BinExpr *>(x)->op == TokenType::AND || static_cast<BinExpr *>(x)->op == TokenType::OR)) return src(static_cast<BinExpr *>(x)->left) || src(static_cast<BinExpr *>(x)->right);
		return x && gConstSrc.count(x) > 0 && !(x->sty && x->sty->k == TK::Str);
	}; // a string that is returned or passed is a copy: nothing to mark
	std::function<bool(Expr *)> srcS = [&](Expr *x) {
		if (x && x->type == ExprType::TERNARY) return srcS(static_cast<TernaryExpr *>(x)->trueBranch) || srcS(static_cast<TernaryExpr *>(x)->falseBranch);
		if (x && x->type == ExprType::BINARY && (static_cast<BinExpr *>(x)->op == TokenType::AND || static_cast<BinExpr *>(x)->op == TokenType::OR)) return srcS(static_cast<BinExpr *>(x)->left) || srcS(static_cast<BinExpr *>(x)->right);
		return x && gConstSrc.count(x) > 0;
	}; // a string element stored in a list / dict shares its cell
	{ // D217: does any function change a string in place through an index?
		std::function<void(const std::vector<Stmt *> &)> scanM = [&](const std::vector<Stmt *> &body) {
			visitStmts(body, [&](Stmt *st) { if (st->type == StmtType::FUNC) scanM(static_cast<FuncStmt *>(st)->body); }, [&](Expr *x) { // the walker does not enter lambda bodies and nested functions by itself
				if (x->type == ExprType::LAMBDA) scanM(static_cast<LambdaExpr *>(x)->body);
				if (x->type != ExprType::METHOD_CALL) return;
				auto *m = static_cast<MethodCallExpr *>(x);
				if (m->object->type == ExprType::INDEX && m->object->sty && m->object->sty->k == TK::Str && m->sty && m->sty->k == TK::Str && !copyAsked(m)) {
					Expr *b = static_cast<IndexExpr *>(m->object)->base;
					if (b->sty) idxStrMutTypes.insert(b->sty->str()); else idxStrMut = true;
				}
			});
		};
		{ std::vector<Stmt *> top; for (Stmt *st : program) if (st->type != StmtType::FUNC && st->type != StmtType::CLASS) top.push_back(st); scanM(top); }
		for (Stmt *st : program) {
			if (st->type == StmtType::FUNC) scanM(static_cast<FuncStmt *>(st)->body);
			else if (st->type == StmtType::CLASS) { auto *cs = static_cast<ClassStmt *>(st); for (auto *bd : {&cs->publicBody, &cs->privateBody, &cs->protectedBody}) for (Stmt *mb : *bd) if (mb->type == StmtType::FUNC) scanM(static_cast<FuncStmt *>(mb)->body); }
		}
	}
	// a string element of a flat const container stored where the VM shares the string (and the program changes strings in place through an index): no cell to mark
	auto flatStr = [&](Expr *x) {
		if (!idxStrMut && idxStrMutTypes.empty()) return;
		if (gConstStrVar.count(x)) unsup("a const string stored in a collection of a program that changes strings through an index (the VM keeps the element const)", x->line, x->col);
		if (!srcS(x) || !x->sty || x->sty->k != TK::Str) return;
		if (x->type == ExprType::INDEX) { Expr *b = static_cast<IndexExpr *>(x)->base; if (b->sty && !taggedCont(b->sty)) unsup("a string element of a const list / dict of flat strings stored in a collection (the VM keeps it const)", x->line, x->col); }
	};
	std::set<std::string> writerNames; // (the methods the checker does not see write: `let me := self` and a write through me)
	bool writersDone = false;
	auto writerOf = [&](const std::string &n) { if (!writersDone) { writerNames = selfWriterNames(); writersDone = true; } return writerNames.count(n) > 0; };
	auto scanE = [&](Expr *e) {
		if (e->type == ExprType::LIST) for (auto *el : static_cast<ListExpr *>(e)->elements) flatStr(el);
		if (e->type == ExprType::DICT) for (auto &kv : static_cast<DictExpr *>(e)->items) flatStr(kv.second);
		if (e->type == ExprType::METHOD_CALL) { auto *m = static_cast<MethodCallExpr *>(e); if (putsInto(m) && !m->args.empty()) flatStr(m->args.back()); }
		if (e->type == ExprType::CALL || e->type == ExprType::METHOD_CALL) { // D217: a const source given to a parameter that can change, store or return its elements
			const std::vector<Expr *> &as = e->type == ExprType::CALL ? static_cast<CallExpr *>(e)->args : static_cast<MethodCallExpr *>(e)->args;
			for (size_t i = 0; i < as.size(); i++) {
				int m = argMarks(as[i], e, i);
				if (e->res && e->res->kind == Resolved::FunctionValue && as[i]->sty && gConstSrc.count(as[i]) && (classOfType(as[i]->sty) || isClassUnion(as[i]->sty))) constTags = true;
				{ // a const object in a variable given to a `@` parameter: the callee writes through the caller's handle, which has to carry the bit
					Expr *a = as[i];
					if (a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON) a = static_cast<BinExpr *>(a)->right;
					if (a->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(a)->mode == CopyMode::REF) a = static_cast<OwnershipExpr *>(a)->expr;
					if (a->sty && a->sty->k == TK::Class && gConstMay.count(a) && !(e->res && e->res->kind == Resolved::Builtin)) constTags = true;
				}
				if (m == 2) unsup("a const list / dict of lists, strings or objects given to a variadic parameter or one of flat strings that the callee can change", as[i]->line, as[i]->col);
				if (m == 1) { constTags = true; Expr *a = as[i]; if (a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON) a = static_cast<BinExpr *>(a)->right; markWant.insert(a); }
			}
		}
		if (e->type == ExprType::INDEX && e->sty && e->sty->k == TK::Class && static_cast<IndexExpr *>(e)->base->sty && static_cast<IndexExpr *>(e)->base->sty->k == TK::Tuple && kindOf(static_cast<IndexExpr *>(e)->base->sty) == K::TO && !toIdxOk.count(e)) constTags = true; // an object out of a tuple is a const view (the VM's tuple makes it const)
		if (e->type == ExprType::GET && e->res && e->res->kind == Resolved::BoundMethod && gConstSrc.count(static_cast<GetExpr *>(e)->object) && (gMutCalls.count(e) || gConstOverrideCls.count(e) || writerOf(static_cast<GetExpr *>(e)->name))) constTags = true; // `let f := e.up` of a const e
		if (constTags) return;
		if (e->type == ExprType::LIST) for (auto *el : static_cast<ListExpr *>(e)->elements) if (srcS(el)) constTags = true;
		if (e->type == ExprType::DICT) for (auto &kv : static_cast<DictExpr *>(e)->items) if (srcS(kv.second)) constTags = true;
		if (e->type == ExprType::COMPREHENSION) { auto *c = static_cast<CompExpr *>(e); if (src(c->valueExpr ? c->valueExpr : c->expression)) constTags = true; }
		if (e->type == ExprType::TERNARY && (src(static_cast<TernaryExpr *>(e)->trueBranch) || src(static_cast<TernaryExpr *>(e)->falseBranch)) && e->sty && e->sty->k == TK::Class) constTags = true;
		if (e->type == ExprType::METHOD_CALL) {
			auto *m = static_cast<MethodCallExpr *>(e);
			if (putsInto(m) && !m->args.empty() && srcS(m->args.back())) constTags = true;
		}
	};
	auto wholeCont = [&](Expr *v) { // D217: a const source container, whole, that is returned, bound or assigned: its copy gets marked elements
		if (srcCont(v) && taggedCont(v->sty)) { constTags = true; markWant.insert(v); }
	};
	auto scanS = [&](Stmt *st) {
		if (st->type == StmtType::FOR_EACH) { // the loop variable is a copy of an element: a container element of a const container shares inner cells the VM marks
			auto *f = static_cast<ForEachStmt *>(st);
			for (Expr *c : f->collections) if (src(c) && c->sty && ((c->sty->k == TK::List && c->sty->args.size() == 1 && (c->sty->args[0]->k == TK::List || c->sty->args[0]->k == TK::Dict) && cellType(c->sty->args[0])) || (c->sty->k == TK::Dict && c->sty->args.size() == 2 && (c->sty->args[1]->k == TK::List || c->sty->args[1]->k == TK::Dict) && cellType(c->sty->args[1]))) && !flatNoMark(c->sty->k == TK::List ? c->sty->args[0] : c->sty->args[1]) && !loopReads(f))
				unsup("a loop over a const container of lists whose elements hold lists, strings or objects (the VM marks the inner values of each element)", c->line, c->col);
		}
		if (st->type == StmtType::LET) wholeCont(static_cast<LetStmt *>(st)->value);
		else if (st->type == StmtType::RETURN) wholeCont(static_cast<ReturnStmt *>(st)->value);
		else if (st->type == StmtType::ASSIGN && static_cast<AssignStmt *>(st)->op == TokenType::ASSIGN) wholeCont(static_cast<AssignStmt *>(st)->value);
		if (constTags) return;
		if (st->type == StmtType::RETURN && src(static_cast<ReturnStmt *>(st)->value)) constTags = true;
		else if (st->type == StmtType::ASSIGN) {
			auto *a = static_cast<AssignStmt *>(st);
			if (a->op == TokenType::ASSIGN && a->target && a->target->type != ExprType::VAR && src(a->value)) constTags = true;
		} else if (st->type == StmtType::LET) {
			auto *l = static_cast<LetStmt *>(st);
			if (l->name.find('.') != std::string::npos && src(l->value)) constTags = true;
		}
	};
	std::function<void(const std::vector<Stmt *> &)> scanB = [&](const std::vector<Stmt *> &body) { // the walker does not enter lambda bodies and nested functions by itself
		visitStmts(body, [&](Stmt *st) { scanS(st); if (st->type == StmtType::FUNC) scanB(static_cast<FuncStmt *>(st)->body); }, [&](Expr *e) { scanE(e); if (e->type == ExprType::LAMBDA) scanB(static_cast<LambdaExpr *>(e)->body); });
	};
	for (Stmt *st : program) {
		if (st->type == StmtType::FUNC) scanB(static_cast<FuncStmt *>(st)->body);
		else if (st->type == StmtType::CLASS) {
			auto *cs = static_cast<ClassStmt *>(st);
			for (auto *bd : {&cs->publicBody, &cs->privateBody, &cs->protectedBody})
				for (Stmt *mb : *bd) if (mb->type == StmtType::FUNC) scanB(static_cast<FuncStmt *>(mb)->body);
		}
	}
}

bool Emitter::fieldSrc(Expr *v) {
	if (!v) return false;
	if (v->type == ExprType::TERNARY) return fieldSrc(static_cast<TernaryExpr *>(v)->trueBranch) || fieldSrc(static_cast<TernaryExpr *>(v)->falseBranch);
	if (v->type == ExprType::BINARY && (static_cast<BinExpr *>(v)->op == TokenType::AND || static_cast<BinExpr *>(v)->op == TokenType::OR)) return fieldSrc(static_cast<BinExpr *>(v)->left) || fieldSrc(static_cast<BinExpr *>(v)->right);
	if (v->type == ExprType::OWNERSHIP) return static_cast<OwnershipExpr *>(v)->mode == CopyMode::REF && fieldSrc(static_cast<OwnershipExpr *>(v)->expr);
	if (gConstSrc.count(v) || gConstShared.count(v) || gConstVar.count(v) || gConstMay.count(v)) return true;
	if (v->type == ExprType::CALL && !static_cast<CallExpr *>(v)->callee) return fieldHeldFns.count(static_cast<CallExpr *>(v)->name) > 0;
	if (v->type == ExprType::METHOD_CALL) return fieldHeldFns.count(static_cast<MethodCallExpr *>(v)->method) > 0;
	for (Expr *x = v; x && (x->type == ExprType::INDEX || x->type == ExprType::GET); x = x->type == ExprType::INDEX ? static_cast<IndexExpr *>(x)->base : static_cast<GetExpr *>(x)->object)
		if (x->type == ExprType::GET && fieldConst(static_cast<GetExpr *>(x)->object->sty, static_cast<GetExpr *>(x)->name)) return true;
	return false;
}

// A field may hold a const list, dict, set or text when some `x.f = v` stores a const source (a const name or parameter, a part of one, the result of a function that hands one back, a
// field that may hold one itself); the VM keeps the mark, so a later write through the field raises ConstError. Only fields that the program changes in place matter.
void Emitter::computeFieldConst(const std::vector<Stmt *> &program) {
	progPtr = &program; // (fieldNeverMutated reads the program)
	fieldHeldFns = sw::heldTextFns(program, true);
	auto holds = [](TypeP t) { return t && (t->k == TK::List || t->k == TK::Dict || t->k == TK::Set || t->k == TK::Str || (t->k == TK::Union && std::any_of(t->args.begin(), t->args.end(), [](TypeP a) { return a->k == TK::List || a->k == TK::Dict || a->k == TK::Set; }))); };
	std::vector<std::pair<GetExpr *, Expr *>> stores;
	std::set<std::string> through; // the fields that a write target goes through (`o.rows[i].append(x)` changes a row of the field's list)
	auto chainAll = [&](Expr *x) { for (; x && (x->type == ExprType::INDEX || x->type == ExprType::GET); x = x->type == ExprType::INDEX ? static_cast<IndexExpr *>(x)->base : static_cast<GetExpr *>(x)->object) if (x->type == ExprType::GET) through.insert(static_cast<GetExpr *>(x)->name); };
	auto chain = [&](Expr *x) { if (x && x->type == ExprType::GET) x = static_cast<GetExpr *>(x)->object; /* (a store into the field itself puts a new value there) */ for (; x && (x->type == ExprType::INDEX || x->type == ExprType::GET); x = x->type == ExprType::INDEX ? static_cast<IndexExpr *>(x)->base : static_cast<GetExpr *>(x)->object) if (x->type == ExprType::GET) through.insert(static_cast<GetExpr *>(x)->name); };
	std::function<void(const std::vector<Stmt *> &)> scan = [&](const std::vector<Stmt *> &body) {
		visitStmts(body, [&](Stmt *st) {
			if (st->type == StmtType::FUNC) scan(static_cast<FuncStmt *>(st)->body);
			else if (st->type == StmtType::LET) { // `let g := o.rows` shares the inner lists: a write into g[i] is a write through the field
				auto *l = static_cast<LetStmt *>(st);
				if (l->value && l->name.find('.') == std::string::npos && sharesInner(l->sty) && writesInner(body, l->name)) chainAll(l->value);
			} else if (st->type == StmtType::ASSIGN) {
				auto *a = static_cast<AssignStmt *>(st);
				chain(a->target);
				if (a->op == TokenType::ASSIGN && a->target->type == ExprType::GET) stores.push_back({static_cast<GetExpr *>(a->target), a->value});
			} else if (st->type == StmtType::MULTI_ASSIGN) {
				auto *m = static_cast<MultiAssignStmt *>(st);
				for (size_t i = 0; i < m->targets.size(); i++) {
					chain(m->targets[i]);
					if (m->targets[i]->type == ExprType::GET && m->values.size() == m->targets.size()) stores.push_back({static_cast<GetExpr *>(m->targets[i]), m->values[i]});
				}
			} else if (st->type == StmtType::FOR_EACH) {
				auto *f = static_cast<ForEachStmt *>(st);
				for (size_t i = 0; i < f->collections.size() && i < f->isRef.size(); i++) if (f->isRef[i]) chainAll(f->collections[i]);
			}
		}, [&](Expr *e) {
			if (e->type == ExprType::LAMBDA) scan(static_cast<LambdaExpr *>(e)->body);
			else if (e->type == ExprType::INC_DEC) chain(static_cast<IncDecExpr *>(e)->expr);
			else if (e->type == ExprType::CALL) { auto *c = static_cast<CallExpr *>(e); for (size_t i = 0; i < c->args.size() && i < c->modes.size(); i++) if (c->modes[i] == CopyMode::REF) chainAll(c->args[i]); }
			else if (e->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(e)->mode == CopyMode::REF) chainAll(static_cast<OwnershipExpr *>(e)->expr);
			else if (e->type == ExprType::METHOD_CALL && static_cast<MethodCallExpr *>(e)->res && !static_cast<MethodCallExpr *>(e)->res->sig.empty() && static_cast<MethodCallExpr *>(e)->res->sig[0] == '!') chainAll(static_cast<MethodCallExpr *>(e)->object);
		});
	};
	for (Stmt *st : program) {
		if (st->type == StmtType::FUNC) scan(static_cast<FuncStmt *>(st)->body);
		else if (st->type == StmtType::CLASS) {
			auto *cs = static_cast<ClassStmt *>(st);
			for (auto *bd : {&cs->publicBody, &cs->privateBody, &cs->protectedBody}) for (Stmt *mb : *bd) if (mb->type == StmtType::FUNC) scan(static_cast<FuncStmt *>(mb)->body);
		}
	}
	std::vector<const FuncStmt *> fns; // the functions and methods: one that hands back a field that may hold a const value hands back something const
	for (Stmt *st : program) {
		if (st->type == StmtType::FUNC) fns.push_back(static_cast<FuncStmt *>(st));
		else if (st->type == StmtType::CLASS)
			for (auto *bd : {&static_cast<ClassStmt *>(st)->publicBody, &static_cast<ClassStmt *>(st)->privateBody, &static_cast<ClassStmt *>(st)->protectedBody}) for (Stmt *mb : *bd) if (mb->type == StmtType::FUNC) fns.push_back(static_cast<FuncStmt *>(mb));
	}
	auto handsBackField = [&](const FuncStmt *f) {
		bool found = false;
		visitStmts(f->body, [&](Stmt *st) {
			if (st->type != StmtType::RETURN || !static_cast<ReturnStmt *>(st)->value) return;
			for (Expr *x = static_cast<ReturnStmt *>(st)->value; x && (x->type == ExprType::INDEX || x->type == ExprType::GET); x = x->type == ExprType::INDEX ? static_cast<IndexExpr *>(x)->base : static_cast<GetExpr *>(x)->object)
				if (x->type == ExprType::GET && fieldConst(static_cast<GetExpr *>(x)->object->sty, static_cast<GetExpr *>(x)->name)) found = true;
		}, [](Expr *) {});
		return found;
	};
	for (bool changed = true; changed;) {
		changed = false;
		for (auto &st : stores)
			if (holds(st.first->sty) && !fieldConst(st.first->object->sty, st.first->name) && fieldSrc(st.second)) { fieldConstKeys.insert(fieldKey(st.first->object->sty, st.first->name)); changed = true; }
		for (const FuncStmt *f : fns)
			if (!fieldHeldFns.count(f->name) && handsBackField(f)) { fieldHeldFns.insert(f->name); changed = true; }
	}
	for (auto it = fieldConstKeys.begin(); it != fieldConstKeys.end();) { // a field that no code changes in place cannot show the mark
		const std::string cls = it->substr(0, it->find('.')), name = it->substr(it->find('.') + 1);
		bool mutated = through.count(name) > 0;
		for (auto &kv : classes) for (LetStmt *l : allFields(kv.second)) if (l->name == "self." + name && (cls == "*" || cls == kv.first) && !mutated && !fieldNeverMutated(kv.first, name)) mutated = true;
		it = mutated ? std::next(it) : fieldConstKeys.erase(it);
	}
	if (fieldConstKeys.empty()) { fieldHeldFns = sw::heldTextFns(program, true); return; } // (no field shows a mark: nothing else hands one back)
	constTags = true;
	for (auto &st : stores) // a list field that takes such a value is a cell, so that the cell carries the bit
		if (fieldConst(st.first->object->sty, st.first->name) && st.first->sty && isCellKind(kindOf(st.first->sty)) && kindOf(st.first->sty) != K::S) cellFieldNames.insert(st.first->name);
}

std::string Emitter::fieldKey(TypeP objTy, const std::string &name) {
	const SType *ct = objTy ? classOfType(objTy) : nullptr;
	if (ct && classes.count(ct->name))
		for (CInfo *x : classes[ct->name].mro) for (LetStmt *l : allFields(*x)) if (l->name == "self." + name) return x->name + "." + name;
	return "*." + name;
}

// can a value of type t be, or hold, an object that is const at run time?
bool Emitter::mayBeConst(TypeP t) {
	if (!t || !constTags) return false;
	if (const SType *c = classOfType(t); c && gValCls.count(c->name)) return false; // nothing writes to an object held in place: no mark can show
	if (constAnyCls) return true;
	if (t->k == TK::Any || (t->k == TK::Class && t->name == "object")) return !constCls.empty();
	if (t->k == TK::Class)
		for (const std::string &c : constCls) for (const CInfo *b : classes[c].mro) if (b->name == t->name) return true;
	for (TypeP a : t->args) if (mayBeConst(a)) return true;
	return false;
}

Expr *Emitter::constHolder(Expr *x) {
	if (!constTags || !x) return nullptr;
	while (x->type == ExprType::INDEX) x = static_cast<IndexExpr *>(x)->base;
	if (x->type != ExprType::GET) return nullptr;
	Expr *h = static_cast<GetExpr *>(x)->object;
	if (!h || !h->sty || kindOf(h->sty) != K::O || !classOfType(h->sty) || (isSelf(h) && !selfCs()) || !mayBeConst(h->sty)) return nullptr;
	return h;
}

// 27 Dec 2026 (owner ruling): a method that runs on a const object sees everything it reaches through `self` as const, also through a local (`let b = self.b`), an argument, a
// list or its result. `this` has no const bit, so the methods where that can show take it as a last parameter. Every method of such a name takes it (overrides).
void Emitter::computeConstLeaks() {
	if (!constTags) return;
	std::map<std::string, std::set<std::string>> calls; // method name -> the methods it calls on something reached through self
	auto rooted = [](Expr *x) {
		while (x->type == ExprType::INDEX || x->type == ExprType::GET) x = x->type == ExprType::INDEX ? static_cast<IndexExpr *>(x)->base : static_cast<GetExpr *>(x)->object;
		return isSelf(x);
	};
	for (auto &kv : classes) {
		bool can = constAnyCls;
		for (const std::string &c : constCls) for (const CInfo *b : classes[c].mro) can = can || b->name == kv.first;
		if (!can) continue;
		for (FuncStmt *f : kv.second.methods) {
			if (f->name == "__construct__" || f->name == "__destruct__") continue;
			auto plainValue = [&](TypeP t) { K k = kindOf(t); return k == K::I || k == K::F || k == K::B || k == K::S || k == K::LI || k == K::LF || k == K::LB; };
			if (writesSelf(f->body, calls[f->name])) { constLeak.insert(f->name); constWrite.insert(f->name); } // it tests ys_cs where it writes
			std::set<Expr *> used; // read through, called on, or the target of a store: not handed out itself
			visitStmts(f->body, [&](Stmt *st) {
				if (st->type == StmtType::ASSIGN) used.insert(static_cast<AssignStmt *>(st)->target);
				else if (st->type == StmtType::FOR_EACH && loopReads(static_cast<ForEachStmt *>(st))) for (Expr *c : static_cast<ForEachStmt *>(st)->collections) used.insert(c);
			}, [&](Expr *e) {
				if (e->type == ExprType::GET) used.insert(static_cast<GetExpr *>(e)->object);
				else if (e->type == ExprType::INDEX) used.insert(static_cast<IndexExpr *>(e)->base);
				else if (e->type == ExprType::METHOD_CALL) {
					auto *m = static_cast<MethodCallExpr *>(e);
					if (!writingCallback(m)) used.insert(m->object);
					if (rooted(m->object) || (m->object->type == ExprType::CALL && static_cast<CallExpr *>(m->object)->name == "super")) calls[f->name].insert(m->method);
				}
				if (!used.count(e) && rooted(e) && (isSelf(e) || (mayBeConst(e->sty) && !plainValue(e->sty)))) constLeak.insert(f->name);
			});
		}
	}
	for (bool more = true; more;) {
		more = false;
		for (auto &kv : calls) {
			if (!constLeak.count(kv.first)) for (const std::string &m : kv.second) if (constLeak.count(m)) { constLeak.insert(kv.first); more = true; break; }
			if (!constWrite.count(kv.first)) for (const std::string &m : kv.second) if (constWrite.count(m)) { constWrite.insert(kv.first); more = true; break; }
		}
	}
}

// the names of the methods (of any class) that write to `self`, or call one that does, in a form the VM refuses on a const object
std::set<std::string> Emitter::selfWriterNames() {
	std::set<std::string> w;
	std::map<std::string, std::set<std::string>> calls;
	for (auto &kv : classes)
		for (FuncStmt *f : kv.second.methods) {
			if (f->name == "__construct__" || f->name == "__destruct__") continue;
			if (writesSelf(f->body, calls[f->name])) w.insert(f->name);
		}
	for (bool more = true; more;) {
		more = false;
		for (auto &kv : calls) if (!w.count(kv.first)) for (const std::string &m : kv.second) if (w.count(m)) { w.insert(kv.first); more = true; break; }
	}
	return w;
}

// the place `x` is reached through `self`: `self.a`, `self.a[i].b`, `self.get()[0]`
bool Emitter::selfRooted(Expr *x) {
	while (x && (x->type == ExprType::INDEX || x->type == ExprType::GET || x->type == ExprType::METHOD_CALL))
		x = x->type == ExprType::INDEX ? static_cast<IndexExpr *>(x)->base : x->type == ExprType::GET ? static_cast<GetExpr *>(x)->object : static_cast<MethodCallExpr *>(x)->object;
	return isSelf(x);
}

// does the body (closures in it too) write to something reached through `self`, in any form the VM refuses on a const object? `callees`: the methods it calls on `self` or on a part of it
bool Emitter::writesSelf(const std::vector<Stmt *> &body, std::set<std::string> &callees) {
	bool any = false;
	std::set<Expr *> args; // the arguments of calls: `@self.x` there is a write when the callee may write the parameter
	std::set<std::string> alias; // `let me := self` and `me` is never bound again: a place in `me` is a place in `self`
	std::set<std::string> rebound;
	visitStmts(body, [&](Stmt *st) {
		if (st->type == StmtType::LET && isSelf(static_cast<LetStmt *>(st)->value) && static_cast<LetStmt *>(st)->name.find('.') == std::string::npos) alias.insert(static_cast<LetStmt *>(st)->name);
		else if (st->type == StmtType::ASSIGN && static_cast<AssignStmt *>(st)->target && static_cast<AssignStmt *>(st)->target->type == ExprType::VAR) rebound.insert(static_cast<VarExpr *>(static_cast<AssignStmt *>(st)->target)->name);
	}, [](Expr *) {});
	for (const std::string &n : rebound) alias.erase(n);
	std::set<std::string> inner; // `let g := self.l` of a list of lists (objects, ...): a copy shares the inner parts, so a write INTO g[i] is a write into self
	auto selfRooted = [&](Expr *x) {
		while (x && (x->type == ExprType::INDEX || x->type == ExprType::GET || x->type == ExprType::METHOD_CALL))
			x = x->type == ExprType::INDEX ? static_cast<IndexExpr *>(x)->base : x->type == ExprType::GET ? static_cast<GetExpr *>(x)->object : static_cast<MethodCallExpr *>(x)->object;
		return isSelf(x) || (x && x->type == ExprType::VAR && alias.count(static_cast<VarExpr *>(x)->name));
	};
	auto innerRooted = [&](Expr *x) {
		if (!x || x->type == ExprType::VAR) return false;
		while (x && (x->type == ExprType::INDEX || x->type == ExprType::GET)) x = x->type == ExprType::INDEX ? static_cast<IndexExpr *>(x)->base : static_cast<GetExpr *>(x)->object;
		return x && x->type == ExprType::VAR && inner.count(static_cast<VarExpr *>(x)->name) > 0;
	};
	visitStmts(body, [&](Stmt *st) {
		if (st->type != StmtType::LET) return;
		auto *l = static_cast<LetStmt *>(st);
		if (l->name.find('.') == std::string::npos && !rebound.count(l->name) && l->value && l->value->type != ExprType::OWNERSHIP && sharesInner(l->sty) && (l->value->type != ExprType::VAR && (selfRooted(l->value) || innerRooted(l->value)))) inner.insert(l->name);
	}, [](Expr *) {});
	auto place = [&](Expr *t) { if (t && t->type != ExprType::VAR && (selfRooted(t) || innerRooted(t))) any = true; };
	std::function<void(const std::vector<Stmt *> &)> scan = [&](const std::vector<Stmt *> &b) {
		visitStmts(b, [](Stmt *) {}, [&](Expr *e) {
			if (e->type != ExprType::CALL && e->type != ExprType::METHOD_CALL) return;
			const FuncStmt *d = e->res ? e->res->decl : nullptr;
			const std::vector<Expr *> &as = e->type == ExprType::CALL ? static_cast<CallExpr *>(e)->args : static_cast<MethodCallExpr *>(e)->args;
			for (size_t i = 0; i < as.size(); i++) {
				Expr *a = as[i];
				const bool at = a->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(a)->mode == CopyMode::REF;
				if (at) { args.insert(a); a = static_cast<OwnershipExpr *>(a)->expr; }
				const bool byRef = at || (e->type == ExprType::CALL && i < static_cast<CallExpr *>(e)->modes.size() && static_cast<CallExpr *>(e)->modes[i] == CopyMode::REF) || (d && i < d->params.size() && d->params[i].mode == CopyMode::REF);
				if (byRef && a->type != ExprType::VAR && (selfRooted(a) || innerRooted(a)) && !(d && i < d->params.size() && !writesParam(d, d->params[i].name))) any = true;
			}
		});
		visitStmts(b, [&](Stmt *st) {
			if (st->type == StmtType::ASSIGN) place(static_cast<AssignStmt *>(st)->target);
			else if (st->type == StmtType::MULTI_ASSIGN) for (Expr *t : static_cast<MultiAssignStmt *>(st)->targets) place(t);
			else if (st->type == StmtType::DELETE) place(static_cast<DeleteStmt *>(st)->target);
			else if (st->type == StmtType::FOR_EACH) { auto *f = static_cast<ForEachStmt *>(st); for (size_t i = 0; i < f->isRef.size(); i++) if (f->isRef[i]) for (Expr *c : f->collections) { place(c); if (c->type == ExprType::VAR && inner.count(static_cast<VarExpr *>(c)->name)) any = true; } }
		}, [&](Expr *e) {
			if (e->type == ExprType::INC_DEC) place(static_cast<IncDecExpr *>(e)->expr);
			else if (e->type == ExprType::LAMBDA) scan(static_cast<LambdaExpr *>(e)->body);
			else if (e->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(e)->mode == CopyMode::REF && !args.count(e)) place(static_cast<OwnershipExpr *>(e)->expr);
			else if (e->type == ExprType::METHOD_CALL) {
				auto *m = static_cast<MethodCallExpr *>(e);
				if (!m->res) return;
				if (m->res->kind == Resolved::BuiltinMethod) { if (m->object->type != ExprType::VAR && (selfRooted(m->object) || innerRooted(m->object)) && ((!m->res->sig.empty() && m->res->sig[0] == '!') || (m->object->sty && m->object->sty->k == TK::Str && strMutatingMethod(m->method)))) any = true; }
				else if (selfRooted(m->object)) callees.insert(m->method);
			}
		});
	};
	scan(body);
	return any;
}

// ruling of 30 Dec 2026: an object of a const list is const in the function given to map, filter, each, sorted_by, ... as it is in a `for` loop
Expr *Emitter::writingCallback(MethodCallExpr *m) {
	static const std::set<std::string> names = {"map", "filter", "select", "reject", "any", "all", "none", "find", "find_index", "each", "sorted_by", "reduce", "fold"};
	if (!m->object || !m->object->sty || kindOf(m->object->sty) != K::LO || !names.count(m->method)) return nullptr;
	for (Expr *a : m->args) {
		if (!a->sty || a->sty->k != TK::Func || a->sty->args.empty()) continue;
		const std::vector<Stmt *> *body = nullptr;
		const std::vector<ParamSpec> *ps = nullptr;
		if (a->type == ExprType::LAMBDA) { body = &static_cast<LambdaExpr *>(a)->body; ps = &static_cast<LambdaExpr *>(a)->params; }
		else if (a->res && a->res->decl) { body = &a->res->decl->body; ps = &a->res->decl->params; }
		if (!body || ps->empty() || !tameBody(*body, ps->back().name)) return a;
	}
	return nullptr;
}
std::string Emitter::markedCallback(MethodCallExpr *m, Expr *f, const std::string &c) {
	if (writingCallback(m) != f || !mayBeConst(m->object->sty->args[0])) return c;
	const std::string x = gConstSrc.count(m->object) && !gConstMay.count(m->object) ? "ys::ctag(ys_x)" : ctagHeld(m->object, "ys_x");
	if (x == "ys_x") return c; // the handles in the list carry their own marks
	return f->sty->args.size() == 2 ? "[&, ys_f = " + c + "](const auto &ys_a, const auto &ys_x) { return ys_f(ys_a, " + x + "); }" : "[&, ys_f = " + c + "](const auto &ys_x) { return ys_f(" + x + "); }";
}

// `for x in xs` over a list of objects: the variable is the element's own handle, which has the const bit; a const list and a list in a const object give it one
bool Emitter::loopCarries(const ForEachStmt *f) {
	if (f->varStys.size() != f->loopVars.size()) return false;
	for (bool r : f->isRef) if (r) return false;
	auto simple = [&](Expr *c) { return c->type == ExprType::VAR || c->type == ExprType::CALL || c->type == ExprType::METHOD_CALL || ((c->type == ExprType::GET || c->type == ExprType::INDEX) && constChain(c)); };
	if (f->collections.size() == 1 && f->loopVars.size() == 1) {
		Expr *c = f->collections[0];
		return c->sty && kindOf(c->sty) == K::LO && simple(c);
	}
	if (f->collections.size() == 1 && f->loopVars.size() == 2 && f->collections[0]->sty) { // `for i, x in enumerate(objs)`, `for k, v in d` over a dict of objects
		Expr *c = f->collections[0];
		if (kindOf(c->sty) == K::D) return kindOf(c->sty->args[1]) == K::O && !bigT(c->sty->args[1]) && simple(c);
		auto *ce = c->type == ExprType::CALL ? static_cast<CallExpr *>(c) : nullptr;
		Expr *src = ce && ce->name == "enumerate" && !ce->callee && ce->res && ce->res->kind == Resolved::Builtin && ce->args.size() == 1 ? ce->args[0] : nullptr;
		return src && src->sty && kindOf(src->sty) == K::LO && simple(src) && kindOf(f->varStys[0]) == K::I && cppT(f->varStys[1]) == cppT(src->sty->args[0]);
	}
	if (f->collections.size() >= 2) { // zip: every collection is a list of objects or of plain values
		for (Expr *c : f->collections) {
			if (!c->sty) return false;
			const K k = kindOf(c->sty);
			if (c->type == ExprType::RANGE || (c->type == ExprType::CALL && static_cast<CallExpr *>(c)->name == "range")) continue;
			if (k == K::LO ? !simple(c) : !(isList(k) || k == K::S)) return false;
		}
		return true;
	}
	return false;
}

// 27 Dec 2026 (owner ruling): an object that comes out of a const container (loop variable, unpacked name, enumerate / zip / items pair, tuple element) stays const in the VM.
// `for x in xs` over a list of objects carries the mark (loopCarries, forEach). The variables of the other loops and of an unpacking do not, so a program that could show the
// difference (its names are written through, and their class is one a const object can have) is refused.
void Emitter::checkConstFlows(const std::vector<Stmt *> &program) {
	auto objKind = [&](TypeP t) { return t && t->k == TK::Class && classOfType(t) && kindOf(t) == K::O; };
	std::function<bool(TypeP)> holdsObj = [&](TypeP t) {
		if (!t) return false;
		if (objKind(t)) return true;
		for (TypeP a : t->args) if (holdsObj(a)) return true;
		return false;
	};
	auto objList = [&](const ForEachStmt *f) { return f->collections.size() == 1 && f->loopVars.size() == 1 && f->collections[0]->sty && kindOf(f->collections[0]->sty) == K::LO && !(!f->isRef.empty() && f->isRef[0]); };
	auto eachBody = [](const std::vector<Stmt *> &prog, const std::function<void(Stmt *)> &sf, const std::function<void(Expr *)> &ef) {
		for (Stmt *st : prog) {
			if (st->type == StmtType::FUNC) visitStmts(static_cast<FuncStmt *>(st)->body, sf, ef);
			else if (st->type == StmtType::CLASS) {
				auto *cs = static_cast<ClassStmt *>(st);
				for (auto *bd : {&cs->publicBody, &cs->privateBody, &cs->protectedBody})
					for (Stmt *mb : *bd) if (mb->type == StmtType::FUNC) visitStmts(static_cast<FuncStmt *>(mb)->body, sf, ef);
			}
		}
	};
	if (!constTags) { // `for x in xs` over a const list of objects: the variable carries the mark, so the program needs the marks
		auto look = [&](Stmt *st) {
			if (st->type != StmtType::FOR_EACH) return;
			auto *f = static_cast<ForEachStmt *>(st);
			if (objList(f) && gConstSrc.count(f->collections[0]) && !loopReads(f)) constTags = true;
			else if (loopCarries(f) && !loopReads(f)) for (Expr *c : f->collections) { // `for i, x in enumerate(cs)`, `for k, v in d`, zip: the source may sit inside enumerate()
				auto *ce = c->type == ExprType::CALL ? static_cast<CallExpr *>(c) : nullptr;
				if (gConstSrc.count(c) || (ce && ce->name == "enumerate" && !ce->callee && ce->args.size() == 1 && gConstSrc.count(ce->args[0]))) constTags = true;
			}
		};
		eachBody(program, look, [&](Expr *e) {
			if (e->type == ExprType::METHOD_CALL && gConstSrc.count(static_cast<MethodCallExpr *>(e)->object) && writingCallback(static_cast<MethodCallExpr *>(e))) constTags = true;
		});
	}
	std::function<void(TypeP)> addType = [&](TypeP t) {
		if (!t) return;
		if (t->k == TK::Any || (t->k == TK::Class && t->name == "object")) constAnyCls = true;
		else if (t->k == TK::Class) {
			for (auto &kv : classes) {
				if (kv.first != t->name && std::none_of(kv.second.mro.begin(), kv.second.mro.end(), [&](const CInfo *b) { return b->name == t->name; })) continue;
				if (!constCls.insert(kv.first).second) continue;
				for (CInfo *b : kv.second.mro) for (LetStmt *l : allFields(*b)) addType(l->sty);
			}
		}
		for (TypeP a : t->args) addType(a);
		addType(t->ret);
	};
	if (constTags) {
		for (const Expr *e : gConstSrc) addType(e->sty);
		for (const Expr *e : gConstMay) addType(e->sty);
		for (auto &kv : gConstCaps) for (const ConstCap &c : kv.second) addType(c.type);
	} else { // `h.m()` on a const name: the marks are needed when m hands out a part of `self` and the program writes through objects of such a class
		std::vector<MethodCallExpr *> on;
		const std::set<std::string> writers = selfWriterNames();
		std::vector<TypeP> handed; // the classes of the receivers whose method hands out the thing that is written
		std::vector<TypeP> written; // the classes written through something that is not `self`
		auto notSelf = [&](Expr *x) {
			TypeP t = nullptr;
			while (x && (x->type == ExprType::INDEX || x->type == ExprType::GET)) {
				x = x->type == ExprType::INDEX ? static_cast<IndexExpr *>(x)->base : static_cast<GetExpr *>(x)->object;
				if (x && !t && objKind(x->sty)) t = x->sty;
			}
			if (t && !isSelf(x)) written.push_back(t);
		};
		std::function<void(Expr *)> viaCall = [&](Expr *x) { // `q.get()[0] = 5`, `q.row(0).append(9)`: written through what a method of a const object hands out
			while (x && (x->type == ExprType::INDEX || x->type == ExprType::GET)) x = x->type == ExprType::INDEX ? static_cast<IndexExpr *>(x)->base : static_cast<GetExpr *>(x)->object;
			if (x && x->type == ExprType::TERNARY) { viaCall(static_cast<TernaryExpr *>(x)->trueBranch); viaCall(static_cast<TernaryExpr *>(x)->falseBranch); return; }
			auto *c = x && x->type == ExprType::METHOD_CALL ? static_cast<MethodCallExpr *>(x) : nullptr;
			if (c && gConstSrc.count(c->object) && objKind(c->object->sty)) { written.push_back(c->object->sty); handed.push_back(c->object->sty); }
		};
		eachBody(program, [&](Stmt *st) {
			if (st->type == StmtType::ASSIGN) { notSelf(static_cast<AssignStmt *>(st)->target); viaCall(static_cast<AssignStmt *>(st)->target); }
			else if (st->type == StmtType::MULTI_ASSIGN) for (Expr *t : static_cast<MultiAssignStmt *>(st)->targets) { notSelf(t); viaCall(t); }
		}, [&](Expr *e) {
			if (e->type == ExprType::INC_DEC) { notSelf(static_cast<IncDecExpr *>(e)->expr); viaCall(static_cast<IncDecExpr *>(e)->expr); }
			if (e->type != ExprType::METHOD_CALL) return;
			auto *m = static_cast<MethodCallExpr *>(e);
			if (m->res && m->object->type != ExprType::VAR && ((!m->res->sig.empty() && m->res->sig[0] == '!') || (m->object->sty && m->object->sty->k == TK::Str && strMutatingMethod(m->method)))) viaCall(m->object);
			if (gConstSrc.count(m->object) && objKind(m->object->sty)) { on.push_back(m); if (writers.count(m->method)) written.push_back(m->object->sty); } // a method that writes `self` runs on a const object: it tests the bit
			if ((gMutCalls.count(m) || gConstOverrideCls.count(m) || writers.count(m->method)) && objKind(m->object->sty) && !isSelf(m->object)) written.push_back(m->object->sty); // (`for e in self.os do: { e.hit() }` on a const holder: e is const there)
		});
		if (!on.empty() && !written.empty()) {
			constTags = true;
			for (auto *m : on) addType(m->object->sty);
			computeConstLeaks();
			constCls.clear();
			constAnyCls = false;
			for (auto *m : on) if (constLeak.count(m->method)) addType(m->object->sty);
			for (TypeP t : handed) addType(t);
			constTags = std::any_of(written.begin(), written.end(), [&](TypeP t) { return mayBeConst(t); });
			constLeak.clear();
			if (!constTags) { constCls.clear(); constAnyCls = false; }
		}
	}
	{ // a hook that an operator or a built-in calls (`__at__`, `__to_string__`, `__less__`, ...) and that writes to self: the call has no place to pass the const bit
		static const std::set<std::string> viaStatement = {"__put__", "__delete__", "__copy__", "__clone__", "__increment__", "__decrement__"}; // (the statement that runs them tests the receiver)
		for (auto &kv : classes) {
			bool related = false;
			for (const Expr *e : gConstSrc) related = related || (e->sty && e->sty->k == TK::Class && (e->sty->name == kv.first || std::any_of(kv.second.mro.begin(), kv.second.mro.end(), [&](const CInfo *b) { return b->name == e->sty->name; }) || (classes.count(e->sty->name) && std::any_of(classes[e->sty->name].mro.begin(), classes[e->sty->name].mro.end(), [&](const CInfo *b) { return b->name == kv.first; }))));
			if (!related && constTags) { // (as mayBeConst: a class that a const object can be)
				related = constAnyCls;
				for (const std::string &c : constCls) for (const CInfo *b : classes[c].mro) related = related || b->name == kv.first;
			}
			if (!related) continue;
			for (FuncStmt *f : kv.second.methods) {
				const std::string &n = f->name;
				if (n.size() < 5 || n.compare(0, 2, "__") != 0 || n == "__construct__" || n == "__destruct__" || viaStatement.count(n) || (n.size() > 6 && n.compare(n.size() - 5, 5, "_eq__") == 0)) continue;
				std::set<std::string> unused;
				if (writesSelf(f->body, unused)) unsup("a method called by an operator or a built-in (" + n + ") that writes to self, in a class that can be const (the call has no place to pass the const bit)", f->line, f->col);
			}
		}
	}
	std::function<bool(const std::string &, const std::string &, std::set<std::string> &)> classWritesIn = [&](const std::string &cn, const std::string &m, std::set<std::string> &seen) { // a method `m` of class cn, of a class it inherits from or of one inheriting from it, that writes to self (or calls one that does)
		if (!seen.insert(cn + "." + m).second) return false;
		for (auto &kv : classes) {
			bool rel = kv.first == cn || (classes.count(cn) && std::any_of(classes[cn].mro.begin(), classes[cn].mro.end(), [&](const CInfo *b) { return b->name == kv.first; })) || std::any_of(kv.second.mro.begin(), kv.second.mro.end(), [&](const CInfo *b) { return b->name == cn; });
			if (!rel) continue;
			for (FuncStmt *f : kv.second.methods) {
				if (f->name != m) continue;
				std::set<std::string> callees;
				if (writesSelf(f->body, callees)) return true;
				for (const std::string &cm : callees) if (classWritesIn(kv.first, cm, seen)) return true;
			}
		}
		return false;
	};
	auto classWrites = [&](const std::string &cn, const std::string &m) { std::set<std::string> seen; return classWritesIn(cn, m, seen); };
	std::function<bool(const FuncStmt *, const std::string &, int)> paramWritten = [&](const FuncStmt *d, const std::string &pn, int depth) { // the function writes through its parameter (a store, a builtin mutator, a method that writes self, or the parameter handed on to one that does)
		bool w = false;
		auto rooted = [&](Expr *x) { while (x && (x->type == ExprType::INDEX || x->type == ExprType::GET)) x = x->type == ExprType::INDEX ? static_cast<IndexExpr *>(x)->base : static_cast<GetExpr *>(x)->object; return x && x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == pn; };
		auto place = [&](Expr *t) { if (t && t->type != ExprType::VAR && rooted(t)) w = true; };
		visitStmts(d->body, [&](Stmt *st) {
			if (st->type == StmtType::ASSIGN) place(static_cast<AssignStmt *>(st)->target);
			else if (st->type == StmtType::MULTI_ASSIGN) for (Expr *t : static_cast<MultiAssignStmt *>(st)->targets) place(t);
			else if (st->type == StmtType::DELETE) place(static_cast<DeleteStmt *>(st)->target);
		}, [&](Expr *x) {
			if (x->type == ExprType::INC_DEC) place(static_cast<IncDecExpr *>(x)->expr);
			else if (x->type == ExprType::METHOD_CALL) {
				auto *m = static_cast<MethodCallExpr *>(x);
				if (m->res && m->res->kind == Resolved::BuiltinMethod) { if (m->object->type != ExprType::VAR && rooted(m->object) && !m->res->sig.empty() && m->res->sig[0] == '!') w = true; }
				else if (m->object->type == ExprType::VAR && rooted(m->object) && m->object->sty && m->object->sty->k == TK::Class && (gConstOverrideCls.count(x) || gMutCalls.count(x) || classWrites(m->object->sty->name, m->method))) w = true;
			} else if (x->type == ExprType::CALL && depth < 4 && x->res && x->res->decl) {
				const std::vector<Expr *> &as = static_cast<CallExpr *>(x)->args;
				for (size_t i = 0; i < as.size() && i < x->res->decl->params.size(); i++) if (as[i]->type == ExprType::VAR && rooted(as[i]) && paramWritten(x->res->decl, x->res->decl->params[i].name, depth + 1)) w = true;
			}
		});
		return w;
	};
	auto constPart = [&](Expr *x) { // the expression names, or is made of, a const source
		bool any = false;
		visit(x, [&](Expr *e) { if (gConstSrc.count(e) && e->sty && (holdsObj(e->sty))) any = true; });
		return any;
	};
	auto unpacked = [&](Expr *v, bool objs, bool c, int line, int col) {
		if (v->type == ExprType::TUPLE) c = false; // `let a, b = (xs[0], h.b)`: the literal's elements carry their const bits, and each name takes one
		if (v->type == ExprType::VAR && v->sty && v->sty->k == TK::Tuple && kindOf(v->sty) == K::TO) return; // the names of a tuple's elements are plain handles on the VM too (only `t[0]` is const)
		if (objs && (c || constPart(v))) unsup("objects unpacked out of a const container, or one that holds const objects (the VM keeps them const)", line, col);
	};
	auto scanS = [&](Stmt *st) {
		if (st->type == StmtType::FOR_EACH) {
			auto *f = static_cast<ForEachStmt *>(st);
			bool objs = false;
			bool c = false;
			for (TypeP t : f->varStys) { objs = objs || holdsObj(t); c = c || mayBeConst(t); }
			if (!objs || loopReads(f) || loopCarries(f)) return;
			for (Expr *x : f->collections) c = c || constPart(x);
			if (c) unsup("a loop over objects out of a const container, or a container that holds const objects, whose loop variable is written through (the VM keeps the objects const)", f->line, f->col);
		} else if (st->type == StmtType::MULTI_LET) {
			auto *m = static_cast<MultiLetStmt *>(st);
			if (!m->unpack || m->values.empty() || !m->values[0]) return;
			bool objs = false;
			bool c = false;
			for (TypeP t : m->stys) { objs = objs || holdsObj(t); c = c || mayBeConst(t); }
			unpacked(m->values[0], objs, c, m->line, m->col);
		} else if (st->type == StmtType::MULTI_ASSIGN) {
			auto *m = static_cast<MultiAssignStmt *>(st);
			if (!m->unpack || m->values.size() != 1 || !m->values[0]) return;
			unpacked(m->values[0], holdsObj(m->values[0]->sty), mayBeConst(m->values[0]->sty), m->line, m->col);
		}
	};
	auto scanE = [&](Expr *e) {
		if (e->type == ExprType::COMPREHENSION) { // `[hit(x) for x in cs]` over a const list: the variable has no mark here, and the VM's is const
			auto *c = static_cast<CompExpr *>(e);
			if (!c->varStys.empty() && holdsObj(c->varStys[0]) && (constPart(c->iterable) || mayBeConst(c->varStys[0]))) {
				auto isVar = [&](Expr *a, const std::string &n) { while (a && a->type == ExprType::OWNERSHIP) a = static_cast<OwnershipExpr *>(a)->expr; return a && a->type == ExprType::VAR && static_cast<VarExpr *>(a)->name == n; };
				bool writes = false;
				for (Expr *part : {c->expression, c->valueExpr, c->filter}) if (part) visit(part, [&](Expr *x) {
					if (x->type == ExprType::METHOD_CALL && isVar(static_cast<MethodCallExpr *>(x)->object, c->varName) && (gConstOverrideCls.count(x) || gMutCalls.count(x) || (c->varStys[0]->k == TK::Class && classWrites(c->varStys[0]->name, static_cast<MethodCallExpr *>(x)->method)))) writes = true;
					if (x->type == ExprType::CALL && x->res && x->res->decl) {
						const std::vector<Expr *> &as = static_cast<CallExpr *>(x)->args;
						for (size_t i = 0; i < as.size() && i < x->res->decl->params.size(); i++) if (isVar(as[i], c->varName) && paramWritten(x->res->decl, x->res->decl->params[i].name, 0)) writes = true;
					}
				});
				if (writes) unsup("a comprehension over objects out of a const container whose variable is written through (the VM keeps the objects const)", e->line, e->col);
			}
		}
		if (e->type == ExprType::TUPLE)
			for (Expr *el : static_cast<TupleExpr *>(e)->elements)
				if (gConstSrc.count(el) && objKind(el->sty) && !(el->type == ExprType::INDEX && static_cast<IndexExpr *>(el)->base->sty && static_cast<IndexExpr *>(el)->base->sty->k == TK::Tuple)) unsup("a const object put in a tuple (the VM keeps it const when the tuple is unpacked)", el->line, el->col); // (an object read out of a tuple already is a view: its handle carries the bit into the new one)
	};
	eachBody(program, scanS, scanE);
}

Emitter::LoopBox::LoopBox(Emitter &em, const ForEachStmt *f) : e(em) {
	if (e.compBodies.count(f)) return; // (the element of a comprehension is not in the loop's body)
	for (auto &n : f->loopVars) {
		if (!e.boxedNames.count(n)) continue;
		bool used = false;
		auto named = [&](Expr *x) { return x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == n; };
		visitStmts(f->body, [&](Stmt *s) {
			if (s->type == StmtType::RETURN && static_cast<ReturnStmt *>(s)->value) visit(static_cast<ReturnStmt *>(s)->value, [&](Expr *x) { used = used || named(x); }); // (twinShared: a returned name may be a cell)
		}, [&](Expr *x) { used = used || x->type == ExprType::LAMBDA || (named(x) && e.boxedUses.count(x)); });
		if (!used) { e.boxedNames.erase(n); gone.push_back(n); }
	}
}

void Emitter::computeBoxed(const std::vector<Stmt *> &program) {
		auto mark = [&](Expr *x) {
			if (x && x->type == ExprType::VAR && x->sty && isCellKind(kindOf(x->sty))) { boxedUses.insert(x); boxedNames.insert(static_cast<VarExpr *>(x)->name); if (boxTarget) boxTarget->insert(static_cast<VarExpr *>(x)->name); }
		};
		// N5 (D202): `[a or b.inner()]`, `[x if c else y]`: a variable that is an operand of a choice put in a list is the list's very element when it is chosen
		std::function<void(Expr *)> markDeep = [&](Expr *x) {
			if (!x) return;
			mark(x);
			if (x->type == ExprType::TERNARY) { markDeep(static_cast<TernaryExpr *>(x)->trueBranch); markDeep(static_cast<TernaryExpr *>(x)->falseBranch); }
			else if (x->type == ExprType::BINARY && (static_cast<BinExpr *>(x)->op == TokenType::AND || static_cast<BinExpr *>(x)->op == TokenType::OR) && !static_cast<BinExpr *>(x)->bar) { markDeep(static_cast<BinExpr *>(x)->left); markDeep(static_cast<BinExpr *>(x)->right); }
		};
		auto onG = [&](Expr *t) { return t && t->type == ExprType::INDEX && static_cast<IndexExpr *>(t)->base->sty && kindOf(static_cast<IndexExpr *>(t)->base->sty) == K::G; };
		std::function<void(Expr *)> scanE;
		std::function<void(Stmt *)> scanS;
		scanE = [&](Expr *e) {
			if (e->type == ExprType::LAMBDA && boxTarget) { // D221: a name a closure marks is marked for the function that holds it (the union over the program is left as it was)
				std::set<std::string> *keep = boxTarget; std::set<std::string> before = boxedNames;
				visitStmts(static_cast<LambdaExpr *>(e)->body, scanS, scanE);
				boxedNames = before; boxTarget = keep;
			}
			if (e->type == ExprType::COMPREHENSION && e->sty && kindOf(e->sty) == K::G) mark(static_cast<CompExpr *>(e)->expression);
			if (e->type == ExprType::LIST && e->sty && kindOf(e->sty) == K::G)
				for (auto *el : static_cast<ListExpr *>(e)->elements) {
					markDeep(el);
					if (el && el->type == ExprType::GET && el->sty && isCellKind(kindOf(el->sty)) && kindOf(el->sty) != K::S) cellFieldNames.insert(static_cast<GetExpr *>(el)->name); // N5: `[o.items]` is the field's own cell
				}
			if (e->type == ExprType::DICT && e->sty && kindOf(e->sty) == K::D && dictCell(e->sty->args[1]) && e->sty->args[1]->k == TK::List) // 8H: a list variable that is a value of a dict literal is the dict's very list
				for (auto &kv : static_cast<DictExpr *>(e)->items) mark(kv.second);
			if (e->type == ExprType::CALL && e->res && e->res->decl) { // LT8B: a list variable passed to a variadic parameter of a union type is shared by the tuple
				auto &ps = e->res->decl->params;
				auto &as = static_cast<CallExpr *>(e)->args;
				for (size_t i = 0; i < ps.size(); i++)
					if (ps[i].isVariadic && hasMember(ps[i].sty, TK::List)) for (size_t j = i; j < as.size(); j++) if (as[j]->sty && flatListT(as[j]->sty)) mark(as[j]);
			}
			if (e->type == ExprType::METHOD_CALL) {
				auto *m = static_cast<MethodCallExpr *>(e);
				if (m->object->sty && kindOf(m->object->sty) == K::G && (m->method == "append" || m->method == "insert") && !m->args.empty()) markDeep(m->args.back());
			}
		};
		scanS = [&](Stmt *st) {
			if (st->type == StmtType::ASSIGN) {
				auto *a = static_cast<AssignStmt *>(st);
				if (a->op == TokenType::ASSIGN && onG(a->target)) mark(a->value);
				if (a->op == TokenType::ASSIGN && a->target && a->target->type == ExprType::INDEX) { // D218: `d[k] = xs` of a dict of lists: the dict holds the very list of the variable
					TypeP bt = static_cast<IndexExpr *>(a->target)->base->sty;
					if (bt && kindOf(bt) == K::D && bt->args.size() == 2 && bt->args[1]->k == TK::List && dictCell(bt->args[1])) mark(a->value);
				}
				// N5 (D202): `o.items = xs` / `o.items = p.items` / `o.items = p.give()`: the field holds the very list, so it is a cell (FCell) and the other holder shares it
				if (a->op == TokenType::ASSIGN && a->target && a->target->type == ExprType::GET && a->target->sty && a->value && a->value->sty && isCellKind(kindOf(a->target->sty)) && kindOf(a->target->sty) != K::S && !freshListExpr(a->value)) {
					Expr *v = a->value;
					if (v->type == ExprType::VAR) { mark(v); cellFieldNames.insert(static_cast<GetExpr *>(a->target)->name); }
					else if (v->type == ExprType::GET) { cellFieldNames.insert(static_cast<GetExpr *>(a->target)->name); cellFieldNames.insert(static_cast<GetExpr *>(v)->name); }
					else if (v->type == ExprType::METHOD_CALL || v->type == ExprType::CALL) cellFieldNames.insert(static_cast<GetExpr *>(a->target)->name);
				}
			} else if (st->type == StmtType::MULTI_ASSIGN) {
				auto *m = static_cast<MultiAssignStmt *>(st);
				bool any = false;
				for (auto *t : m->targets) any = any || onG(t);
				if (any) for (auto *v : m->values) mark(v);
			}
		};
		for (Stmt *st : program) {
			if (st->type == StmtType::FUNC) { boxTarget = &boxedPerFn[static_cast<FuncStmt *>(st)]; visitStmts(static_cast<FuncStmt *>(st)->body, scanS, scanE); }
			else if (st->type == StmtType::CLASS) {
				auto *cs = static_cast<ClassStmt *>(st);
				for (auto *bd : {&cs->publicBody, &cs->privateBody, &cs->protectedBody})
					for (Stmt *mb : *bd) {
						if (mb->type == StmtType::FUNC) { boxTarget = &boxedPerFn[static_cast<FuncStmt *>(mb)]; visitStmts(static_cast<FuncStmt *>(mb)->body, scanS, scanE); }
						else if (mb->type == StmtType::LET) { boxTarget = &boxedTop; visit(static_cast<LetStmt *>(mb)->value, scanE); }
					}
			}
			else if (st->type == StmtType::LET) { boxTarget = &boxedTop; visit(static_cast<LetStmt *>(st)->value, scanE); }
			else if (st->type == StmtType::MULTI_LET) { boxTarget = &boxedTop; for (auto *v : static_cast<MultiLetStmt *>(st)->values) visit(v, scanE); }
		}
		boxTarget = nullptr;
		boxedAll = boxedNames;
		visitStmts(program, [&](Stmt *st) { if (st->type == StmtType::LET) globalVarNames.insert(static_cast<LetStmt *>(st)->name); else if (st->type == StmtType::MULTI_LET) for (auto &n : static_cast<MultiLetStmt *>(st)->names) globalVarNames.insert(n); }, [](Expr *) {});
	}

// `if known: { return id }  self.names.append(name)`: a text parameter that is put in a list once, and not by every call, stays the caller's text; the list gets a copy when it is reached.
// (A cell of its own at the top of the function costs a copy and an allocation in every call.) Nobody can tell the copy from the shared text: strFrozen, and the parameter keeps its value.
void Emitter::lateCells() {
	if (!strFrozen) return;
	for (auto &[f, names] : boxedPerFn) {
		if (f->isCached || names.empty()) continue;
		bool nested = false;
		visitStmts(f->body, [&](Stmt *st) { nested = nested || st->type == StmtType::FUNC; }, [&](Expr *x) { nested = nested || x->type == ExprType::LAMBDA || x->type == ExprType::COMPREHENSION; });
		if (nested) continue;
		for (const ParamSpec &p : f->params) {
			if (!names.count(p.name) || p.mode != CopyMode::SHALLOW || p.isVariadic || p.isKwargs || !p.sty || p.sty->k != TK::Str || reassigns(f->body, p.name) || mutatedNames(f->body).count(p.name)) continue;
			int uses = 0;
			bool early = false, always = false, loop = false, again = false; // a return before it; it stands in a statement of its own at the top; it is in a loop; the name is declared again
			auto here = [&](Stmt *st) {
				int n = 0;
				visitStmt(st, [&](Stmt *x) { again = again || (x->type == StmtType::LET && static_cast<LetStmt *>(x)->name == p.name); }, [&](Expr *x) { if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == p.name && boxedUses.count(x)) n++; });
				return n;
			};
			for (Stmt *st : f->body) {
				const int n = here(st);
				uses += n;
				if (n && !early && (st->type == StmtType::EXPR || st->type == StmtType::ASSIGN || st->type == StmtType::LET || st->type == StmtType::RETURN)) always = true;
				visitStmt(st, [&](Stmt *x) {
					early = early || x->type == StmtType::RETURN;
					if (x->type == StmtType::WHILE || x->type == StmtType::DO_WHILE || x->type == StmtType::FOR || x->type == StmtType::FOR_EACH) loop = loop || here(x) > 0;
					if (x->type == StmtType::FOR_EACH) for (auto &v : static_cast<ForEachStmt *>(x)->loopVars) again = again || v == p.name;
				}, [](Expr *) {});
			}
			if (uses == 1 && !always && !loop && !again) names.erase(p.name);
		}
	}
}

bool Emitter::topCallsSuperCtor(const FuncStmt *f) {
		for (Stmt *st : f->body)
			if (st->type == StmtType::EXPR) {
				Expr *x = static_cast<ExprStmt *>(st)->expr;
				if (x->type == ExprType::METHOD_CALL && static_cast<MethodCallExpr *>(x)->method == "__construct__" && x->res && x->res->kind == Resolved::SuperCall) return true;
			}
		return false;
	}

bool Emitter::allowedMagic(const std::string &n) {
		static const std::set<std::string> ok = {"__construct__", "__copy__", "__display__", "__to_string__", "__plus__", "__minus__", "__times__", "__divide__", "__int_divide__", "__modulo__", "__power__",
			"__bit_and__", "__bit_or__", "__bit_xor__", "__bit_shl__", "__bit_shr__", "__r_plus__", "__r_minus__", "__r_times__", "__r_divide__", "__r_int_divide__", "__r_modulo__", "__r_power__",
			"__r_bit_and__", "__r_bit_or__", "__r_bit_xor__", "__r_bit_shl__", "__r_bit_shr__", "__less__", "__greater__", "__less_eq__", "__greater_eq__", "__negative__", "__invert__", "__at__",
"__has__", "__lacks__", "__to_bool__", "__call__", "__equals__", "__differs__", "__identical__", "__distinct__", "__plus_eq__", "__minus_eq__", "__times_eq__", "__divide_eq__", "__int_divide_eq__", "__modulo_eq__", "__power_eq__", "__increment__", "__decrement__", "__traverse__", "__put__", "__clone__", "__inspect__", "__delete__", "__ref__", "__to_int__", "__to_float__", "__count__", "__advance__",
			"__missing__", "__not_missing__", "__and_equals__", "__or_equals__", "__xor_equals__", "__shl_equals__", "__shr_equals__", "__xor__", "__nxor__", "__nand__", "__nor__", "__r_xor__", "__r_nxor__", "__r_nand__", "__r_nor__", "__positive__", "__equal__", "__to_list__", "__to_vector__", "__to_range__", "__to_set__", "__to_tuple__", "__to_dict__"};
		return ok.count(n) > 0;
	}

	// what a typed function does when it reaches the end of its body: `-> int(5)` gives that default (a literal of the result's kind), else the VM raises a TypeError
std::string Emitter::fallOff(FuncStmt *f, const FnInfo &fi, const char *ind) {
		if (!f->defaultRetArgs.empty()) {
			Expr *a = f->defaultRetArgs[0];
			std::string lit;
			bool negLit = false;
			if (a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->unary && static_cast<BinExpr *>(a)->op == TokenType::MINUS && static_cast<BinExpr *>(a)->right->type == ExprType::NUMBER) { a = static_cast<BinExpr *>(a)->right; negLit = true; } // `int(-1)`
			if (f->defaultRetArgs.size() == 1 && (fi.ret == K::I || fi.ret == K::F) && !bigT(fi.retTy) && a->type == ExprType::NUMBER) {
				auto *n = static_cast<NumberExpr *>(a);
				if (n->isFloat) { if (fi.ret == K::F) lit = floatLit(negLit ? -n->val : n->val); }
				else if (!n->raw.empty() && n->raw.size() < 18 && n->raw.find_first_not_of("-0123456789") == std::string::npos) { long long v = std::stoll(n->raw); if (negLit) v = -v; lit = fi.ret == K::F ? floatLit((double)v) : intLit(v); }
			} else if (negLit) { // a negated literal of another kind: refused below
			} else if (f->defaultRetArgs.size() == 1 && fi.ret == K::S && a->type == ExprType::STRING) lit = strLit(static_cast<StringExpr *>(a)->val);
			else if (f->defaultRetArgs.size() == 1 && fi.ret == K::B && a->type == ExprType::BOOL) lit = static_cast<BoolExpr *>(a)->value ? "true" : "false";
			if (lit.empty()) unsup("a default return value that is not a literal of the result type", f->line, f->col);
			return std::string(ind) + "return " + lit + ";\n";
		}
		return std::string(ind) + "ys::raise(\"TypeError\", \"Return type mismatch in '" + f->name + "': expected " + typeWord(fi.ret, fi.retTy) + ", got None()\", 0, 0);\n";
	}

	// `list(obj)` where __traverse__ returns an iterator object: the VM calls its __advance__(0), (1) ... until an IteratorError, into a list.
	// A `for` (lazyFill given) does not collect: it advances once per round (and stops advancing at break / return), so the list is filled as the loop goes by the function named in *lazyFill, which returns false at the IteratorError
bool Emitter::travIter(Expr *col, int line, int cl, const std::string &I, std::string &out, Em &c, std::string *lazyFill) {
		const SType *ct = classOfType(col->sty);
		FuncStmt *tf = ct && classes.count(ct->name) ? findDunder(&classes[ct->name], "__traverse__") : nullptr;
		if (!tf || !fns.count(tf) || !tf->params.empty() || !tf->retSty || !classOfType(tf->retSty) || descDefines(&classes[ct->name], "__traverse__") || mayBeNull(col)) return false;
		const SType *itc = classOfType(tf->retSty);
		FuncStmt *adv = classes.count(itc->name) ? findDunder(&classes[itc->name], "__advance__") : nullptr;
		if (!adv || !fns.count(adv) || adv->params.size() != 1 || kindOf(adv->params[0].sty) != K::I || bigT(adv->params[0].sty) || descDefines(&classes[itc->name], "__advance__")) return false;
		K ak = kindOf(adv->retSty);
		TypeP lt = tList(adv->retSty);
		K lk = kindOf(lt);
		if (bigT(adv->retSty) || !(ak == K::I || ak == K::F || ak == K::B) || !(lk == K::LI || lk == K::LF || lk == K::LB)) return false;
		FnInfo &tfi = fns[tf];
		Em call = bindCall(tfi, {}, line, cl, objRef(col), tfi.cpp, tfi.ret);
		std::string lv = tmp(), itv = tmp(), st = tmp();
		out += I + cppT(lt) + " " + lv + ";\n";
		if (lazyFill) {
			*lazyFill = tmp();
			out += I + "auto " + itv + " = " + call.c + ";\n";
			out += I + "auto " + *lazyFill + " = [&](size_t " + st + ") -> bool {\n" + I + "    static const std::vector<const char *> _tcx = {\"IteratorError\"};\n" + I + "    ys::TryReg _trx(&_tcx);\n";
			out += I + "    try { auto _v = " + itv + "->" + fns[adv].cpp + "((long long)" + st + "); if (" + lv + ".size() <= " + st + ") " + lv + ".resize(" + st + " + 1); " + lv + "[" + st + "] = _v; return true; }\n";
			out += I + "    catch (const ys::Error &_ie) { if (!_ie.is(\"IteratorError\")) throw; return false; }\n" + I + "};\n";
			c = Em{lv, lk, false, lt};
			return true;
		}
		out += I + "{\n" + I + "    auto " + itv + " = " + call.c + ";\n" + I + "    static const std::vector<const char *> _tcx = {\"IteratorError\"};\n" + I + "    ys::TryReg _trx(&_tcx);\n";
		out += I + "    for (long long " + st + " = 0;; ++" + st + ") {\n" + I + "        try { " + lv + ".push_back(" + itv + "->" + fns[adv].cpp + "(" + st + ")); }\n" + I + "        catch (const ys::Error &_ie) { if (!_ie.is(\"IteratorError\")) throw; break; }\n" + I + "    }\n" + I + "}\n";
		c = Em{lv, lk, false, lt};
		return true;
	}

	// every `return` of f gives a list nobody else holds: a list literal, a comprehension, or a local `let` list (made from one of those) that the body only appends to / indexes / returns
bool Emitter::freshListReturns(FuncStmt *f) {
		std::vector<Expr *> rets;
		std::map<std::string, int> lets, total, allowed, assigns;
		std::map<std::string, Expr *> init;
		bool bad = false;
		visitStmts(f->body, [&](Stmt *st) {
			if (st->type == StmtType::RETURN) rets.push_back(static_cast<ReturnStmt *>(st)->value);
			else if (st->type == StmtType::LET) { auto *l = static_cast<LetStmt *>(st); lets[l->name]++; init[l->name] = l->value; }
			else if (st->type == StmtType::ASSIGN) { auto *a = static_cast<AssignStmt *>(st); if (a->target->type == ExprType::VAR) assigns[static_cast<VarExpr *>(a->target)->name]++; }
			else if (st->type == StmtType::FUNC || st->type == StmtType::MULTI_LET || st->type == StmtType::MULTI_ASSIGN) bad = true;
		}, [&](Expr *x) {
			if (x->type == ExprType::LAMBDA || x->type == ExprType::OWNERSHIP) bad = true;
			else if (x->type == ExprType::VAR) total[static_cast<VarExpr *>(x)->name]++;
			else if (x->type == ExprType::METHOD_CALL && static_cast<MethodCallExpr *>(x)->object->type == ExprType::VAR) allowed[static_cast<VarExpr *>(static_cast<MethodCallExpr *>(x)->object)->name]++;
			else if (x->type == ExprType::INDEX && static_cast<IndexExpr *>(x)->base->type == ExprType::VAR) allowed[static_cast<VarExpr *>(static_cast<IndexExpr *>(x)->base)->name]++;
		});
		if (bad || rets.empty()) return false;
		auto fresh = [](Expr *e) {
			if (!e) return false;
			if (e->type == ExprType::LIST || e->type == ExprType::COMPREHENSION) return true;
			if (e->type == ExprType::METHOD_CALL) { auto *m = static_cast<MethodCallExpr *>(e); return m->method == "split" && m->res && m->res->kind == Resolved::BuiltinMethod && m->object->sty && m->object->sty->k == TK::Str; } // LT8E: a new list
			return false;
		};
		std::map<std::string, int> retUses;
		for (Expr *r : rets) {
			if (fresh(r)) continue;
			if (!r || r->type != ExprType::VAR) return false;
			const std::string &n = static_cast<VarExpr *>(r)->name;
			if (lets[n] != 1 || assigns[n] || !fresh(init[n])) return false;
			retUses[n]++;
		}
		for (auto &kv : retUses) { // the returns and the method / index uses are the only mentions of the name besides the let
			if (total[kv.first] != allowed[kv.first] + kv.second) return false;
		}
		return true;
	}

bool Emitter::hasListAlt(const SType *t) {
		if (!t) return false;
		if (t->k == TK::List) return true;
		if (t->k == TK::Union) for (auto &x : t->args) if (hasListAlt(x)) return true;
		return false;
	}

	// LT8I: every `return` of f gives a list the call owns: the VM copies a returned local or parameter (probed), but returns a field / global / static / element as it is
bool Emitter::ownedReturns(FuncStmt *f) {
		std::set<std::string> mine;
		for (auto &p : f->params) if (p.mode != CopyMode::REF) mine.insert(p.name);
		std::vector<Expr *> rets;
		bool bad = false;
		visitStmts(f->body, [&](Stmt *st) {
			if (st->type == StmtType::RETURN) rets.push_back(static_cast<ReturnStmt *>(st)->value);
			else if (st->type == StmtType::LET) { auto *l = static_cast<LetStmt *>(st); if (!(l->value && l->value->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(l->value)->mode == CopyMode::REF)) mine.insert(l->name); else bad = true; }
			else if (st->type == StmtType::FUNC || st->type == StmtType::MULTI_LET || st->type == StmtType::MULTI_ASSIGN) bad = true;
		}, [&](Expr *x) { if (x->type == ExprType::LAMBDA) bad = true; });
		if (bad || rets.empty()) return false;
		for (Expr *r : rets) {
			if (!r) return false;
			if (r->type == ExprType::VAR) { if (!mine.count(static_cast<VarExpr *>(r)->name)) return false; continue; }
			if (!(r->type == ExprType::LIST || r->type == ExprType::DICT || r->type == ExprType::SET || r->type == ExprType::COMPREHENSION || r->type == ExprType::OWNERSHIP)) return false;
		}
		return true;
	}

	// D218: an expression whose dict or set nobody else holds (the VM stores the very dict / set on `o.f = x`, so only these can be moved into a field natively)
bool Emitter::freshContExpr(Expr *e) {
		if (!e) return false;
		switch (e->type) {
		case ExprType::DICT: case ExprType::SET: case ExprType::COMPREHENSION: case ExprType::OWNERSHIP: return true;
		case ExprType::CALL: {
			if (!e->res) return false;
			if (e->res->kind == Resolved::Builtin) return static_cast<CallExpr *>(e)->name == "set" || static_cast<CallExpr *>(e)->name == "dict" || static_cast<CallExpr *>(e)->name == "bytes";
			if (userFn(e->res)) { FuncStmt *f = const_cast<FuncStmt *>(e->res->decl); return f && ownedReturns(f); }
			return false;
		}
		case ExprType::METHOD_CALL: {
			if (!e->res) return false;
			if (e->res->kind == Resolved::BuiltinMethod) return static_cast<MethodCallExpr *>(e)->method == "copy";
			if (e->res->kind == Resolved::Method) { FuncStmt *f = const_cast<FuncStmt *>(e->res->decl); return f && classes.count(e->res->owner) && !descDefines(&classes[e->res->owner], f->name) && ownedReturns(f); }
			return false;
		}
		case ExprType::INDEX: return e->sty && e->sty->k == TK::Bytes; // (a slice: a new object)
		case ExprType::BINARY: return e->sty && e->sty->k == TK::Bytes && static_cast<BinExpr *>(e)->op == TokenType::PLUS;
		default: return false;
		}
	}

	// LT8I: an expression whose list nobody else holds (the VM stores the very list on `o.f = x`, so only these can be copied natively)
bool Emitter::freshListExpr(Expr *e) {
		if (!e) return false;
		switch (e->type) {
		case ExprType::LIST: case ExprType::COMPREHENSION: case ExprType::OWNERSHIP: case ExprType::SLICE: return true;
		case ExprType::INDEX: { auto *ix = static_cast<IndexExpr *>(e); return ix->index->type == ExprType::RANGE || ix->index->type == ExprType::SLICE; }
		case ExprType::BINARY: { auto *b = static_cast<BinExpr *>(e); return b->op == TokenType::PLUS || b->op == TokenType::STAR; }
		case ExprType::TERNARY: { auto *t = static_cast<TernaryExpr *>(e); return freshListExpr(t->trueBranch) && freshListExpr(t->falseBranch); }
		case ExprType::CALL: case ExprType::METHOD_CALL: {
			if (!e->res) return false;
			switch (e->res->kind) {
			case Resolved::Builtin: case Resolved::BuiltinMethod: case Resolved::ModuleFunction: return true;
			case Resolved::UserFunction: case Resolved::ImportedFunction: { FuncStmt *f = const_cast<FuncStmt *>(e->res->decl); return f && (freshListReturns(f) || ownedReturns(f)); }
			case Resolved::Method: { FuncStmt *f = const_cast<FuncStmt *>(e->res->decl); return f && classes.count(e->res->owner) && !descDefines(&classes[e->res->owner], f->name) && (freshListReturns(f) || ownedReturns(f)); }
			default: return false;
			}
		}
		default: return false;
		}
	}

bool Emitter::descDefines(const CInfo *c, const std::string &n) { // a subclass of c (not c) defines n
		for (auto &kv : classes)
			if (&kv.second != c && isAncestor(c, &kv.second))
				for (FuncStmt *f : kv.second.methods) if (f->name == n) return true;
		return false;
	}

	// the method `n` the VM would run on an operand of static class c: found on c's chain, and no subclass may add it (else the run-time class decides differently)
FnInfo *Emitter::dunderOn(TypeP t, const std::string &n) {
		const SType *ct = classOfType(t);
		if (!ct) return nullptr;
		CInfo *c = &classes[ct->name];
		FuncStmt *f = findDunder(c, n);
		if (!f) { if (descDefines(c, n)) unsup("operator method " + n + " defined only in a subclass", 0, 0); return nullptr; }
		return &fns[f];
	}

void Emitter::collectEnum(ClassStmt *c) {
		if (enumMembers.count(c->name)) return;
		std::vector<std::pair<std::string, EnumVal>> mem;
		long long next = 0;
		if (c->parents[0] != "Enum") {
			ClassStmt *p = enumDecls[c->parents[0]];
			collectEnum(p);
			mem = enumMembers[p->name];
			for (auto &m : mem) if (!m.second.isStr) next = std::max(next, m.second.i + 1);
			if (!mem.empty() && !mem.back().second.isStr) next = mem.back().second.i + 1;
		}
		if (!c->privateBody.empty() || !c->protectedBody.empty()) { // the VM hides them from every query (the checker refuses an access): they are left out, unless another enum builds on this one
			for (auto &kv : enumDecls) if (kv.second->parents[0] == c->name) unsup("enum with a private or protected member that another enum inherits", c->line, c->col);
		}
		for (auto *body : {&c->publicBody})
			for (Stmt *m : *body) {
				if (m->type != StmtType::LET) unsup("enum member", m->line, m->col);
				auto *l = static_cast<LetStmt *>(m);
				EnumVal v;
				if (!l->value) v.i = next++;
				else if (l->value->type == ExprType::STRING) { v.isStr = true; v.s = static_cast<StringExpr *>(l->value)->val; }
				else {
					Value f;
					if (!foldConst(l->value, f) || (f.type != ValueType::INT && f.type != ValueType::FLOAT)) unsup("enum member value", l->line, l->col);
					if (f.type == ValueType::FLOAT) v.isF = true, v.d = f.fVal; // 8L: a float member does not move the counter
					else { v.i = f.iVal; next = v.i + 1; }
				}
				mem.push_back({l->name, v});
			}
		enumMembers[c->name] = mem;
		bool mixed = false;
		for (auto &x : mem) if (x.second.isF || x.second.isStr != mem[0].second.isStr) mixed = true;
		gEnumKind[c->name] = mixed ? K::X : mem.empty() ? K::I : mem[0].second.isStr ? K::S : K::I; // 8L: a float or mixed enum has no scalar kind: only items() / values() on the class are native
	}

	// A member of an enum is its int or str at run time: `Level | str` holds what `int | str` holds, and `Level | int` is an int. A program with such a union is emitted with these types in the place of
	// its enums; the rest of the emitter then meets no such union.
void Emitter::plainEnumUnions(const std::vector<Stmt *> &program) {
		if (enumDecls.empty()) return;
		auto plain = [](TypeP t) -> TypeP {
			if (t->k != TK::Enum) return nullptr;
			auto it = gEnumKind.find(t->name);
			return it == gEnumKind.end() ? nullptr : it->second == K::I ? tInt() : it->second == K::S ? tStr() : nullptr;
		};
		std::map<TypeP, bool> seen;
		std::set<TypeP> beside; // the fixed-width members of unions that have an enum too
		std::function<bool(TypeP)> has = [&](TypeP t) -> bool { // a union with an enum in it
			if (!t) return false;
			if (auto it = seen.find(t); it != seen.end()) return it->second;
			bool r = has(t->ret);
			bool en = false;
			for (TypeP a : t->args) {
				en = en || (t->k == TK::Union && a->k == TK::Enum);
				r = has(a) || r;
			}
			if (en) for (TypeP a : t->args) if (a->k == TK::Fixed) beside.insert(a);
			return seen[t] = r || (en && !(t->args.size() == 2 && t->hasNone())); // (`Level | None` is an optional int as it is)
		};
		bool any = false, change = false;
		auto T = [&](TypeP &t) { if (change) t = strictMapType(t, plain); else any = any || has(t); };
		std::function<void(const std::vector<Stmt *> &)> body;
		std::set<Expr *> operand;
		std::function<void(Expr *)> one = [&](Expr *e) {
			if (e->type == ExprType::BINARY && static_cast<BinExpr *>(e)->op != TokenType::COLON) {
				auto *b = static_cast<BinExpr *>(e);
				if (!b->unary || operand.count(e)) for (Expr *x : {b->left, b->right}) operand.insert(x);
			}
			if (change && e->type == ExprType::NUMBER && !static_cast<NumberExpr *>(e)->fw && beside.count(e->sty) && !operand.count(e)) // the VM asks the enum first: `let x: uint8 | Level = 10`
				unsup("a number for " + e->sty->str() + " without a suffix (such as 5u8) in a program with a union of " + e->sty->str() + " and an enum", e->line, e->col);
			T(e->sty);
			if (e->type == ExprType::VAR) T(static_cast<VarExpr *>(e)->isTy);
			else if (e->type == ExprType::COMPREHENSION) for (TypeP &t : static_cast<CompExpr *>(e)->varStys) T(t);
			else if (e->type == ExprType::LAMBDA) {
				auto *l = static_cast<LambdaExpr *>(e);
				T(l->retSty);
				for (auto &p : l->params) { T(p.sty); sw::visit(p.defaultValue, one); }
				body(l->body);
			}
		};
		body = [&](const std::vector<Stmt *> &ss) {
			sw::visitStmts(ss, [&](Stmt *s) {
				if (s->type == StmtType::LET) T(static_cast<LetStmt *>(s)->sty);
				else if (s->type == StmtType::MULTI_LET) for (TypeP &t : static_cast<MultiLetStmt *>(s)->stys) T(t);
				else if (s->type == StmtType::FOR_EACH) for (TypeP &t : static_cast<ForEachStmt *>(s)->varStys) T(t);
				else if (s->type == StmtType::TRY) for (auto &c : static_cast<TryStmt *>(s)->catches) T(c.sty);
				else if (s->type == StmtType::FUNC) {
					auto *f = static_cast<FuncStmt *>(s);
					T(f->retSty); T(f->sty);
					for (auto &p : f->params) { T(p.sty); sw::visit(p.defaultValue, one); }
					for (Expr *e : f->defaultRetArgs) sw::visit(e, one);
					body(f->body);
				} else if (s->type == StmtType::CLASS) {
					auto *c = static_cast<ClassStmt *>(s);
					for (auto *b : {&c->publicBody, &c->privateBody, &c->protectedBody}) body(*b);
				}
			}, one);
		};
		body(program);
		if (!any) return;
		change = true;
		body(program);
	}

	// 8J: a class whose instances the VM hashes by class name and (field name, value) pairs; only a class with no base, scalar fields made at the top of its one constructor and no dunder
	// that changes equality, copy, clone or death can be a set element / dict key natively
void Emitter::computeHashCls(const std::vector<Stmt *> &program) {
		static const std::set<std::string> bad = {"__destruct__", "__clone__", "__copy__", "__equal__", "__hash__", "__traverse__", "__put__", "__get__", "__missing__"};
		for (Stmt *st : program) {
			if (st->type != StmtType::CLASS) continue;
			auto *c = static_cast<ClassStmt *>(st);
			if (!c->parents.empty() || enumDecls.count(c->name)) continue;
			bool ok = true;
			int ctors = 0, nfields = 0;
			for (auto *bd : {&c->publicBody, &c->privateBody, &c->protectedBody})
				for (Stmt *m : *bd) {
					if (m->type == StmtType::LET) { ok = false; continue; } // a class-level field (static)
					if (m->type != StmtType::FUNC) { ok = false; continue; }
					auto *f = static_cast<FuncStmt *>(m);
					if (bad.count(f->name)) ok = false;
					if (f->name == "__construct__") {
						ctors++;
						for (Stmt *b : f->body) {
							if (b->type == StmtType::LET && static_cast<LetStmt *>(b)->name.compare(0, 5, "self.") == 0) {
								TypeP t = static_cast<LetStmt *>(b)->sty;
								if (!t || !(t->k == TK::Int || t->k == TK::Float || t->k == TK::Bool || t->k == TK::Str)) ok = false;
								nfields++;
							}
						}
						visitStmts(f->body, [&](Stmt *b) { if (b->type == StmtType::LET && static_cast<LetStmt *>(b)->name.compare(0, 5, "self.") == 0) nfields--; }, [&](Expr *) {});
						if (nfields != 0) ok = false; // a field made inside a branch or a loop
					} else {
						visitStmts(f->body, [&](Stmt *b) { if (b->type == StmtType::LET && static_cast<LetStmt *>(b)->name.compare(0, 5, "self.") == 0) ok = false; }, [&](Expr *) {});
					}
				}
			for (Stmt *o : program) if (o->type == StmtType::CLASS) for (auto &pn : static_cast<ClassStmt *>(o)->parents) if (pn == c->name) ok = false; // a Box variable may hold a descendant
			if (ok && ctors == 1) gHashCls.insert(c->name);
		}
	}

void Emitter::collectClasses(const std::vector<Stmt *> &program) {
		computeHashCls(program);
		for (Stmt *s : program) // enum classes first: they are not objects
			if (s->type == StmtType::CLASS) {
				auto *c = static_cast<ClassStmt *>(s);
				if (c->parents.size() == 1 && c->parents[0] == "Enum") enumDecls[c->name] = c;
			}
		for (bool more = true; more;) {
			more = false;
			for (Stmt *s : program)
				if (s->type == StmtType::CLASS) {
					auto *c = static_cast<ClassStmt *>(s);
					if (c->parents.size() == 1 && enumDecls.count(c->parents[0]) && !enumDecls.count(c->name)) { enumDecls[c->name] = c; more = true; }
				}
		}
		for (auto &kv : enumDecls) collectEnum(kv.second);
		plainEnumUnions(program);
		for (Stmt *s : program)
			if (s->type == StmtType::CLASS && !enumDecls.count(static_cast<ClassStmt *>(s)->name)) {
				auto *c = static_cast<ClassStmt *>(s);
				CInfo &ci = classes[c->name];
				ci.decl = c;
				ci.name = c->name;
				gUserClasses.insert(c->name);
				gClassParents[c->name] = c->parents;
			}
		std::map<std::string, size_t> classPos;
		std::map<std::string, ClassStmt *> written;
		for (Stmt *s : program) if (s->type == StmtType::CLASS) written[static_cast<ClassStmt *>(s)->name] = static_cast<ClassStmt *>(s);
		auto sameFile = [](const ClassStmt *a, const ClassStmt *b) { return a->line / 1000000 == b->line / 1000000; };
		size_t placed = 0;
		std::function<void(ClassStmt *)> place = [&](ClassStmt *c) { // in the order of the file; a parent from an imported file comes first (the imported files stand behind the program here)
			if (classPos.count(c->name)) return;
			classPos[c->name] = 0;
			for (const std::string &pn : c->parents) if (auto p = written.find(pn); p != written.end() && !sameFile(p->second, c)) place(p->second);
			classPos[c->name] = ++placed;
		};
		for (Stmt *s : program) if (s->type == StmtType::CLASS) place(static_cast<ClassStmt *>(s));
		for (auto &kv : classes) { // parents, then the linearisation (before the members: a constructor's fields look at the ancestors)
			CInfo &ci = kv.second;
			ClassStmt *c = ci.decl;
			for (const std::string &pn : c->parents) {
				if (classPos.count(pn) && classPos[pn] > classPos[c->name] && sameFile(written[pn], c)) unsup("a class that inherits a class written later in the file (the VM refuses it)", c->line, c->col);
				if (classes.count(pn)) ci.parents.push_back(&classes[pn]);
				else if (c->parents.size() > 1) unsup("multiple inheritance with a built-in parent", c->line, c->col);
				else if (!isBuiltinErr(pn)) unsup("class inheriting " + pn, c->line, c->col);
				else ci.errRoot = pn;
			}
			if (ci.parents.size() == 1) { ci.parent = c->parents[0]; ci.par = ci.parents[0]; }
		}
		{
			std::vector<CInfo *> byPos;
			byPos.reserve(classes.size());
			for (auto &kv : classes) byPos.push_back(&kv.second);
			std::sort(byPos.begin(), byPos.end(), [&](CInfo *a, CInfo *b) { return classPos[a->name] < classPos[b->name]; });
			for (CInfo *ci : byPos) { // C3, as ClassObject::computeMRO
				std::vector<std::vector<CInfo *>> seqs;
				seqs.reserve(ci->parents.size());
				for (CInfo *p : ci->parents) seqs.push_back(p->mro);
				seqs.push_back(ci->parents);
				ci->mro = {ci};
				for (;;) {
					bool any = false;
					for (auto &q : seqs) if (!q.empty()) any = true;
					if (!any) break;
					CInfo *pick = nullptr;
					for (auto &q : seqs) {
						if (q.empty()) continue;
						CInfo *cand = q[0];
						bool tail = false;
						for (auto &r : seqs) for (size_t i = 1; i < r.size(); i++) if (r[i] == cand) tail = true;
						if (!tail) { pick = cand; break; }
					}
					if (!pick) unsup("inconsistent multiple inheritance order (MROError in the VM)", ci->decl->line, ci->decl->col);
					ci->mro.push_back(pick);
					for (auto &q : seqs) if (!q.empty() && q[0] == pick) q.erase(q.begin());
				}
			}
			// a family: every class connected through parent links to a class with two parents
			std::map<CInfo *, CInfo *> uf;
			std::function<CInfo *(CInfo *)> fnd = [&](CInfo *x) -> CInfo * { return uf[x] == x ? x : (uf[x] = fnd(uf[x])); };
			for (CInfo *ci : byPos) uf[ci] = ci;
			for (CInfo *ci : byPos) for (CInfo *p : ci->parents) uf[fnd(ci)] = fnd(p);
			std::set<CInfo *> famRoots;
			for (CInfo *ci : byPos) if (ci->parents.size() > 1) famRoots.insert(fnd(ci));
			int id = 0;
			for (CInfo *ci : byPos) { ci->fam = famRoots.count(fnd(ci)) > 0; ci->cid = id++; }
		}
		for (auto &kv : classes) {
			CInfo &ci = kv.second;
			ClassStmt *c = ci.decl;
			if (ci.fam) {
				std::set<std::string> roots;
				for (CInfo *x : ci.mro) if (!x->errRoot.empty()) roots.insert(x->errRoot);
				if (roots.size() > 1) unsup("multiple inheritance of two different built-in error types", c->line, c->col);
				if (!roots.empty()) for (CInfo *x : ci.mro) { bool r = false; for (CInfo *y : x->mro) if (!y->errRoot.empty()) r = true; if (!r) unsup("multiple inheritance mixing error and plain classes", c->line, c->col); }
			}
			for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody})
				for (Stmt *m : *body) {
					if (m->type == StmtType::LET) {
						auto *l = static_cast<LetStmt *>(m);
						if (l->name.compare(0, 5, "self.") != 0 && l->name.compare(0, 4, "obj.") != 0 && l->name.find('.') == std::string::npos) l->name = "obj." + l->name; // LT2: a class-level `let X` is the static field `let obj.X` (probed: same VM output)
						if (l->name.compare(0, 4, "obj.") == 0) {
							// a static field: an own slot per class (docs/strict-mode-log-s13.md); the initial value is a literal of a scalar kind
							K sk0 = kindOf(l->sty);
							const bool lstS = l->sty && (isList(sk0) || (sk0 == K::G && l->sty->k == TK::List && l->sty->args.size() == 1 && l->sty->args[0]->k == TK::Str)); // 8G: a flat list, shared by the class and its subclasses (never assigned)
							// a dict of function values written as a literal of string keys and lambdas: nothing in it can raise or run at class definition (a lambda's body runs when it is called)
							bool lamDict = l->value && l->sty && sk0 == K::D && l->sty->k == TK::Dict && l->sty->args.size() == 2 && l->sty->args[1]->k == TK::Func && l->value->type == ExprType::DICT && !static_cast<DictExpr *>(l->value)->items.empty();
							if (lamDict) for (auto &item : static_cast<DictExpr *>(l->value)->items) if (item.first->type != ExprType::STRING || item.second->type != ExprType::LAMBDA || !static_cast<LambdaExpr *>(item.second)->captures.empty() || static_cast<LambdaExpr *>(item.second)->hasCaptures) lamDict = false;
							if (!l->value || !l->sty || bigT(l->sty) || !(sk0 == K::I || sk0 == K::F || sk0 == K::B || sk0 == K::S || lstS || lamDict)) unsup("static field of this type or without a type", l->line, l->col);
							bool lit = true; // a literal, or `-3` / `2 * 5` (constant + - * only: nothing that can raise)
							if (!lamDict) visit(l->value, [&](Expr *x) {
								if (x->type == ExprType::BINARY) { auto op = static_cast<BinExpr *>(x)->op; if (op != TokenType::PLUS && op != TokenType::MINUS && op != TokenType::STAR) lit = false; }
								else if (lstS && x->type == ExprType::LIST) {}
								else if (!(x->type == ExprType::NUMBER || x->type == ExprType::STRING || x->type == ExprType::BOOL)) lit = false;
							});
							if (!lit) unsup("static field initialised by a non-literal", l->line, l->col);
							for (LetStmt *o : ci.statics) if (o->name == l->name) unsup("static field declared twice", l->line, l->col);
							ci.statics.push_back(l);
							continue;
						}
						if (l->name.compare(0, 5, "self.") != 0) unsup("static field " + l->name, l->line, l->col);
						if (!l->sty) unsup("field without a value or a type", l->line, l->col);
						if (!l->value) lateFields.push_back({&ci, l});
						ci.fields.push_back(l);
					} else if (m->type == StmtType::FUNC) {
						auto *f = static_cast<FuncStmt *>(m);
						const std::string &n = f->name;
						if (n.size() > 4 && n.compare(0, 2, "__") == 0 && n.compare(n.size() - 2, 2, "__") == 0 && !allowedMagic(n) && n != "__destruct__") // __destruct__: checkDestructors
							unsup("magic method " + n, f->line, f->col);
						ci.methods.push_back(f);
						if (n == "__construct__") {
							ci.ctors.push_back(f);
							collectCtorFields(ci, f);
						}
					} else
						unsup("class member", m->line, m->col);
				}
		}
		for (auto &kv : classes) // a field the parent already has would be a second C++ member that hides it (the VM has one field)
			for (size_t i = 0; i < kv.second.mro.size(); i++)
				for (LetStmt *l : allFields(*kv.second.mro[i]))
					for (size_t j = i + 1; j < kv.second.mro.size(); j++)
						for (LetStmt *o : allFields(*kv.second.mro[j]))
							if (o->name == l->name) {
								// 8G: the VM has one field of that name: the same type keeps the ancestor's member (the derived `let` is an assignment to it)
								if (!l->sty || !o->sty || cppT(l->sty) != cppT(o->sty) || !kindOnlyScalar(l->sty)) unsup("field " + l->name.substr(5) + " redeclared in a derived class", l->line, l->col);
								dupField.insert(l);
							}
		for (auto &kv : classes) kv.second.depth = (int)kv.second.mro.size() - 1; // depth, order
		for (auto &[ci, l] : lateFields) { // `let self.n: int`: the VM's field holds no value (it prints NoType, and is not None) until the constructor gives it one
			if (!setBeforeRead(*ci, l->name.substr(5))) unsup("field without a value that the constructor may read, or leave, before it has one", l->line, l->col);
			l->value = firstValue(l->sty);
			if (!l->value) unsup("field without a value or a type", l->line, l->col);
			l->value->line = l->line;
			l->value->col = l->col;
		}
		for (auto &kv : classes) classOrder.push_back(&kv.second);
		std::stable_sort(classOrder.begin(), classOrder.end(), [](CInfo *a, CInfo *b) { return a->depth < b->depth; });
		// a derived class runs its parent's field initialisers only through the parent's constructor: that constructor must be reached
		// (probed in docs/strict-mode-log-s5.md) with no constructor among the ancestors the VM runs their field initialisers root first, then the class's own;
		// with a constructor in every ancestor each constructor starts with its own class's initialisers and reaches the parent's through super(); a mixture is not modelled
		for (CInfo *ci : classOrder) {
			if (!ci->par) continue;
			bool any = ancHasCtor(ci), all = true;
			for (size_t xi = 1; xi < ci->mro.size(); xi++) all = all && !ci->mro[xi]->ctors.empty();
			if (!any) {
				for (FuncStmt *f : ci->ctors) {
					bool sup = false;
					visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::METHOD_CALL && x->res && x->res->kind == Resolved::SuperCall) sup = true; });
					if (sup && !isErrC(ci)) unsup("constructor of " + ci->name + " calling super() though no ancestor has a constructor", f->line, f->col);
				}
			} else if (all) {
				int nsk = 0;
				for (FuncStmt *f : ci->ctors)
					if (!topCallsSuperCtor(f)) {
						bool sup = false; // a super().__construct__ call somewhere else in the body is not modelled
						visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::METHOD_CALL && static_cast<MethodCallExpr *>(x)->method == "__construct__" && x->res && x->res->kind == Resolved::SuperCall) sup = true; });
						if (sup) unsup("constructor of " + ci->name + " that does not call super().__construct__ as a statement", f->line, f->col);
						nsk++;
					}
				if (nsk && nsk != (int)ci->ctors.size()) unsup("constructors of " + ci->name + ": some call super().__construct__ and some do not", ci->decl->line, ci->decl->col);
				if (nsk) {
					ci->skipSuper = true;
					for (size_t xi = 1; xi < ci->mro.size(); xi++) trackedOwners.insert(ci->mro[xi]->name);
				}
			} else
				unsup("class " + ci->name + ": some ancestors have a constructor and some do not", ci->decl->line, ci->decl->col);
		}
	}

	// a field read whose type the checker narrowed from `T | None` to T: the field is still a std::optional<T> in the C++ class
bool Emitter::narrowedOpt(GetExpr *g) {
		const SType *ct = g->object->sty ? classOfType(g->object->sty) : nullptr;
		if (!ct || !g->sty || !classes.count(ct->name)) return false;
		for (CInfo *x : classes[ct->name].mro)
			for (LetStmt *l : allFields(*x))
				if (l->name == "self." + g->name || l->name == "obj." + g->name) return l->sty && optInner(l->sty) && !optInner(g->sty) && g->sty->k != TK::Union;
		return false;
	}

	// `C(args)`: a constructor call; a class with no user constructor in an error chain takes the built-in (message, code) ones
Em Emitter::newObject(CInfo &ci, FuncStmt *d, const std::vector<Expr *> &args, int line, int col) {
		auto fa = ci.factories.find(d);
		if (fa == ci.factories.end()) unsup("constructor not found", line, col);
		if (d) { // a private / protected constructor called from outside the class (or a subclass for protected): the VM raises AccessError (S15 n07), not matched
			CInfo *owner = fns[d].cls;
			bool pub = !owner;
			if (owner) for (Stmt *m : owner->decl->publicBody) if (m == d) pub = true;
			if (!pub) {
				bool prot = false;
				for (Stmt *m : owner->decl->protectedBody) if (m == d) prot = true;
				bool ok = false;
				if (cur && cur->cls) for (CInfo *x : cur->cls->mro) if (x == owner && (x == cur->cls || prot)) ok = true;
				if (!ok) unsup("a private or protected constructor called from outside the class", line, col);
			}
		}
		if (d) return bindCall(fns[d], args, line, col, "", fa->second, K::O);
		if (args.empty()) return Em{fa->second + "()", K::O};
		if (!isErrC(&ci) || args.size() > 2) unsup("arguments to a class without a constructor", line, col);
		std::string a = fa->second + "()";
		for (size_t i = 0; i < args.size(); i++) {
			if (args[i]->type == ExprType::BINARY && static_cast<BinExpr *>(args[i])->op == TokenType::COLON) unsup("named argument to an error constructor", line, col);
			Em v = ex(args[i]);
			if (i == 0 && v.k != K::S) unsup("error message that is not a string", line, col);
			if (i == 1 && (v.k != K::I || v.big)) unsup("error code that is not a plain int", line, col);
			a += ", " + v.c;
		}
		return Em{"ys::err_init(" + a + ")", K::O};
	}

// A value of type t that nobody will see (setBeforeRead)
Expr *Emitter::firstValue(TypeP t) {
		Expr *e = nullptr;
		switch (t->k) {
		case TK::Int: e = new NumberExpr(0, false, "0"); break;
		case TK::Float: e = new NumberExpr(0, true, "0.0"); break;
		case TK::Bool: e = new BoolExpr(false); break;
		case TK::Str: e = new StringExpr(""); break;
		case TK::List: e = new ListExpr({}); break;
		case TK::Dict: e = new DictExpr({}); break;
		case TK::Tuple: {
			std::vector<Expr *> parts;
			for (TypeP a : t->args) { parts.push_back(firstValue(a)); if (!parts.back()) return nullptr; }
			if (parts.empty()) return nullptr;
			e = new TupleExpr(parts);
			break;
		}
		case TK::Union: if (!hasMember(t, TK::None)) return nullptr; e = new VarExpr("None"); e->sty = tNone(); return e;
		default: return nullptr;
		}
		e->sty = t;
		return e;
	}
// Every constructor gives the field a value (a statement of its own, not in a block) before anything that runs can read it: until then no code that is reached mentions a field of that name.
bool Emitter::setBeforeRead(CInfo &ci, const std::string &name) {
		if (ci.ctors.empty() || ci.fam) return false;
		std::set<const FuncStmt *> seen; // (a function looked at before: its answer was no, or the search has ended)
		std::function<bool(Expr *)> reads = [&](Expr *x) {
			if (x->type == ExprType::GET) return static_cast<GetExpr *>(x)->name == name || (x->res && x->res->kind == Resolved::BoundMethod);
			if (x->type == ExprType::LAMBDA) return true;
			if (x->type != ExprType::CALL && x->type != ExprType::METHOD_CALL) return false;
			const Resolved *r = x->res;
			if (!r) return !(x->type == ExprType::CALL && static_cast<CallExpr *>(x)->name == "super");
			if (r->kind == Resolved::FunctionValue) return true;
			if (!r->decl) return false;
			std::vector<const FuncStmt *> run{r->decl};
			if (r->kind == Resolved::Method) for (auto &kv : classes) for (const FuncStmt *m : kv.second.methods) if (m->name == r->decl->name) run.push_back(m); // (an override may run)
			if (r->kind == Resolved::Constructor) for (auto &kv : classes) for (LetStmt *l : kv.second.fields) if (l->value && l->name == "self." + name) return true;
			for (const FuncStmt *f : run) {
				if (!seen.insert(f).second) continue;
				bool any = false;
				visitStmts(f->body, [&](Stmt *st) { any = any || st->type == StmtType::FUNC; }, [&](Expr *y) { any = any || reads(y); });
				if (any) return true;
			}
			return false;
		};
		auto quiet = [&](Stmt *st) {
			bool ok = true;
			visitStmt(st, [&](Stmt *x) { if (x->type == StmtType::RETURN || x->type == StmtType::FUNC) ok = false; }, [&](Expr *x) { if (reads(x)) ok = false; });
			return ok;
		};
		auto sets = [&](const FuncStmt *f) {
			for (Stmt *st : f->body) {
				if (st->type == StmtType::ASSIGN) {
					auto *a = static_cast<AssignStmt *>(st);
					auto *g = a->target->type == ExprType::GET ? static_cast<GetExpr *>(a->target) : nullptr;
					if (g && g->name == name && g->object->type == ExprType::VAR && static_cast<VarExpr *>(g->object)->name == "self") {
						bool ok = a->op == TokenType::ASSIGN;
						visit(a->value, [&](Expr *x) { if (reads(x)) ok = false; });
						return ok;
					}
				}
				if (!quiet(st)) return false;
			}
			return false;
		};
		for (const FuncStmt *f : ci.ctors) if (!sets(f)) return false;
		for (auto &kv : classes) {
			CInfo &d = kv.second;
			if (std::find(d.mro.begin(), d.mro.end(), &ci) == d.mro.end()) continue;
			for (const FuncStmt *m : d.methods) if (m->name == "__destruct__") return false; // (a constructor that raises leaves a half built object)
			if (&d == &ci) continue;
			for (const FuncStmt *f : d.ctors) { // the constructor of a derived class starts with super().__construct__(...)
				if (f->body.empty() || f->body[0]->type != StmtType::EXPR) return false;
				Expr *x = static_cast<ExprStmt *>(f->body[0])->expr;
				if (x->type != ExprType::METHOD_CALL || !x->res || x->res->kind != Resolved::SuperCall || static_cast<MethodCallExpr *>(x)->method != "__construct__") return false;
				bool ok = true;
				for (Expr *a : static_cast<MethodCallExpr *>(x)->args) visit(a, [&](Expr *y) { if (reads(y)) ok = false; });
				if (!ok) return false;
			}
		}
		return true;
	}

void Emitter::collectCtorFields(CInfo &ci, FuncStmt *f) {
		// every `let self.x` of the body must be a top-level statement, and nothing may read `self.x` before it
		std::set<std::string> seen;
		std::set<std::string> declared;
		for (Stmt *st : f->body) {
			if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->name.compare(0, 4, "obj.") == 0) unsup("static field declared in a constructor", st->line, st->col);
			if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->name.compare(0, 5, "self.") == 0) {
				auto *l = static_cast<LetStmt *>(st);
				std::string n = l->name.substr(5);
				if (!l->value || !l->sty) unsup("field without a value or a type", l->line, l->col);
				if (declared.count(n) || seen.count(n)) unsup("field " + n + " declared twice or read before its let", l->line, l->col);
				for (auto *x : ci.mro)
					for (LetStmt *o : x->fields) if (o->name == l->name) unsup("field " + n + " declared in the class body and in a constructor", l->line, l->col);
				declared.insert(n);
				visit(l->value, [&](Expr *x) { if (x->type == ExprType::GET && static_cast<GetExpr *>(x)->name == n) seen.insert(n); });
				bool dup = false;
				for (LetStmt *o : ci.cfields) if (o->name == l->name) dup = true;
				if (!dup) ci.cfields.push_back(l);
				continue;
			}
			visitStmt(st, [&](Stmt *x) {
				if (x->type == StmtType::LET && static_cast<LetStmt *>(x)->name.compare(0, 5, "self.") == 0) unsup("let self.x inside a nested block of a constructor", x->line, x->col);
			}, [&](Expr *x) { if (x->type == ExprType::GET) seen.insert(static_cast<GetExpr *>(x)->name); });
		}
	}

// A field exists once the constructor has run its `let`. Read before that, the VM raises AttributeError; the C++ member would hold a default value. collectCtorFields sees a read in the
// constructor itself; here every class is built once on paper (with super() and the overrides of that class) and what the constructor calls with the object is followed.
void Emitter::checkEarlyReads() {
	directWrites(nullptr); // fills wMethods
	for (CInfo *D : classOrder) {
		std::set<std::string> unset; // fields of D that no statement has made so far
		size_t made = 0;
		for (CInfo *c : D->mro) for (LetStmt *l : c->cfields) { unset.insert(l->name.substr(5)); made++; }
		if (made < 1 || D->ctors.empty()) continue;
		auto holds = [&](TypeP t) { // can a value of type t be the object, or hold it?
			std::function<bool(TypeP)> in = [&](TypeP x) {
				if (!x || x->k == TK::Func) return true;
				if (x->k == TK::Class) for (CInfo *c : D->mro) if (c->name == x->name) return true;
				for (TypeP a : x->args) if (in(a)) return true;
				return false;
			};
			return in(t);
		};
		bool escaped = false; // something other than a parameter or `self` may name the object
		std::set<const void *> seen;
		std::map<std::string, Expr *> reads;
		std::vector<const std::vector<Stmt *> *> todo;
		std::vector<const std::vector<Stmt *> *> later; // calls that do not get the object: they matter once it has escaped
		auto add = [&](const FuncStmt *g, bool gets) { if (g) (gets || escaped ? todo : later).push_back(&g->body); };
		auto escape = [&] { if (!escaped) { escaped = true; todo.insert(todo.end(), later.begin(), later.end()); later.clear(); } };
		auto methods = [&](const FuncStmt *d, TypeP recv, bool gets) {
			if (recv && recv->k == TK::Class) for (CInfo *c : D->mro) if (c->name == recv->name) { // the object itself: the methods of D
				for (CInfo *x : D->mro) { bool any = false; for (FuncStmt *f : x->methods) if (f->name == d->name) { add(f, true); any = true; } if (any) break; }
				if (!escaped) return;
			}
			add(d, gets);
			for (const FuncStmt *g : wMethods[d->name]) if (sameTree(g, d)) add(g, gets);
		};
		std::function<void(Expr *)> expr = [&](Expr *x) {
			const Resolved *r = x->res;
			const bool call = x->type == ExprType::CALL, meth = x->type == ExprType::METHOD_CALL;
			if (x->type == ExprType::GET) { auto *g = static_cast<GetExpr *>(x); if (holds(g->object->sty)) reads.emplace(g->name, x); return; }
			if (x->type == ExprType::LAMBDA) { escape(); todo.push_back(&static_cast<LambdaExpr *>(x)->body); return; }
			if (x->type == ExprType::LIST || x->type == ExprType::DICT || x->type == ExprType::SET || x->type == ExprType::TUPLE) { if (x->sty && x->sty->args.size() && holds(x->sty)) escape(); return; }
			if (!r) return;
			static const std::vector<Expr *> none;
			const std::vector<Expr *> &as = call ? static_cast<CallExpr *>(x)->args : meth ? static_cast<MethodCallExpr *>(x)->args : none;
			bool gets = false;
			for (Expr *a : as) if (a->sty && a->sty->k != TK::Func && holds(a->sty)) gets = true;
			switch (r->kind) {
			case Resolved::Builtin: case Resolved::BuiltinMethod: case Resolved::ModuleFunction:
				if (!gets) return;
				if (r->kind != Resolved::Builtin) escape();
				for (auto &m : wMethods) if (isHookName(m.first)) for (const FuncStmt *g : m.second) if (auto f = fns.find(g); f != fns.end() && std::find(D->mro.begin(), D->mro.end(), f->second.cls) != D->mro.end()) add(g, true);
				return;
			case Resolved::Constructor: {
				if (gets) escape();
				auto ci = classes.find(r->owner);
				if (ci != classes.end() && ci->second.ctors.size() && (gets || escaped)) for (CInfo *c : ci->second.mro) if (c != D) for (const FuncStmt *g : c->ctors) add(g, true);
				return;
			}
			case Resolved::SuperCall: if (r->decl && r->name != "__construct__") add(r->decl, true); return;
			case Resolved::EnumMember: case Resolved::BoundMethod: case Resolved::UnboundMethod: return;
			default: {
				if (!r->decl) return;
				TypeP recv = meth ? static_cast<MethodCallExpr *>(x)->object->sty : x->type == ExprType::BINARY && static_cast<BinExpr *>(x)->left ? static_cast<BinExpr *>(x)->left->sty : nullptr;
				if (gets && meth && !holds(recv)) escape(); // `parent.add(self)`: the receiver may keep it
				auto f = fns.find(r->decl);
				if (f != fns.end() && f->second.cls) methods(r->decl, recv, gets || (recv && holds(recv)));
				else add(r->decl, gets);
			}
			}
		};
		auto stored = [&](Stmt *s) { // the object put into a field or an element
			if (s->type == StmtType::ASSIGN) { auto *a = static_cast<AssignStmt *>(s); if (a->target->type != ExprType::VAR && a->value && a->value->sty && holds(a->value->sty)) escape(); }
			if (s->type == StmtType::LET) { auto *l = static_cast<LetStmt *>(s); if (l->name.find('.') != std::string::npos && l->value && l->value->type == ExprType::VAR && static_cast<VarExpr *>(l->value)->name == "self") escape(); }
		};
		auto look = [&](Stmt *top) {
			reads.clear();
			seen.clear();
			auto part = [&](Expr *x) { // (what the constructor reads itself is collectCtorFields' business)
				if (x->type == ExprType::GET) return;
				expr(x);
			};
			visitStmt(top, stored, part);
			while (!todo.empty()) {
				const std::vector<Stmt *> *b = todo.back();
				todo.pop_back();
				if (seen.insert(b).second) visitStmts(*b, stored, expr);
			}
			for (auto &kv : reads) if (unset.count(kv.first)) unsup("field " + kv.first + " of " + D->name + " may be read before its constructor sets it", kv.second->line, kv.second->col);
		};
		std::function<void(const FuncStmt *)> build = [&](const FuncStmt *ctor) {
			for (Stmt *st : ctor->body) {
				if (unset.empty()) return;
				look(st);
				visitStmt(st, [](Stmt *) {}, [&](Expr *x) {
					if (x->type != ExprType::METHOD_CALL || !x->res || x->res->kind != Resolved::SuperCall || static_cast<MethodCallExpr *>(x)->method != "__construct__") return;
					auto f = fns.find(ctor);
					auto at = f == fns.end() ? D->mro.end() : std::find(D->mro.begin(), D->mro.end(), f->second.cls);
					for (auto it = at == D->mro.end() ? at : at + 1; it != D->mro.end(); ++it) if (!(*it)->ctors.empty()) { build(x->res->decl && std::find((*it)->ctors.begin(), (*it)->ctors.end(), x->res->decl) != (*it)->ctors.end() ? x->res->decl : (*it)->ctors[0]); break; }
				});
				if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->name.compare(0, 5, "self.") == 0) unset.erase(static_cast<LetStmt *>(st)->name.substr(5));
			}
		};
		const std::set<std::string> all = unset;
		for (FuncStmt *f : D->ctors) { unset = all; escaped = false; todo.clear(); later.clear(); build(f); }
	}
}

std::vector<std::string> Emitter::staticNames(CInfo *ci) { // every static field visible in ci (declared there or in an ancestor)
		std::vector<std::string> r;
		for (CInfo *x : ci->mro)
			for (LetStmt *l : x->statics) {
				std::string n = l->name.substr(4);
				if (std::find(r.begin(), r.end(), n) == r.end()) r.push_back(n);
			}
		return r;
	}

bool Emitter::staticRefOf(GetExpr *g, StaticRef &r) {
		Expr *o = g->object;
		if (!o->sty) return false;
		if (o->type == ExprType::VAR && o->sty->k == TK::ClassObj) {
			const std::string &vn = static_cast<VarExpr *>(o)->name;
			if (!classes.count(o->sty->name)) return false;
			if (vn == "obj") {
				r.cls = &classes[o->sty->name];
				r.mode = 0;
			} else if (classes.count(vn)) {
				r.cls = &classes[vn];
				r.mode = 1;
			} else return false;
		} else if (const SType *ct = classOfType(o->sty)) {
			if (!classes.count(ct->name)) return false;
			r.cls = &classes[ct->name];
			r.mode = 2;
		} else return false;
		r.decl = staticDecl(r.cls, g->name);
		r.name = g->name;
		return r.decl != nullptr;
	}

	// `cached` (measured in docs/strict-mode-log-s9.md): the key is the list of coerced arguments, equal by type and value (1 and 1.0 differ, -0.0 and 0.0 do not); a hit runs
	// nothing (no frame, no side effects) and returns the stored result; an error is not stored; a lambda keeps one cache per source site. Native only for scalar
	// parameters and scalar (or None) results: a stored list would be returned as the very object.
void Emitter::checkCached(const std::vector<ParamSpec> &ps, TypeP ret, bool method, int line, int col) {
		if (method) unsup("cached method", line, col);
		for (auto &p : ps) {
			K k = kindOf(p.sty);
			bool uk = k == K::U && isScalarUnion(p.sty) && !hasMember(p.sty, TK::List) && !hasMember(p.sty, TK::Dict); // LT8B: a union of scalars is the key as it is (the alternative and the value); a flat list is copied into the key
			if (p.mode == CopyMode::REF || p.isVariadic || p.isKwargs || bigT(p.sty) || !(k == K::I || k == K::F || k == K::B || k == K::S || isList(k) || uk)) unsup("cached function with a parameter of type " + (p.sty ? p.sty->str() : std::string("?")), line, col);
		}
		K r = kindOf(ret);
		if (!(r == K::I || r == K::F || r == K::B || r == K::S || r == K::N || (r == K::U && isScalarUnion(ret) && !hasMember(ret, TK::List) && !hasMember(ret, TK::Dict)))) unsup("cached function returning " + (ret ? ret->str() : std::string("?")), line, col);
	}

	// A `cached` function whose body is only return / let / if over its parameters, its own lets, numbers and bools, with operators and `?:`: no call, loop, output, global, field or
	// assignment. A hit and a miss are then the same to the program (an error in the body is not stored either, so it is raised again on every call), and the lookup costs
	// more than the body: such a function is called directly. (Parameters are scalar here: checkCached.)
// f and everything that can run for it (overrides, hooks, destructors) stores nothing outside its own variables. Other tasks do not matter here
bool Emitter::writesNothing(const FuncStmt *f) {
		const bool ticks = gSpawnTicks;
		if (ticks) { gSpawnTicks = false; std::swap(directW, directWQ); std::swap(totalW, totalWQ); }
		auto fi = fns.find(f);
		const Writes &w = writesOf(f, fi != fns.end() && fi->second.cls);
		const bool none = !w.all && !w.obj && w.t.empty() && w.sub.empty() && w.fields.empty() && w.names.empty() && w.ip.empty() && w.refT.empty();
		if (ticks) { gSpawnTicks = true; std::swap(directW, directWQ); std::swap(totalW, totalWQ); }
		return none;
	}

bool Emitter::deoptPure(const FuncStmt *f) {
		auto m = deoptMemo.find(f);
		if (m != deoptMemo.end()) return m->second != 2;
		deoptMemo[f] = 0;
		directWrites(f); // fills wMethods
		bool ok = !f->isCached && !f->hasCaptures && f->ffiKey.empty() && writesNothing(f);
		for (auto &kv : wMethods) if (isHookName(kv.first) && kv.first != "__display__" && kv.first != "__to_string__") ok = false; // a hook can run without a call in the text (truth tests, comparisons, copies) and may print; __display__ and __to_string__ only run for string(x) of an object, refused below
		// every function that can run for the method d: d and what overrides it
		auto pureMethod = [&](const FuncStmt *d) { for (const FuncStmt *g : wMethods[d->name]) if (sameTree(g, d) && !deoptPure(g)) return false; return deoptPure(d); };
		auto plainArg = [&](Expr *a) { K k = a->sty ? kindOf(a->sty) : K::X; return k == K::I || k == K::F || k == K::B || k == K::S; };
		std::set<std::string> locals;
		for (auto &p : f->params) { if (p.mode == CopyMode::REF || p.isVariadic || p.isKwargs) ok = false; locals.insert(p.name); }
		static const std::set<std::string> okFns = {"length", "abs", "min", "max", "int", "float", "string", "bool"};
		static const std::set<std::string> okMethods = {"length", "contains", "find", "get", "count", "uppered", "lowered", "is_digit", "is_alpha", "is_upper", "is_lower"};
		std::vector<Stmt *> body = f->body;
		visitStmts(body, [&](Stmt *st) {
			switch (st->type) {
			case StmtType::LET: locals.insert(static_cast<LetStmt *>(st)->name); break;
			case StmtType::FOR_EACH: { auto *fe = static_cast<ForEachStmt *>(st); for (auto &n : fe->loopVars) locals.insert(n); for (bool r : fe->isRef) if (r) ok = false; break; }
			case StmtType::FOR: case StmtType::IF: case StmtType::WHILE: case StmtType::DO_WHILE: case StmtType::RETURN: case StmtType::BREAK: case StmtType::CONTINUE: case StmtType::THROW: case StmtType::ASSIGN: case StmtType::EXPR: break;
			default: ok = false;
			}
		}, [&](Expr *) {});
		visitStmts(body, [&](Stmt *st) {
			if (st->type == StmtType::ASSIGN) {
				Expr *t = static_cast<AssignStmt *>(st)->target;
				if (!(t->type == ExprType::VAR && locals.count(static_cast<VarExpr *>(t)->name))) ok = false;
			}
			if (st->type == StmtType::EXPR) { Expr *e = static_cast<ExprStmt *>(st)->expr; if (!e || e->type != ExprType::INC_DEC) ok = false; }
		}, [&](Expr *x) {
			switch (x->type) {
			case ExprType::NUMBER: case ExprType::BOOL: case ExprType::STRING: case ExprType::VAR: case ExprType::TERNARY: case ExprType::LIST: case ExprType::TUPLE: case ExprType::RANGE: case ExprType::GET: break;
			case ExprType::BINARY: if (x->res) ok = false; break;
			case ExprType::INDEX: { auto *ix = static_cast<IndexExpr *>(x); K bk = ix->base->sty ? kindOf(ix->base->sty) : K::X; if (ix->index->type == ExprType::RANGE || ix->index->type == ExprType::SLICE || !(isList(bk) || bk == K::G || bk == K::S || bk == K::LO)) ok = false; break; }
			case ExprType::INC_DEC: { auto *ic = static_cast<IncDecExpr *>(x); if (!(ic->expr->type == ExprType::VAR && locals.count(static_cast<VarExpr *>(ic->expr)->name))) ok = false; break; }
			case ExprType::CALL: {
				auto *c = static_cast<CallExpr *>(x);
				if (!x->res || c->callee) { ok = false; break; }
				if (x->res->kind == Resolved::Builtin) { if (!okFns.count(c->name)) ok = false; if (c->name != "length") for (Expr *a : c->args) if (!plainArg(a)) ok = false; }
				else if (x->res->kind == Resolved::UserFunction && x->res->decl) { if (!deoptPure(x->res->decl)) ok = false; }
				else ok = false;
				break;
			}
			case ExprType::METHOD_CALL: {
				auto *mc = static_cast<MethodCallExpr *>(x);
				if (!x->res) { ok = false; break; }
				if (x->res->kind == Resolved::BuiltinMethod) { if (!okMethods.count(mc->method)) ok = false; }
				else if (x->res->kind == Resolved::Method && x->res->decl) { if (!pureMethod(x->res->decl)) ok = false; }
				else ok = false;
				break;
			}
			default: ok = false;
			}
		});
		deoptMemo[f] = ok ? 1 : 2;
		return ok;
	}

bool Emitter::readsOnly(ForEachStmt *f) {
		std::vector<Stmt *> own; // the body of a comprehension is its expressions
		if (auto cp = compParts.find(f); cp != compParts.end()) for (Expr *x : cp->second) if (x) own.push_back(new ExprStmt(x));
		const std::vector<Stmt *> &body = own.empty() ? f->body : own;
		bool ok = readOnlyBody(body);
		if (ok) visitStmts(body, [](Stmt *) {}, [&](Expr *x) { if (ok && x->sty && hookWrites(x->sty)) ok = false; });
		for (Stmt *s : own) delete s;
		return ok;
	}

// sp15: a loop variable that is a copy of a list / string element may name the element itself while nothing can change the element (or resize the list holding it): the body writes
// no place of the element's type or of the collection's type, calls no user code that writes, takes no `@`, and does not touch the variable except to read it
// a value of type t can be an object, or hold one, with a hook that stores something outside its own variables
bool Emitter::hookWrites(TypeP t) {
		std::set<std::string> cs;
		typeClasses(t, cs);
		if (cs.empty()) return false;
		directWrites(nullptr); // fills wMethods
		for (auto &kv : wMethods) {
			if (!isHookName(kv.first)) continue;
			for (const FuncStmt *h : kv.second) {
				auto fi = fns.find(h);
				if (fi == fns.end() || !fi->second.cls) continue;
				bool rel = false;
				for (const CInfo *b : fi->second.cls->mro) if (cs.count(b->name)) rel = true;
				for (const std::string &n : cs) { auto ci = classes.find(n); if (ci != classes.end()) for (const CInfo *b : ci->second.mro) if (b == fi->second.cls) rel = true; }
				if (rel && !writesNothing(h)) return true;
			}
		}
		return false;
	}

bool Emitter::storesNothing(const FuncStmt *d) { // a method and every one that overrides it
		directWrites(d); // fills wMethods
		for (const FuncStmt *g : wMethods[d->name]) if (sameTree(g, d) && !writesNothing(g)) return false;
		return writesNothing(d);
	}

bool Emitter::cellsStay(ForEachStmt *f, const std::string &var, TypeP et, TypeP coll) {
		const std::vector<Stmt *> &body = f->body;
		bool ok = !gSpawnTicks && loopVarStays(f, var); // (with tasks, another one can run at each turn)
		const std::string te = cppT(et), tc = coll ? cppT(coll) : std::string();
		auto same = [&](const SType *t) { if (!t) return false; std::string c = cppT(t); return c == te || (!tc.empty() && c == tc); };
		std::set<std::string> inner, own; // names the body declares: nothing is known about them here, except that a `let` makes a list of its own (own)
		visitStmts(body, [&](Stmt *st) {
			if (st->type == StmtType::LET) own.insert(static_cast<LetStmt *>(st)->name);
			else if (st->type == StmtType::MULTI_LET) for (auto &n : static_cast<MultiLetStmt *>(st)->names) inner.insert(n);
			else if (st->type == StmtType::FOR_EACH) for (auto &n : static_cast<ForEachStmt *>(st)->loopVars) inner.insert(n);
		}, [](Expr *) {});
		for (const std::string &n : inner) own.erase(n);
		for (const std::string &n : own) inner.insert(n);
		Expr *walked = f->collections.size() == 1 ? f->collections[0] : nullptr;
		Expr *walkedVar = walked && walked->type == ExprType::CALL && static_cast<CallExpr *>(walked)->name == "enumerate" && !static_cast<CallExpr *>(walked)->args.empty() ? static_cast<CallExpr *>(walked)->args[0] : walked; // `enumerate(xs)` walks xs
		if (walkedVar && walkedVar->type != ExprType::VAR) walkedVar = nullptr;
		const bool walkedKnown = walked && (walked->type == ExprType::VAR ? walked->sty && localArg(walked, kindOf(walked->sty)) : walked->type == ExprType::GET || walked->type == ExprType::INDEX);
		auto apart = [&](Expr *x) { // a plain local list that is not the walked one: a C++ object of its own, a change of it leaves the walked list and its elements alone
			if (x->type == ExprType::GET && te != tc && x->sty && cppT(x->sty) == te) return true; // so is the list a field holds (a program that puts such a list into a container is refused), unless it can be the walked one
			if (x->type == ExprType::VAR && own.count(static_cast<VarExpr *>(x)->name) && !find(static_cast<VarExpr *>(x)->name)) return true;
			if (!walkedKnown || x->type != ExprType::VAR || !x->sty) return false;
			const std::string &n = static_cast<VarExpr *>(x)->name;
			return !inner.count(n) && localArg(x, kindOf(x->sty)) && !(walked->type == ExprType::VAR && static_cast<VarExpr *>(walked)->name == n);
		};
		visitStmts(body, [&](Stmt *st) {
			switch (st->type) {
			case StmtType::ASSIGN: { Expr *t = static_cast<AssignStmt *>(st)->target; if (t->type == ExprType::INDEX) { if (same(static_cast<IndexExpr *>(t)->base->sty) && !apart(static_cast<IndexExpr *>(t)->base)) ok = false; } else if (t->type == ExprType::GET) { if (same(t->sty)) ok = false; } else if (t->type != ExprType::VAR || (same(t->sty) && !inner.count(static_cast<VarExpr *>(t)->name) && (!localArg(t, kindOf(t->sty)) || (walkedVar && static_cast<VarExpr *>(walkedVar)->name == static_cast<VarExpr *>(t)->name)))) ok = false; break; } // (a reference gives its element the new value; the walked list itself must not be replaced while it is walked in place)
			case StmtType::LET: case StmtType::MULTI_LET: case StmtType::IF: case StmtType::WHILE: case StmtType::DO_WHILE: case StmtType::FOR: case StmtType::EXPR: case StmtType::RETURN: case StmtType::BREAK: case StmtType::CONTINUE: case StmtType::THROW: break;
			case StmtType::FOR_EACH: for (bool r : static_cast<ForEachStmt *>(st)->isRef) if (r) ok = false; break;
			default: ok = false;
			}
		}, [&](Expr *x) {
			switch (x->type) {
			case ExprType::OWNERSHIP: if (static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF) ok = false; break;
			case ExprType::LAMBDA: case ExprType::SPREAD: ok = false; break;
			case ExprType::INC_DEC: { Expr *t = static_cast<IncDecExpr *>(x)->expr; if (t->type == ExprType::INDEX && same(static_cast<IndexExpr *>(t)->base->sty)) ok = false; break; }
			case ExprType::METHOD_CALL: {
				auto *mc = static_cast<MethodCallExpr *>(x);
				if (!x->res) { ok = false; break; }
				if (x->res->kind == Resolved::BuiltinMethod) { if (same(mc->object->sty) && (aliasMutKind(mc) || x->res->sig.empty()) && !apart(mc->object)) ok = false; }
				else if (x->res->kind == Resolved::Method && x->res->decl) { if (!deoptPure(x->res->decl) && !storesNothing(x->res->decl)) ok = false; }
				else ok = false;
				break;
			}
			case ExprType::CALL: {
				auto *c = static_cast<CallExpr *>(x);
				if (!x->res || c->callee) { ok = false; break; }
				if (x->res->kind == Resolved::Builtin) { for (Expr *a : c->args) if (same(a->sty) && !isPrintFn(c->name) && c->name != "length" && c->name != "string" && c->name != "sum" && c->name != "min" && c->name != "max") ok = false; }
				else if (x->res->kind == Resolved::UserFunction && x->res->decl) { if (!deoptPure(x->res->decl) && !writesNothing(x->res->decl)) ok = false; }
				else ok = false;
				break;
			}
			default: break;
			}
		});
		if (!ok) return false;
		// what the calls of the body store: overrides, hooks (`println(x)` runs __display__) and destructors included
		std::vector<Expr *> xs;
		visitStmts(body, [](Stmt *) {}, [&](Expr *x) { xs.push_back(x); });
		const Eff e = bodyEff(f);
		if (e.all) return false;
		for (auto *set : {&e.t, &e.ip, &e.refT}) for (const std::string &x : *set) if (x.find(te) != std::string::npos || te.find(x) != std::string::npos) return false;
		for (Expr *x : xs) if (x->sty && hookWrites(x->sty)) return false;
		return true;
	}

// `let m := Regex.search(p, s)`, `let p := line.split(",")`: a local list of texts that is only read, as `m[i]` and `length(m)`, needs no cells: `val` becomes the plain vector the library made
bool Emitter::plainTexts(const std::string &name, TypeP t, std::string &val) {
		if (!cur || !cur->f || !letNow || letNow->name != name || !frozenStrs(t)) return false;
		static const std::pair<const char *, const char *> makers[] = {{"ys::strvec(", "("}, {"ys::sm::s_split(", "ys::sm::s_split_plain("}, {"ys::sm::s_split_ws(", "ys::sm::s_split_ws_plain("}};
		size_t at = std::string::npos;
		const std::pair<const char *, const char *> *mk = nullptr;
		for (auto &m : makers) {
			const size_t p = val.find(m.first);
			if (p == std::string::npos) continue;
			if (mk || val.find(m.first, p + 1) != std::string::npos) return false;
			at = p;
			mk = &m;
		}
		if (!mk || !(at == 0 || (val.compare(0, 2, "\001 ") == 0 && at >= 2 && val.compare(at - 2, 2, "; ") == 0))) return false; // the value itself, or the last statement of its block
		size_t end = at + std::strlen(mk->first), depth = 1;
		while (end < val.size() && depth) { // (a text literal is written with its brackets as they are: a literal in the call keeps the list as it was)
			if (val[end] == '"' || val[end] == '\'') { const char q = val[end++]; while (end < val.size() && val[end] != q) end += val[end] == '\\' ? 2 : 1; }
			else if (val[end] == '(') depth++;
			else if (val[end] == ')') depth--;
			end++;
		}
		if (depth || val.substr(std::min(end, val.size())) != (at ? "; })" : "")) return false;
		const std::vector<Stmt *> &body = cur->f->body;
		for (auto &p : cur->f->params) if (p.name == name) return false;
		size_t uses = 0, reads = 0, lets = 0;
		bool ok = true;
		auto isIt = [&](Expr *e) { return e && e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == name; };
		visitStmts(body, [&](Stmt *st) {
			if (st->type == StmtType::FUNC || st->type == StmtType::CLASS) ok = false;
			else if (st->type == StmtType::LET) lets += static_cast<LetStmt *>(st)->name == name;
			else if (st->type == StmtType::MULTI_LET) { for (auto &x : static_cast<MultiLetStmt *>(st)->names) if (x == name) ok = false; }
			else if (st->type == StmtType::FOR_EACH) { for (auto &x : static_cast<ForEachStmt *>(st)->loopVars) if (x == name) ok = false; }
			else if (st->type == StmtType::TRY) { for (auto &c : static_cast<TryStmt *>(st)->catches) if (c.binding == name) ok = false; }
		}, [&](Expr *x) {
			uses += isIt(x);
			if (x->type == ExprType::LAMBDA) {
				auto *l = static_cast<LambdaExpr *>(x);
				for (auto &c : l->captures) if (c.wildcard || c.name == name) ok = false;
				visitStmts(l->body, [](Stmt *) {}, [&](Expr *y) { if (isIt(y)) ok = false; });
			} else if (x->type == ExprType::INDEX) {
				auto *ix = static_cast<IndexExpr *>(x);
				reads += isIt(ix->base) && ix->index->type != ExprType::RANGE && ix->index->type != ExprType::SLICE && ix->index->sty && ix->index->sty->k == TK::Int;
			} else if (x->type == ExprType::CALL) {
				auto *c = static_cast<CallExpr *>(x);
				reads += !c->callee && c->name == "length" && c->args.size() == 1 && isIt(c->args[0]);
			}
		});
		if (!ok || lets != 1 || uses != reads || !nameStays(body, name)) return false;
		val.replace(at, std::strlen(mk->first), mk->second);
		return true;
	}

// the statements give the variable no new value and do not change it in place
bool Emitter::nameStays(const std::vector<Stmt *> &body, const std::string &var) {
		if (reassigns(body, var) || capWritten(body).count(var)) return false;
		if (!mutatedNames(body).count(var)) return true;
		bool ok = true;
		auto no = [&](Expr *e) {
			while (e && (e->type == ExprType::INDEX || e->type == ExprType::GET)) e = e->type == ExprType::INDEX ? static_cast<IndexExpr *>(e)->base : static_cast<GetExpr *>(e)->object;
			if (e && e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == var) ok = false;
		};
		visitStmts(body, [&](Stmt *s) {
			if (s->type == StmtType::ASSIGN) no(static_cast<AssignStmt *>(s)->target);
			else if (s->type == StmtType::DELETE) no(static_cast<DeleteStmt *>(s)->target);
			else if (s->type == StmtType::MULTI_ASSIGN) for (Expr *t : static_cast<MultiAssignStmt *>(s)->targets) no(t);
			else if (s->type == StmtType::FOR_EACH) {
				auto *g = static_cast<ForEachStmt *>(s);
				if (std::find(g->isRef.begin(), g->isRef.end(), true) != g->isRef.end()) for (Expr *c : g->collections) no(c);
			}
		}, [&](Expr *x) {
			if (x->type == ExprType::METHOD_CALL) { // (a string method that gives a new string only reads, and so does a built-in method of a list, dict or set that does not change it)
				auto *m = static_cast<MethodCallExpr *>(x);
				const TK k = m->object->sty ? m->object->sty->k : TK::Class;
				const bool reads = k == TK::Str ? !strInPlaceMethod(m->method) : (k == TK::List || k == TK::Dict || k == TK::Set) && m->res && m->res->kind == Resolved::BuiltinMethod && !m->res->sig.empty() && !aliasMutKind(m);
				if (!reads) no(m->object);
			} else if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF) no(static_cast<OwnershipExpr *>(x)->expr);
			else if (x->type == ExprType::INC_DEC) no(static_cast<IncDecExpr *>(x)->expr);
			else if (x->type == ExprType::CALL && x->res && x->res->decl) {
				auto *c = static_cast<CallExpr *>(x);
				for (size_t i = 0; i < c->args.size() && i < x->res->decl->params.size(); i++) if (x->res->decl->params[i].mode == CopyMode::REF) no(c->args[i]);
			}
		});
		return ok;
	}

// A round may hold the cell of its element in place of a copy of the value: nothing changes what such a cell holds (a tuple never changes, a string does not while no string of
// the program is changed in place; a store into the list puts another cell there). Not with tasks: the counts of the cells are plain numbers.
bool Emitter::holdsCell(ForEachStmt *f, const std::string &var, TypeP et) {
		return !gSpawnTicks && frozenCell(et) && holdsPart(f, var);
	}
bool Emitter::frozenCell(TypeP et) { // strFrozen: no text and no value of a mixed type is changed in place, and nothing refers to one
		const K k = et ? kindOf(et) : K::X;
		return k == K::T || (strFrozen && ((k == K::S && et->k == TK::Str) || k == K::U));
	}
// `let v = xs[i]`, `let v = xs.pop()` (the copy `val`): v can name the value inside the cell when nothing in the function changes v: the cell, "" when it needs a copy
std::string Emitter::letCell(const std::string &name, TypeP sty, const std::string &val) {
		std::string cell = cellIn(val);
		if (cell.empty() && strFrozen && sty && sty->k == TK::List && sty->args.size() == 1 && sty->args[0]->k == TK::Str) cell = cellIn(inCall(val, "ys::ctag(")); // the const mark of a text says only that it may not be changed in place
		if (const std::string in = inCall(val, "("); cell.empty() && !inCall(in, "*ys::dat(").empty()) cell = in.substr(1); // `(*ys::dat(d, k))`, the value of a dict
		return cell.empty() || gSpawnTicks || !cur || !cur->f || !(frozenCell(sty) || letRow(name, sty)) || !localStays(name) ? "" : cell;
	}
// `let row = rows[i]`, `let xs = d[k]`: nothing that the rest of the block runs changes a list, dict or set in place that could be the one in the cell (the rule of `for const row in rows`)
bool Emitter::letRow(const std::string &name, TypeP sty) {
		if (getenv("YS_NO_BORROW") || !proofsOn || !letNow || letNow->name != name || !letNow->value || letNow->value->type != ExprType::INDEX || blkPos.empty() || !sty) return false;
		auto *ix = static_cast<IndexExpr *>(letNow->value);
		const std::vector<Stmt *> &ss = *blkPos.back().first;
		const size_t at = blkPos.back().second;
		if (at >= ss.size() || ss[at] != letNow || !ix->sty || !ix->base->sty || !ix->index || ix->index->type == ExprType::RANGE || ix->index->type == ExprType::SLICE) return false;
		const K bk = kindOf(ix->base->sty);
		if (!heldKind(kindOf(sty)) || (bk != K::G && bk != K::D) || cppT(sty) != cppT(ix->sty)) return false;
		auto *f = new ForEachStmt({name}, {ix->base}, std::vector<Stmt *>(ss.begin() + at + 1, ss.end())); // (kept: what is known about statements is keyed by address)
		f->varStys = {sty};
		f->line = letNow->line;
		f->col = letNow->col;
		return cellsStay(f, name, sty, ix->base->sty);
	}
// the local can name a value that stays: nothing gives it another value or changes it in place, no closure mentions it, and it is not handed back whole
bool Emitter::localStays(const std::string &name) {
		const std::vector<Stmt *> &body = cur->f->body;
		std::set<std::string> inner; // what the closures of the function mention
		bool returned = false; // `return v`: a variable of its own is built where the caller wants the result
		visitStmts(body, [&](Stmt *s) {
			if (s->type == StmtType::FUNC) usedNames(static_cast<FuncStmt *>(s)->body, inner);
			else if (s->type == StmtType::RETURN) { Expr *v = static_cast<ReturnStmt *>(s)->value; if (v && v->type == ExprType::VAR && static_cast<VarExpr *>(v)->name == name) returned = true; }
		}, [&](Expr *x) { if (x->type == ExprType::LAMBDA) usedNames(static_cast<LambdaExpr *>(x)->body, inner); });
		return !returned && !inner.count(name) && nameStays(body, name);
	}
// no statement of the program writes a field of this name after the constructor made it (`let self.f = v` once): a text in it stays what it is as long as its object lives
bool Emitter::fieldFixed(const std::string &field) {
		if (!fieldsSetDone) {
			fieldsSetDone = true;
			auto root = [&](Expr *t) { // every field on the way to what is written: `o.f = v`, `o.f[0] = v`, `o.f.g = v`
				for (; t; t = t->type == ExprType::INDEX ? static_cast<IndexExpr *>(t)->base : t->type == ExprType::GET ? static_cast<GetExpr *>(t)->object : nullptr)
					if (t->type == ExprType::GET) fieldsSet.insert(static_cast<GetExpr *>(t)->name);
			};
			std::function<void(const std::vector<Stmt *> &)> scan = [&](const std::vector<Stmt *> &body) {
				std::set<std::string> made; // the fields this body makes: a second `let self.f` of a constructor is a write
				visitStmts(body, [&](Stmt *s) {
					switch (s->type) {
					case StmtType::ASSIGN: root(static_cast<AssignStmt *>(s)->target); break;
					case StmtType::MULTI_ASSIGN: for (Expr *t : static_cast<MultiAssignStmt *>(s)->targets) root(t); break;
					case StmtType::DELETE: root(static_cast<DeleteStmt *>(s)->target); break;
					case StmtType::LET: { const std::string &n = static_cast<LetStmt *>(s)->name; const size_t dot = n.find('.'); if (dot != std::string::npos && !made.insert(n).second) fieldsSet.insert(n.substr(dot + 1)); break; }
					case StmtType::FUNC: scan(static_cast<FuncStmt *>(s)->body); break;
					default: break;
					}
				}, [&](Expr *x) {
					if (x->type == ExprType::LAMBDA) scan(static_cast<LambdaExpr *>(x)->body);
					else if (x->type == ExprType::INC_DEC) root(static_cast<IncDecExpr *>(x)->expr);
					else if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF) root(static_cast<OwnershipExpr *>(x)->expr);
					else if (x->type == ExprType::METHOD_CALL && static_cast<MethodCallExpr *>(x)->method == "__construct__") { // a constructor that runs again: only as `super().__construct__(..)` it makes the fields for the first time
						Expr *o = static_cast<MethodCallExpr *>(x)->object;
						if (!(o->type == ExprType::CALL && static_cast<CallExpr *>(o)->name == "super") && !(o->type == ExprType::VAR && static_cast<VarExpr *>(o)->name == "super")) fieldsSet.insert("*");
					}
				});
			};
			for (auto &kv : fns) scan(kv.first->body);
			scan(*progPtr);
			for (auto &m : mods) scan(m.program);
		}
		return !fieldsSet.count("*") && !fieldsSet.count(field);
	}
// `x` = `<object>.f`, its C++ text `c` = `<obj>->f`, where f is a text or a value of a mixed type that nobody writes: whoever holds the object can name the field itself and needs no copy.
// Not when somebody could see that the object lives longer: a destructor, a weak field, tasks.
bool Emitter::heldField(Expr *x, const std::string &c, std::string &obj, std::string &field) {
		if (!x || x->type != ExprType::GET || !x->sty || gSpawnTicks || !strFrozen || !cur || !cur->f || cur->f->name == "__construct__") return false;
		const K k = kindOf(x->sty);
		if (!((k == K::S && x->sty->k == TK::Str) || k == K::U)) return false;
		auto *g = static_cast<GetExpr *>(x);
		const SType *oc = g->object->sty ? classOfType(g->object->sty) : nullptr;
		if (!oc || !classes.count(oc->name) || kindOf(g->object->sty) != K::O || objCpp(oc->name).compare(0, 7, "ys::op<") != 0 || !fieldFixed(g->name) || trackedF(g->object->sty, g->name)) return false;
		if (!dtorClasses.empty() || !weakFamily.empty()) return false;
		const std::string tail = "->" + FLD(g->name) + fsfx(g->name, x->sty);
		if (c.size() <= tail.size() || c.compare(c.size() - tail.size(), tail.size(), tail) != 0 || c.find('\001') != std::string::npos) return false;
		obj = c.substr(0, c.size() - tail.size());
		int depth = 0; // one expression: nothing outside brackets that binds weaker than `->`
		for (size_t i = 0; i < obj.size(); i++) {
			if (obj[i] == '"' || obj[i] == '\'') return false;
			if (obj[i] == '(' || obj[i] == '[') depth++;
			else if (obj[i] == ')' || obj[i] == ']') depth--;
			else if (depth == 0 && (obj[i] == ' ' || obj[i] == '*' || obj[i] == '!' || obj[i] == '?')) return false;
		}
		field = tail;
		return depth == 0;
	}
// the cell `r` that a list takes for x: a new one that would hold a copy of what another cell holds is that other cell (no one can tell them apart); a value made by a call is built inside the cell
std::string Emitter::cellFor(Expr *x, TypeP et, const std::string &r) {
		const std::string T = cppT(et), head = "ys::mkc<" + T + ">(";
		if (r.compare(0, head.size(), head) != 0 || r.back() != ')' || !cur || !cur->f) return r;
		const std::string v = r.substr(head.size(), r.size() - head.size() - 1);
		if (!gSpawnTicks && frozenCell(et) && x->sty && cppT(x->sty) == T) {
			if (x->type == ExprType::VAR) if (VarInfo *vi = find(static_cast<VarExpr *>(x)->name); vi && !vi->held.empty() && v == vi->cpp) return vi->held;
			const std::string cell = cellIn(v);
			if (!cell.empty()) return "ys::Cp<" + T + ">(" + cell + ")";
		}
		if (kindOf(et) != K::U || !cellIn(v).empty() || v.find('(') == std::string::npos) return r;
		const std::string made = inCall(v, T + "(");
		return !made.empty() ? "ys::mkcell<" + T + ">(" + made + ")" : "ys::mkf<" + T + ">([&]() -> " + T + " { return " + v + "; })";
	}
bool Emitter::holdsPart(ForEachStmt *f, const std::string &var) { // the variable can name a value that nothing else changes: the body only reads it, and no function that may outlive the round uses it
		bool fn = false;
		visitStmts(f->body, [&](Stmt *s) { if (s->type == StmtType::FUNC) fn = true; }, [&](Expr *x) { if (x->type == ExprType::LAMBDA) fn = true; });
		return !fn && loopVarStays(f, var);
	}

// cellsStay for `for i, x in enumerate(xs)`, also as part of a comprehension
bool Emitter::partsStay(ForEachStmt *f, TypeP et, TypeP coll) {
		auto cp = compParts.find(f);
		if (cp == compParts.end()) return cellsStay(f, f->loopVars.back(), et, coll);
		std::vector<Stmt *> own;
		for (Expr *x : cp->second) if (x) own.push_back(new ExprStmt(x));
		own.swap(f->body);
		const bool ok = cellsStay(f, f->loopVars.back(), et, coll);
		own.swap(f->body);
		for (Stmt *s : own) delete s;
		return ok;
	}

bool Emitter::cachedIsPure(FuncStmt *f) {
		std::set<std::string> names;
		bool ok = true;
		for (auto &p : f->params) { names.insert(p.name); K k = kindOf(p.sty); if (k != K::I && k != K::B) ok = false; } // a float key: -0.0 and 0.0 are one entry, the result of the first call would be returned for both
		visitStmts(f->body, [&](Stmt *s) {
			if (s->type == StmtType::LET) names.insert(static_cast<LetStmt *>(s)->name);
			else if (s->type == StmtType::WHILE) { rng::Halving h; if (!rng::halving(static_cast<WhileStmt *>(s), h)) ok = false; } // at most 63 turns, mostly none (rng::Facts::halve)
			else if (s->type == StmtType::ASSIGN) { if (static_cast<AssignStmt *>(s)->target->type != ExprType::VAR) ok = false; }
			else if (s->type != StmtType::RETURN && s->type != StmtType::IF && s->type != StmtType::EXPR) ok = false;
		}, [&](Expr *e) {
			switch (e->type) {
			case ExprType::NUMBER: case ExprType::BOOL: case ExprType::BINARY: case ExprType::TERNARY: case ExprType::INC_DEC: break;
			case ExprType::VAR: if (!names.count(static_cast<VarExpr *>(e)->name)) ok = false; break;
			default: ok = false;
			}
		});
		return ok;
	}

	// the memo table type for these parameters and result, and the code that wraps an already emitted body `inner` (the text of a function that returns R)
std::string Emitter::memoWrap(const std::vector<ParamSpec> &ps, K ret, TypeP retTy, const std::string &inner, const std::string &I, bool lam) {
		std::string keyT, key, R = ret == K::N ? "void" : cppK(ret, retTy), V = ret == K::N ? "char" : bigT(retTy) ? "ys::Num" : R;
		for (size_t i = 0; i < ps.size(); i++) {
			K k = kindOf(ps[i].sty);
			bool boxedP = k == K::S && (lam || boxedNames.count(ps[i].name));
			keyT += (i ? ", " : "") + (isList(k) || k == K::U ? cppT(ps[i].sty) : std::string(k == K::I ? "long long" : k == K::F ? "double" : k == K::B ? "bool" : "std::string"));
			key += (i ? ", " : "") + (boxedP ? PN(ps[i].name) : VN(ps[i].name));
		}
		std::string o = I + "static ys::CallMemo<" + V + (keyT.empty() ? "" : ", ") + keyT + "> _memo;\n";
		o += I + "auto _key = std::make_tuple(" + key + ");\n";
		o += I + "if (const " + V + " *_hit = _memo.find(_key)) return " + (ret == K::N ? std::string() : bigT(retTy) ? "ys::num_I(*_hit)" : "*_hit") + ";\n";
		if (ret == K::N) return o + I + "[&]() -> void {\n" + inner + I + "}();\n" + I + "_memo.put(_key, 0);\n";
		o += I + R + " _r = [&]() -> " + R + " {\n" + inner + I + "}();\n";
		o += I + "_memo.put(_key, " + (bigT(retTy) ? "ys::Num(ys::clone(_r))" : "_r") + ");\n" + I + "return _r;\n";
		return o;
	}

bool Emitter::plainParamElem(const FuncStmt *f, Expr *v) {
		if (v->type != ExprType::INDEX) return false;
		auto *ix = static_cast<IndexExpr *>(v);
		if (ix->base->type != ExprType::VAR || ix->index->type == ExprType::RANGE || ix->index->type == ExprType::SLICE) return false;
		for (auto &p : f->params) if (p.name == static_cast<VarExpr *>(ix->base)->name) {
			K k = kindOf(p.sty);
			return p.mode != CopyMode::REF && !p.isVariadic && !p.isKwargs && (k == K::LI || k == K::LF || k == K::LB) && !bigT(p.sty);
		}
		return false;
	}

bool Emitter::returnsAtRef(const FuncStmt *f) {
		bool at = false;
		visitStmts(f->body, [&](Stmt *st) {
			if (st->type != StmtType::RETURN || !static_cast<ReturnStmt *>(st)->value) return;
			Expr *v = static_cast<ReturnStmt *>(st)->value;
			if (v->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(v)->mode == CopyMode::REF) at = true;
		}, [](Expr *) {});
		return at;
	}

	// `return @self.field` / `return self.items[i]` of a method, `return @g` of a global variable: the result is a C++ reference (and sets the flags in fi); false when
	// the function does not have one of those shapes in every `return`
bool Emitter::returnsMemberOrGlobal(FnInfo &fi) {
		FuncStmt *f = fi.f;
		K rk = fi.ret;
		if (!(rk == K::I || rk == K::F || rk == K::B || rk == K::LI || rk == K::LF || rk == K::LB) || bigT(f->retSty) || f->isCached) return false;
		for (auto &p : f->params) if (p.mode == CopyMode::REF || bigT(p.sty)) return false;
		bool any = false, fld = true, glob = true, lam = false;
		visitStmts(f->body, [&](Stmt *st) {
			if (st->type == StmtType::FUNC) lam = true;
			if (st->type != StmtType::RETURN) return;
			auto *rs = static_cast<ReturnStmt *>(st);
			if (!rs->value) { fld = glob = false; return; }
			any = true;
			Expr *v = rs->value;
			if (v->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(v)->mode == CopyMode::REF) v = static_cast<OwnershipExpr *>(v)->expr;
			bool isFld = false, isGlob = false;
			if (fi.cls) {
				if (v->type == ExprType::INDEX) fi.retFldElem = true;
				Expr *fe = v;
				bool elem = false;
				if (fe->type == ExprType::INDEX && static_cast<IndexExpr *>(fe)->index->type != ExprType::RANGE && static_cast<IndexExpr *>(fe)->index->type != ExprType::SLICE) { fe = static_cast<IndexExpr *>(fe)->base; elem = true; }
				if (fe->type == ExprType::GET && static_cast<GetExpr *>(fe)->object->type == ExprType::VAR && static_cast<VarExpr *>(static_cast<GetExpr *>(fe)->object)->name == "self") {
					for (LetStmt *l : allFields(*fi.cls)) if (l->name == "self." + static_cast<GetExpr *>(fe)->name || l->name == "obj." + static_cast<GetExpr *>(fe)->name) {
						K fk = kindOf(l->sty);
						if (!bigT(l->sty) && (elem ? (fk == K::LI || fk == K::LF || fk == K::LB) && elemOf(fk) == rk : fk == rk && cppK(fk, l->sty) == cppK(rk, fi.retTy))) isFld = true;
					}
				}
			} else if (v->type == ExprType::VAR) {
				const std::string &g = static_cast<VarExpr *>(v)->name;
				bool shadow = false;
				for (auto &p : f->params) if (p.name == g) shadow = true;
				visitStmts(f->body, [&](Stmt *x) {
					if (x->type == StmtType::LET && static_cast<LetStmt *>(x)->name == g) shadow = true;
					if (x->type == StmtType::FOR_EACH) for (auto &n : static_cast<ForEachStmt *>(x)->loopVars) if (n == g) shadow = true;
				}, [](Expr *) {});
				LetStmt *decl = nullptr;
				int cnt = 0;
				if (progRef && mods.empty()) for (Stmt *t : *progRef) if (t->type == StmtType::LET && static_cast<LetStmt *>(t)->name == g) { decl = static_cast<LetStmt *>(t); cnt++; }
				if (!shadow && cnt == 1 && decl->sty && !bigT(decl->sty) && !constNames.count(g) && kindOf(decl->sty) == rk && cppK(rk, decl->sty) == cppK(rk, fi.retTy)) isGlob = true;
			}
			fld = fld && isFld;
			glob = glob && isGlob;
		}, [&](Expr *x) { if (x->type == ExprType::LAMBDA) lam = true; });
		if (!any || lam || (!fld && !glob)) return false;
		if (fi.cls && (fi.isCtor || fi.cls->fam)) return false;
		fi.retRef = true;
		fi.retFld = fld;
		fi.retGlob = glob;
		return true;
	}

// An override must have the C++ signature of the method it overrides, but each body decides by itself whether it owns a parameter (`std::string line`) or only reads it
// (`const std::string &line`): where they differ, all take the reference and the owners make their copy. (Without this the base method ran, silently.)
void Emitter::sameParams() {
		std::map<std::string, std::vector<FnInfo *>> groups;
		for (auto &kv : fns) if (kv.second.isVirtual) groups[kv.second.cpp].push_back(&kv.second);
		for (auto &kv : groups) {
			const std::vector<FnInfo *> &g = kv.second;
			for (size_t i = 0; i < g[0]->decls.size(); i++) {
				auto type = [&](const FnInfo *m) { return m->decls[i].substr(0, m->decls[i].size() - m->argNames[i].size()); };
				const FnInfo *ref = nullptr;
				bool same = true;
				for (const FnInfo *m : g) { same = same && type(m) == type(g[0]); if (type(m).back() == '&') ref = m; }
				if (same) continue;
				const std::string want = type(ref);
				for (FnInfo *m : g) {
					if (type(m) == want) continue;
					const ParamSpec &p = m->f->params[i];
					if (want != "const " + type(m) + "&") unsup("overrides of " + m->f->name + " that take the parameter " + p.name + " in different ways", m->f->line, m->f->col);
					m->argNames[i] = PN(p.name);
					m->decls[i] = want + PN(p.name);
					m->copyIn[i] = true;
					m->bref[i] = ref->bref[i];
					m->cref[i] = ref->cref[i];
				}
			}
			for (FnInfo *m : g) {
				m->params.clear();
				for (size_t i = 0; i < m->decls.size(); i++) m->params += (i ? ", " : "") + m->decls[i];
			}
		}
	}

void Emitter::prepFn(FnInfo &fi) {
		BoxScope boxScope(*this, fi.f); // D221
		FuncStmt *f = fi.f;
		if (f->isCached) checkCached(f->params, f->retSty, !!fi.cls, f->line, f->col);
		if ((f->returnsRef || returnsAtRef(f)) && returnsMemberOrGlobal(fi)) {} // handled: retRef / retFld / retGlob are set
		else { // S23: `return @p` / `return p` of a reference parameter gives the caller its variable; `return <local>` raises OwnershipError when it runs
			bool atRet = false, paramRet = false, other = false, globElem = false;
			visitStmts(f->body, [&](Stmt *st) {
				if (st->type != StmtType::RETURN || !static_cast<ReturnStmt *>(st)->value) return;
				Expr *v = static_cast<ReturnStmt *>(st)->value;
				bool at = v->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(v)->mode == CopyMode::REF;
				if (at) { atRet = true; v = static_cast<OwnershipExpr *>(v)->expr; }
				bool isP = false;
				if (v->type == ExprType::VAR) for (auto &p : f->params) if (p.name == static_cast<VarExpr *>(v)->name && p.mode == CopyMode::REF) isP = true;
				if (isP) paramRet = true;
				else if (at && globalElemRet(f, v)) globElem = true; // S25
				else if (plainParamElem(f, v)) { if (!at) other = true; } // `return @p[i]` of a by-value list parameter: the VM hands back a reference into the callee copy, dead at once (ruling 4); 8D: the emitter raises
				else if (v->type != ExprType::VAR && (f->returnsRef || at)) other = true;
			}, [](Expr *) {});
			if ((f->returnsRef || atRet) && !fi.cls && !f->isCached && !paramRet) { // S24
				int pi = -1;
				bool allElem = true, any = false;
				visitStmts(f->body, [&](Stmt *st) {
					if (st->type != StmtType::RETURN || !static_cast<ReturnStmt *>(st)->value) return;
					any = true;
					Expr *v = static_cast<ReturnStmt *>(st)->value;
					if (v->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(v)->mode == CopyMode::REF) v = static_cast<OwnershipExpr *>(v)->expr;
					if (v->type != ExprType::INDEX || static_cast<IndexExpr *>(v)->base->type != ExprType::VAR || static_cast<IndexExpr *>(v)->index->type == ExprType::RANGE || static_cast<IndexExpr *>(v)->index->type == ExprType::SLICE) { allElem = false; return; }
					const std::string &bn = static_cast<VarExpr *>(static_cast<IndexExpr *>(v)->base)->name;
					int q = -1;
					for (size_t i = 0; i < f->params.size(); i++) if (f->params[i].name == bn && f->params[i].mode == CopyMode::REF && !f->params[i].isVariadic && !f->params[i].isKwargs) q = (int)i;
					if (q < 0 || (pi >= 0 && pi != q)) allElem = false; else pi = q;
				}, [](Expr *) {});
				K rk = fi.ret;
				if (any && allElem && pi >= 0 && (rk == K::I || rk == K::F || rk == K::B) && !bigT(f->retSty)) {
					K lk = kindOf(f->params[pi].sty);
					bool innocent = (lk == K::LI || lk == K::LF || lk == K::LB) && !bigT(f->params[pi].sty) && growSafeBody(f->body, f->params[pi].name, "", f->body);
					bool lam = false;
					visitStmts(f->body, [&](Stmt *st) { if (st->type == StmtType::FUNC) lam = true; }, [&](Expr *x) { if (x->type == ExprType::LAMBDA) lam = true; });
					if (innocent && !lam && elemOf(lk) == rk) fi.retElem = pi;
				}
			}
			if (fi.retElem >= 0) { /* handled: the function returns a value, a second one the slot */ }
			else if (f->returnsRef || atRet) {
				K rk = fi.ret;
				if (fi.cls || f->isCached || other || !(rk == K::I || rk == K::F || rk == K::B || rk == K::S || rk == K::LI || rk == K::LF || rk == K::LB) || bigT(f->retSty)) unsup("function returning a reference", f->line, f->col);
				fi.retRef = paramRet || globElem;
				if (globElem && paramRet) unsup("function returning a reference to a parameter and a global element", f->line, f->col);
				if (globElem && (rk == K::S || rk == K::LI || rk == K::LF || rk == K::LB || rk == K::B)) unsup("function returning a reference into a global list of this type", f->line, f->col);
			}
		}
		auto mut = mutatedNames(f->body);
		capBox = capBoxScan(f->body);
		for (size_t i = 0; i < f->params.size(); i++) {
			const ParamSpec &p = f->params[i];
			if (i) fi.params += ", ";
			std::string decl = paramDecl(p, mut, f->line, f->col);
			bool objBorrow = false;
			if ((decl.compare(0, 7, "ys::op<") == 0 || decl.compare(0, 9, "ys::held<") == 0) && decl == cppK(K::O, p.sty) + " " + VN(p.name) && objParamBorrowed(f, fi, i)) { decl = "const " + cppK(K::O, p.sty) + " &" + VN(p.name); objBorrow = true; } // speed/objects 2
			const bool take = fi.isCtor && !objBorrow && takesOver(f, p) && decl == "const " + cppK(kindOf(p.sty), p.sty) + " &" + VN(p.name);
			if (take) decl = "ys::Take<" + cppK(kindOf(p.sty), p.sty) + "> " + VN(p.name);
			fi.params += decl;
			fi.decls.push_back(decl);
			fi.copyIn.push_back(false);
			fi.bref.push_back(take || (p.mode != CopyMode::REF && decl.compare(0, 6, "const ") == 0 && decl.find(" &" + VN(p.name)) != std::string::npos));
			fi.cref.push_back(fi.bref.back() && (objBorrow || isCellKind(kindOf(p.sty))));
			bool boxed = isCellKind(kindOf(p.sty)) && boxedNames.count(p.name) && p.mode != CopyMode::REF;
			fi.argNames.push_back((boxed || bigT(p.sty) || capBoxParam(p) ? PN(p.name) : VN(p.name)));
		}
		capBox.clear();
	}

	// the VM marks the inner lists / strings / objects of a const container const when the container is copied (a `let d = l`, an argument, a result, a list
	// literal that holds `l[0]`): a change through the copy raises ConstError. The native copy shares the cells and allows it. Not matched: refused (S15, n25)
bool Emitter::cellType(TypeP t) {
		if (!t) return false;
		if (isStackArray(t)) return false; // a matrix is held inline (D191): its rows are values, not shared cells
		auto cell = [](TypeP a) { return a && !libValT(a) && !fileUnionT(a) && (a->k == TK::List || a->k == TK::Dict || a->k == TK::Set || a->k == TK::Str || (a->k == TK::Class && kindOf(a) != K::HD) || a->k == TK::Vector || a->k == TK::Union); };
		if (t->k == TK::List) return !t->args.empty() && cell(t->args[0]);
		if (t->k == TK::Dict) return t->args.size() > 1 && cell(t->args[1]);
		return false;
	}

bool Emitter::constCell(Expr *x) {
		if (!x) return false;
		if (x->type == ExprType::OWNERSHIP) return false;
		if (x->type == ExprType::VAR) return constNames.count(static_cast<VarExpr *>(x)->name) && cellType(x->sty);
		return false;
	}

void Emitter::checkConstAlias(const std::vector<Stmt *> &program) {
		std::vector<FuncStmt *> all;
		for (Stmt *st : program) {
			if (st->type == StmtType::FUNC) all.push_back(static_cast<FuncStmt *>(st));
			else if (st->type == StmtType::CLASS) {
				auto *c = static_cast<ClassStmt *>(st);
				for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody})
					for (Stmt *ms : *body) if (ms->type == StmtType::FUNC) all.push_back(static_cast<FuncStmt *>(ms));
			}
		}
		auto bad = [&](Expr *x) { unsup("a const list / dict of lists, strings or objects copied (the VM marks its inner values const)", x->line, x->col); };
		// D217: only what the checker calls a const source counts (the name set is program-wide: another function's `let const out` must not refuse this `out`)
		auto chk = [&](Expr *x) {
			if (x && x->type == ExprType::BINARY && static_cast<BinExpr *>(x)->op == TokenType::COLON) x = static_cast<BinExpr *>(x)->right; // `%name = value`
			if (constCell(x) && gConstSrc.count(x)) bad(x);
		};
		// a whole container that is returned, bound or assigned gets marked elements (ctagCont); a flat one cannot carry them
		auto chkV = [&](Expr *x) { if (srcCont(x) && !taggedCont(x->sty) && !flatNoMark(x->sty)) bad(x); };
		// a `const` parameter marks what it gets const by itself: a const list and a plain one behave the same in the function (VM: tests/strict/native/const_arg_const_param)
		auto constParam = [](Expr *call, size_t i, Expr *a) {
			const FuncStmt *d = call->res ? call->res->decl : nullptr;
			if (!d) return false;
			if (a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON) {
				Expr *n = static_cast<BinExpr *>(a)->left;
				for (i = 0; n->type == ExprType::STRING && i < d->params.size() && d->params[i].name != static_cast<StringExpr *>(n)->val;) i++;
			}
			for (size_t k = 0; k <= i && k < d->params.size(); k++) if (d->params[k].isVariadic || d->params[k].isKwargs) return false;
			return i < d->params.size() && d->params[i].isConst && d->params[i].mode == CopyMode::SHALLOW;
		};
		auto userCall = [](Expr *call) { return call->res && call->res->decl && call->res->kind != Resolved::Builtin; }; // D217: bindCall marks (argMarks) or the callee only reads
		// a C++ library, Json and Csv get VM values made from the arguments: nothing that goes on in the program shares them. (A module function that returns
		// a container could hand its argument back: not covered.)
		auto libReads = [](const MethodCallExpr *m) {
			TypeP o = m->object->sty, r = m->sty;
			if (!o) return false;
			if (libClassType(o)) return true;
			if (o->k != TK::Module && o->k != TK::ClassObj) return false;
			const std::string top = o->name.substr(0, o->name.find('.'));
			if (top != "Json" && top != "Csv" && !strictLibrary(top)) return false;
			return r && (r->k == TK::None || r->k == TK::Bool || r->k == TK::Int || r->k == TK::Float || r->k == TK::Str || r->k == TK::Class);
		};
		std::set<const Expr *> onlyRead; // `for i, w in enumerate(words)`: the loop holds copies of the strings (or const names), as in `for w in words`: nothing carries the mark
		auto scan = [&](const std::vector<Stmt *> &body) {
			visitStmts(body, [&](Stmt *st) {
				if (st->type != StmtType::FOR_EACH) return;
				auto *fe = static_cast<ForEachStmt *>(st);
				const bool allConst = loopReads(fe), anyRef = std::find(fe->isRef.begin(), fe->isRef.end(), true) != fe->isRef.end();
				for (Expr *c : fe->collections) {
					if (c->type != ExprType::CALL || (c->res && c->res->decl)) continue;
					auto *ce = static_cast<CallExpr *>(c);
					if (ce->name != "enumerate" && ce->name != "zip") continue;
					bool strs = !anyRef;
					for (Expr *a : ce->args) if (constCell(a)) strs = strs && a->sty && a->sty->k == TK::List && a->sty->args[0]->k == TK::Str;
					if (strs || allConst || (ce->name == "enumerate" && loopCarries(fe))) onlyRead.insert(c); // (a loop that marks its own elements: forEach)
				}
			}, [](Expr *) {});
			visitStmts(body, [&](Stmt *st) {
				if (st->type == StmtType::LET) chkV(static_cast<LetStmt *>(st)->value);
				else if (st->type == StmtType::ASSIGN) chkV(static_cast<AssignStmt *>(st)->value);
				else if (st->type == StmtType::RETURN) chkV(static_cast<ReturnStmt *>(st)->value);
			}, [&](Expr *x) {
				if (x->type == ExprType::CALL) {
					const std::string &n = static_cast<CallExpr *>(x)->name;
					if (CallExpr *in = static_cast<CallExpr *>(x)->spawnInner) { // `spawn f(xs)`: a const parameter only reads
						for (size_t i = 0; i < in->args.size(); i++) if (!constParam(in, i, in->args[i])) chk(in->args[i]);
					} else if (!onlyRead.count(x) && !isPrintFn(n) && n != "len" && n != "length" && n != "typeof" && n != "str" && n != "string")
						for (size_t i = 0; i < static_cast<CallExpr *>(x)->args.size(); i++) { Expr *a = static_cast<CallExpr *>(x)->args[i]; if (!constParam(x, i, a) && !userCall(x)) chk(a); }
				} else if (x->type == ExprType::METHOD_CALL) {
					auto *m = static_cast<MethodCallExpr *>(x);
					// Task.each / map / fold only read their list, and a string element reaches the function as a value: nothing is copied that would need the const bit
					const bool taskReads = m->object->type == ExprType::VAR && !m->object->sty && static_cast<VarExpr *>(m->object)->name == "Task" && (m->method == "each" || m->method == "map" || m->method == "fold") &&
						!m->args.empty() && m->args[0]->sty && m->args[0]->sty->k == TK::List && !m->args[0]->sty->args.empty() && m->args[0]->sty->args[0]->k == TK::Str;
					for (size_t i = taskReads ? 1 : 0; i < m->args.size(); i++) if (!constParam(x, i, m->args[i]) && !userCall(x) && !libReads(m)) chk(m->args[i]);
				} else if (x->type == ExprType::LIST) {
					for (Expr *a : static_cast<ListExpr *>(x)->elements) {
						chk(a);
						if (!constTags && a->type == ExprType::INDEX && constCell(static_cast<IndexExpr *>(a)->base)) bad(a); // D190: with const views the element keeps the const bit
					}
				}
			});
		};
		scan(program);
		for (FuncStmt *f : all) scan(f->body);
	}

void Emitter::computeStrFrozen(const std::vector<Stmt *> &program) { // D221
		strFrozen = true;
		strCallMut = false;
		strAnyInPlace = false;
		// string variables stored into a field (`h.a = u`, `let self.a = a`): the VM stores the very cell (probed), so an in-place change of the variable shows in the field
		std::set<std::string> fieldFed; // the whole program
		std::map<const Stmt *, std::set<std::string>> unitFed; // per function or method (nested functions and lambdas included): a by-value parameter or local holds a cell of its own, so a name fed to a field in another function is another variable
		std::set<std::string> *fedTo = &fieldFed;
		std::function<void(const std::vector<Stmt *> &)> feed = [&](const std::vector<Stmt *> &body) {
			visitStmts(body, [&](Stmt *st) {
				if (st->type == StmtType::FUNC) feed(static_cast<FuncStmt *>(st)->body);
				else if (st->type == StmtType::CLASS) { auto *c = static_cast<ClassStmt *>(st); for (auto *bd : {&c->publicBody, &c->privateBody, &c->protectedBody}) feed(*bd); }
				else if (st->type == StmtType::ASSIGN) { auto *a = static_cast<AssignStmt *>(st); if (a->target->type == ExprType::GET && a->value && a->value->type == ExprType::VAR) fedTo->insert(static_cast<VarExpr *>(a->value)->name); }
				else if (st->type == StmtType::LET) { auto *l = static_cast<LetStmt *>(st); if (l->name.find('.') != std::string::npos && l->value && l->value->type == ExprType::VAR) fedTo->insert(static_cast<VarExpr *>(l->value)->name); }
			}, [&](Expr *x) { if (x->type == ExprType::LAMBDA) feed(static_cast<LambdaExpr *>(x)->body); });
		};
		feed(program);
		std::set<std::string> globals; // names that functions share: the top-level and class-level variables
		auto unitsOf = [&](const std::vector<Stmt *> &ss, const std::function<void(FuncStmt *)> &fn) {
			for (Stmt *st : ss) {
				if (st->type == StmtType::FUNC) fn(static_cast<FuncStmt *>(st));
				else if (st->type == StmtType::CLASS) { auto *c = static_cast<ClassStmt *>(st); for (auto *bd : {&c->publicBody, &c->privateBody, &c->protectedBody}) for (Stmt *m : *bd) if (m->type == StmtType::FUNC) fn(static_cast<FuncStmt *>(m)); }
			}
		};
		unitsOf(program, [&](FuncStmt *f) { fedTo = &unitFed[f]; feed(f->body); });
		fedTo = &fieldFed;
		auto addGlobals = [&](const std::vector<Stmt *> &ss) { visitStmts(ss, [&](Stmt *st) { if (st->type == StmtType::LET) globals.insert(static_cast<LetStmt *>(st)->name); else if (st->type == StmtType::MULTI_LET) for (auto &n : static_cast<MultiLetStmt *>(st)->names) globals.insert(n); }, [](Expr *) {}); };
		addGlobals(program);
		for (Stmt *st : program) if (st->type == StmtType::CLASS) { auto *c = static_cast<ClassStmt *>(st); for (auto *bd : {&c->publicBody, &c->privateBody, &c->protectedBody}) addGlobals(*bd); }
		const std::set<std::string> *curFed = nullptr; // the unit being scanned (null: outside any function: the whole program's set)
		// a `@` parameter of a string type: the call may leave out the `@` (`f(l[0])`), the callee changes the caller's cell in place (`up(r.body)` with `up(@s: str)`)
		auto refStrParam = [&](const std::vector<ParamSpec> &ps) {
			for (const ParamSpec &q : ps)
				if (q.mode == CopyMode::REF && (!q.sty || q.sty->k == TK::Str || q.sty->k == TK::Union || q.sty->k == TK::Any || q.sty->k == TK::Invalid)) strFrozen = false;
		};
		std::set<const FuncStmt *> refStrFns;
		std::set<std::string> refStrNames;
		bool refUsedAsValue = false;
		auto refStrSig = [](const FuncStmt *fs) {
			for (const ParamSpec &q : fs->params) if (q.mode == CopyMode::REF && (!q.sty || q.sty->k == TK::Str || q.sty->k == TK::Union || q.sty->k == TK::Any || q.sty->k == TK::Invalid)) return true;
			return false;
		};
		std::function<void(const std::vector<Stmt *> &)> collectRef = [&](const std::vector<Stmt *> &body) { // every function and method first: one used as a value before its definition is seen too
			visitStmts(body, [&](Stmt *st) {
				if (st->type == StmtType::FUNC) { auto *fs = static_cast<FuncStmt *>(st); if (refStrSig(fs)) { refStrFns.insert(fs); refStrNames.insert(fs->name); } collectRef(fs->body); }
				else if (st->type == StmtType::CLASS) { auto *c = static_cast<ClassStmt *>(st); for (auto *bd : {&c->publicBody, &c->privateBody, &c->protectedBody}) collectRef(*bd); }
			}, [&](Expr *x) { if (x->type == ExprType::LAMBDA) collectRef(static_cast<LambdaExpr *>(x)->body); });
		};
		std::vector<std::pair<Expr *, const std::set<std::string> *>> refCalls;
		std::set<const Expr *> judged; // arguments of a method with an `@s: str` parameter
		collectRef(program);
		std::function<void(const std::vector<Stmt *> &)> scan = [&](const std::vector<Stmt *> &body) {
			visitStmts(body, [&](Stmt *st) {
				switch (st->type) {
				case StmtType::FUNC: {
					const std::set<std::string> *saved = curFed;
					if (!curFed) curFed = &unitFed[st];
					scan(static_cast<FuncStmt *>(st)->body);
					curFed = saved;
					break;
				}
				case StmtType::CLASS: { auto *c = static_cast<ClassStmt *>(st); for (auto *bd : {&c->publicBody, &c->privateBody, &c->protectedBody}) scan(*bd); break; }
				case StmtType::ASSIGN: {
					auto *a = static_cast<AssignStmt *>(st);
					Expr *t = a->target;
					if (t->type == ExprType::INDEX && static_cast<IndexExpr *>(t)->base->sty && static_cast<IndexExpr *>(t)->base->sty->k == TK::Str) strFrozen = false, strAnyInPlace = true; // s[i] = c
					if (a->op != TokenType::ASSIGN && t->type == ExprType::INDEX && (!t->sty || t->sty->k == TK::Str || t->sty->k == TK::Union)) strFrozen = false; // xs[i] += s (a field's `+=` is probed to leave the lists that held its string alone)
					break;
				}
				case StmtType::FOR_EACH: { // `for @s in xs`: a change of s is one of the element (a reference to an object or a container can only reach a text by the forms looked at here)
					auto *f = static_cast<ForEachStmt *>(st);
					for (size_t i = 0; i < f->isRef.size(); i++) {
						TypeP t = i < f->varStys.size() ? f->varStys[i] : nullptr;
						if (f->isRef[i] && (!t || !(t->k == TK::Class || t->k == TK::Int || t->k == TK::Float || t->k == TK::Bool || t->k == TK::List || t->k == TK::Dict))) strFrozen = false;
					}
					break;
				}
				default: break;
				}
			}, [&](Expr *x) {
				if (x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL) refCalls.push_back({x, curFed});
				if (x->type == ExprType::METHOD_CALL && x->res && x->res->decl && refStrFns.count(x->res->decl)) for (Expr *a : static_cast<MethodCallExpr *>(x)->args) judged.insert(a); // `o.render(@out)`: with refCalls below
				if (x->type == ExprType::LAMBDA) { refStrParam(static_cast<LambdaExpr *>(x)->params); scan(static_cast<LambdaExpr *>(x)->body); }
				else if ((x->type == ExprType::VAR && refStrNames.count(static_cast<VarExpr *>(x)->name)) || (x->type == ExprType::GET && refStrNames.count(static_cast<GetExpr *>(x)->name))) refUsedAsValue = true; // a function with an `@s: str` parameter used as a value: its calls cannot be seen

				else if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF) {
					TypeP t = x->sty ? x->sty : static_cast<OwnershipExpr *>(x)->expr->sty;
					if ((!t || t->k == TK::Str || t->k == TK::Union) && !judged.count(x)) strFrozen = false;
				}
				else if (x->type == ExprType::METHOD_CALL) { // the string methods that work in place (the rows of `# ---- strings` in strict_sigs.cpp before the non-mutating twins)
					auto *m = static_cast<MethodCallExpr *>(x);
					ExprType ot = m->object->type; // only a variable, an element or a field has a cell something else can share: `($s).trim()` and `f(x).upper()` change a temporary
					bool shareable = ot == ExprType::INDEX || ot == ExprType::GET || (ot == ExprType::VAR && (boxedAll.count(static_cast<VarExpr *>(m->object)->name) || (curFed ? curFed->count(static_cast<VarExpr *>(m->object)->name) || (globals.count(static_cast<VarExpr *>(m->object)->name) && fieldFed.count(static_cast<VarExpr *>(m->object)->name)) : fieldFed.count(static_cast<VarExpr *>(m->object)->name)))); // a variable that no list element or field is put together with (the boxed analysis) has a cell of its own
					if ((!m->object->sty || m->object->sty->k == TK::Str || m->object->sty->k == TK::Union) && strInPlaceMethod(m->method)) {
						strAnyInPlace = true;
						if (ot == ExprType::CALL || ot == ExprType::METHOD_CALL) strCallMut = true;
						if (shareable) strFrozen = false;
					}
				}
			});
		};
		scan(program);
		if (refUsedAsValue) strFrozen = false;
		for (const FuncStmt *fs : refStrFns) // inside the function the parameter's cell must be its own, too
			for (const ParamSpec &q : fs->params)
				if (q.mode == CopyMode::REF && (boxedAll.count(q.name) || unitFed[fs].count(q.name) || fieldFed.count(q.name))) strFrozen = false;
		for (auto &rc : refCalls) { // every call of a function with an `@s: str` parameter: the argument must be a variable whose cell nothing else holds
			Expr *x = rc.first;
			const std::vector<Expr *> &args = x->type == ExprType::CALL ? static_cast<CallExpr *>(x)->args : static_cast<MethodCallExpr *>(x)->args;
			const FuncStmt *d = x->res ? x->res->decl : nullptr;
			if (!d) { if (x->res && x->res->atRunTime) for (auto *f : refStrFns) if (f->name == x->res->name) strFrozen = false; continue; }
			if (!refStrSig(d)) continue;
			{ // a declaration the scan may not have seen (an instance of a generic), or named arguments (`f(%s=@a)`): the position of an argument is not its parameter's
				bool named = false;
				for (Expr *a : args) if (a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON) named = true;
				if (named || !refStrFns.count(d)) { strFrozen = false; continue; }
			}
			for (size_t i = 0; i < d->params.size() && i < args.size(); i++) {
				const ParamSpec &q = d->params[i];
				if (!(q.mode == CopyMode::REF && (!q.sty || q.sty->k == TK::Str || q.sty->k == TK::Union || q.sty->k == TK::Any || q.sty->k == TK::Invalid))) continue;
				Expr *a = args[i];
				if (a->type == ExprType::OWNERSHIP) a = static_cast<OwnershipExpr *>(a)->expr;
				bool own = false;
				if (a->type == ExprType::VAR) {
					const std::string &n = static_cast<VarExpr *>(a)->name;
					own = !boxedAll.count(n) && !(rc.second ? rc.second->count(n) || (globals.count(n) && fieldFed.count(n)) : fieldFed.count(n));
				}
				if (!own) strFrozen = false;
			}
		}
		// a dict[K, str] copy holds the VM's very value strings (probed: `let ee = dd`, a by-value parameter, a comprehension), so an in-place string method on `dd[k]` shows in the copy.
		// The native dict holds its own std::string per value; the sharing is not modelled: refuse a program that does both (an edit of a dict value in place, and a non-fresh dict of this type handed on)
		auto dictStrT = [](TypeP t) {
			if (!t || t->k != TK::Dict || t->args.size() != 2) return false;
			TypeP v = t->args[1];
			if (v->k == TK::Str) return true;
			if (v->k == TK::Union) for (TypeP a : v->args) if (a->k == TK::Str) return true;
			return false;
		};
		MethodCallExpr *dictEdit = nullptr;
		bool dictShared = false;
		auto shares = [&](Expr *x) { return x && dictStrT(x->sty) && x->type != ExprType::DICT && !(x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::DEEP); };
		std::function<void(const std::vector<Stmt *> &)> scanD = [&](const std::vector<Stmt *> &body) {
			visitStmts(body, [&](Stmt *st) {
				switch (st->type) {
				case StmtType::FUNC: scanD(static_cast<FuncStmt *>(st)->body); break;
				case StmtType::CLASS: { auto *c = static_cast<ClassStmt *>(st); for (auto *bd : {&c->publicBody, &c->privateBody, &c->protectedBody}) scanD(*bd); break; }
				case StmtType::LET: if (shares(static_cast<LetStmt *>(st)->value)) dictShared = true; break;
				case StmtType::ASSIGN: if (shares(static_cast<AssignStmt *>(st)->value)) dictShared = true; break;
				case StmtType::RETURN: if (shares(static_cast<ReturnStmt *>(st)->value)) dictShared = true; break;
				default: break;
				}
			}, [&](Expr *x) {
				if (x->type == ExprType::LAMBDA) scanD(static_cast<LambdaExpr *>(x)->body);
				else if (x->type == ExprType::COMPREHENSION) { if (dictStrT(x->sty)) dictShared = true; }
				else if (x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL) {
					if (!x->res || (x->res->kind == Resolved::Builtin && !(x->type == ExprType::CALL && static_cast<CallExpr *>(x)->name == "dict" && dictStrT(x->sty)))) return; // `dict(dd)` is a copy too
					for (Expr *a : x->type == ExprType::CALL ? static_cast<CallExpr *>(x)->args : static_cast<MethodCallExpr *>(x)->args) if (shares(a)) dictShared = true;
					if (x->type == ExprType::METHOD_CALL && static_cast<MethodCallExpr *>(x)->method == "copy" && dictStrT(x->sty)) dictShared = true;
				}
				else if (x->type == ExprType::LIST || x->type == ExprType::TUPLE || x->type == ExprType::SET) {
					for (Expr *a : x->type == ExprType::LIST ? static_cast<ListExpr *>(x)->elements : x->type == ExprType::TUPLE ? static_cast<TupleExpr *>(x)->elements : static_cast<SetExpr *>(x)->elements) if (shares(a)) dictShared = true;
				}
				if (x->type == ExprType::METHOD_CALL && !dictEdit) {
					auto *m = static_cast<MethodCallExpr *>(x);
					if (m->object->type == ExprType::INDEX && dictStrT(static_cast<IndexExpr *>(m->object)->base->sty) && m->object->sty && (m->object->sty->k == TK::Str || m->object->sty->k == TK::Union) && strInPlaceMethod(m->method)) dictEdit = m;
				}
			});
		};
		scanD(program);
		if (dictEdit && dictShared) unsup("a string of a dict changed in place while a copy of a dict of this type exists (the VM shares the value strings between the copies; the native dict does not)", dictEdit->line, dictEdit->col);
	}

void Emitter::enterFnConsts(const FuncStmt *f) { // D221
		fnConstSet.clear();
		std::function<void(const std::vector<Stmt *> &)> scan = [&](const std::vector<Stmt *> &body) {
			visitStmts(body, [&](Stmt *st) { if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->isConst) fnConstSet.insert(static_cast<LetStmt *>(st)->name); },
				[&](Expr *x) { if (x->type == ExprType::LAMBDA) scan(static_cast<LambdaExpr *>(x)->body); });
		};
		if (f) scan(f->body);
		fnConsts = f ? &fnConstSet : nullptr;
	}

void Emitter::computeConsts(const std::vector<Stmt *> &program) {
		auto scan = [&](const std::vector<Stmt *> &body) { visitStmts(body, [&](Stmt *st) { if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->isConst) constNames.insert(static_cast<LetStmt *>(st)->name); }, [](Expr *) {}); };
		scan(program);
		globalConsts = constNames; // D221: what the top level declares (before any function body is scanned)
		for (Stmt *st : program) {
			if (st->type == StmtType::FUNC) scan(static_cast<FuncStmt *>(st)->body);
			else if (st->type == StmtType::CLASS) {
				auto *c = static_cast<ClassStmt *>(st);
				for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody})
					for (Stmt *ms : *body) if (ms->type == StmtType::FUNC) scan(static_cast<FuncStmt *>(ms)->body);
			}
		}
	}

void Emitter::computeBinds(const std::vector<Stmt *> &program) {
		auto add = [&](const std::string &nm, bool c, bool l, bool odd) { auto &b = binds[nm]; b.n++; b.isConst = c; b.locked = l; if (odd) b.odd = true; };
		auto scan = [&](const std::vector<Stmt *> &body) {
			visitStmts(body, [&](Stmt *st) {
				if (st->type == StmtType::LET) { auto *l = static_cast<LetStmt *>(st); add(l->name, l->isConst, l->isLocked, false); if (l->isConst && l->value && l->value->type == ExprType::STRING) constStrs[l->name] = static_cast<StringExpr *>(l->value)->val; }
				else if (st->type == StmtType::MULTI_LET) { auto *m = static_cast<MultiLetStmt *>(st); for (size_t i = 0; i < m->names.size(); i++) add(m->names[i], i < m->isConsts.size() && m->isConsts[i], m->isLocked, false); }
				else if (st->type == StmtType::FOR_EACH) { for (auto &v : static_cast<ForEachStmt *>(st)->loopVars) add(v, false, false, false); }
				else if (st->type == StmtType::TRY) { for (auto &c : static_cast<TryStmt *>(st)->catches) if (!c.binding.empty()) add(c.binding, false, false, true); }
			}, [&](Expr *x) {
				if (x->type == ExprType::LAMBDA) anyLambda = true;
				if (x->type == ExprType::COMPREHENSION) anyLambda = true;
			});
		};
		scan(program);
		auto params = [&](FuncStmt *f) { for (auto &p : f->params) add(p.name, false, true, false); };
		for (Stmt *st : program) {
			if (st->type == StmtType::FUNC) { params(static_cast<FuncStmt *>(st)); scan(static_cast<FuncStmt *>(st)->body); }
			else if (st->type == StmtType::CLASS) {
				auto *c = static_cast<ClassStmt *>(st);
				for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody})
					for (Stmt *ms : *body) if (ms->type == StmtType::FUNC) { params(static_cast<FuncStmt *>(ms)); scan(static_cast<FuncStmt *>(ms)->body); }
			}
		}
	}

	// generics v5 (5a): a returned value the VM shares with a list (an element of a list of cells, a variable held in a cell, the shared result of another twin)
bool Emitter::twinShared(Expr *rv) {
		if (!rv) return false;
		if (rv->type == ExprType::INDEX) { auto *ix = static_cast<IndexExpr *>(rv); return ix->index->type != ExprType::RANGE && ix->index->type != ExprType::SLICE && ix->base->sty && kindOf(ix->base->sty) == K::G; }
		if (rv->type == ExprType::VAR) return boxedNames.count(static_cast<VarExpr *>(rv)->name) > 0;
		if ((rv->type == ExprType::CALL && rv->res && rv->res->kind == Resolved::UserFunction) || (rv->type == ExprType::METHOD_CALL && rv->res && rv->res->kind == Resolved::Method)) { auto it = fns.find(rv->res->decl); return it != fns.end() && it->second.cellTwin; }
		if (rv->type == ExprType::TERNARY) return twinShared(static_cast<TernaryExpr *>(rv)->trueBranch) || twinShared(static_cast<TernaryExpr *>(rv)->falseBranch);
		if (rv->type == ExprType::BINARY) { auto *b = static_cast<BinExpr *>(rv); return (b->op == TokenType::AND || b->op == TokenType::OR) && !b->bar && b->left && (twinShared(b->left) || twinShared(b->right)); }
		return false;
	}

	// the C++ call of the cell twin of `c`'s function or method (a ys::Cp<T>): the same argument binding as the value call, another name
std::string Emitter::twinCell(Expr *e, const WCtx &w) {
		FnInfo &fi = fns[e->res->decl];
		if (e->type == ExprType::METHOD_CALL) {
			auto *m = static_cast<MethodCallExpr *>(e);
			for (auto *a : m->args) if (a->type == ExprType::SPREAD || (a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON)) unsup("a method call whose result the VM shares, with a spread or named argument", m->line, m->col);
			for (size_t i = 0; i < m->args.size() && i < fi.f->params.size(); i++) if (fi.f->params[i].mode == CopyMode::REF) unsup("a method call whose result the VM shares, with a reference parameter", m->line, m->col);
			if (!classOfType(m->object->sty) || mayBeNull(m->object)) unsup("a method call whose result the VM shares, on this receiver", m->line, m->col);
			std::string recv = objRef(m->object), const_;
			if (constTags && w.on) { // a part of `self` that a const object hands out is const
				bool own = false, other = false;
				visitStmts(fi.f->body, [&](Stmt *st) {
					if (st->type != StmtType::RETURN) return;
					Expr *r = static_cast<ReturnStmt *>(st)->value;
					while (r && (r->type == ExprType::GET || r->type == ExprType::INDEX)) r = r->type == ExprType::GET ? static_cast<GetExpr *>(r)->object : static_cast<IndexExpr *>(r)->base;
					(r && isSelf(r) ? own : other) = true;
				}, [](Expr *) {});
				if (own && other) unsup("a change of what a method hands out: a part of `self` or another value (the VM raises only for a part of a const object)", w.line, w.col);
				if (own && simpleObj(m->object)) const_ = constOf(m->object, recv);
				else if (own) { // (the receiver is computed: the test comes before the call)
					const WCtx wsv = wctx;
					wctx = w;
					recv = guardObj(m->object, 'g', m->method, m->line, m->col);
					wctx = wsv;
				}
			}
			std::string call = bindCall(fi, m->args, m->line, m->col, recv, fi.cpp + (fi.cellTwin ? "__cell" : "__ref"), fi.ret).c;
			if (!const_.empty()) { // the VM raises at the write, once the method has run
				const std::string msg = w.index ? "Cannot modify a const value" : "Cannot call mutating method '" + w.method + "' on const object";
				call = "ys::wchk(" + call + ", " + const_ + ", " + quote(msg) + ", " + std::to_string(w.line) + ", " + std::to_string(w.col) + ")";
			}
			return call;
		}
		auto *c = static_cast<CallExpr *>(e);
		if (c->callee || rebound.count(fi.f->name)) unsup("a generic call whose result the VM shares, through a function value", c->line, c->col);
		for (size_t i = 0; i < c->modes.size() && i < c->args.size(); i++) if (c->modes[i] != CopyMode::SHALLOW) unsup("a generic call whose result the VM shares, with an @ or $ argument", c->line, c->col);
		for (auto *a : c->args) if (a->type == ExprType::SPREAD) unsup("a generic call whose result the VM shares, with a spread argument", c->line, c->col);
		for (size_t i = 0; i < c->args.size() && i < fi.f->params.size(); i++) if (fi.f->params[i].mode == CopyMode::REF) unsup("a generic call whose result the VM shares, with a reference parameter", c->line, c->col);
		return bindCall(fi, c->args, c->line, c->col, "", fi.cpp + "__cell", fi.ret).c;
	}

std::string Emitter::twinBind(Expr *e, const std::string &vc) {
		const WCtx w = twinW;
		twinW = WCtx{};
		if (Expr *tc = twinCallOf(e, false)) {
			std::string call = twinCell(tc, w);
			if (fns[tc->res->decl].refTwin) return "auto &" + vc + " = " + call + "; ";
			std::string cn = tmp();
			return "auto " + cn + " = " + call + "; auto &" + vc + " = *" + cn + "; ";
		}
		std::string cn = tmp();
		const WCtx sv = twinCur;
		twinCur = w;
		const std::string h = handle(e, e->sty);
		twinCur = sv;
		return "auto " + cn + " = " + h + "; auto &" + vc + " = *" + cn + "; ";
	}

void Emitter::computeRisky(const std::vector<Stmt *> &program) {
		allRisky = false; // N6: the program is closed (main + every module are in `program`), so every caller is scanned below; the old "a module's callers are unknown" is gone
		std::vector<Stmt *> bodies;
		for (Stmt *st : program) {
			if (st->type == StmtType::FUNC) for (Stmt *b : static_cast<FuncStmt *>(st)->body) bodies.push_back(b);
			else if (st->type == StmtType::CLASS) {
				auto *c = static_cast<ClassStmt *>(st);
				for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody})
					for (Stmt *ms : *body) {
						if (ms->type == StmtType::FUNC) for (Stmt *b : static_cast<FuncStmt *>(ms)->body) bodies.push_back(b);
						else bodies.push_back(ms);
					}
			} else bodies.push_back(st);
		}
		auto mark = [&](Expr *e) {
			if (e && e->type == ExprType::CALL) riskyResults.insert(static_cast<CallExpr *>(e)->name);
			else if (e && e->type == ExprType::METHOD_CALL) riskyResults.insert(static_cast<MethodCallExpr *>(e)->method);
		};
		auto keep = [&](Expr *e) { if (e && (e->type == ExprType::CALL || e->type == ExprType::METHOD_CALL)) twinKept.insert(e); mark(e); }; // a position that keeps the very object (a receiver, an index base and a field owner are handled where they are emitted)
		visitStmts(bodies, [&](Stmt *st) {
			switch (st->type) {
			// generics 2: `let v := f()` and `v = f()` of a plain variable copy the value in the VM (measured: a later change of v does not reach the list the result came from), so a
			// result that only goes there is not shared; what keeps the very object is a list element, a receiver, an index base, a returned call, a field or element target
			case StmtType::LET: break;
			case StmtType::ASSIGN: if (static_cast<AssignStmt *>(st)->target && static_cast<AssignStmt *>(st)->target->type != ExprType::VAR) keep(static_cast<AssignStmt *>(st)->value); break;
			case StmtType::RETURN: keep(static_cast<ReturnStmt *>(st)->value); break;
			case StmtType::MULTI_LET: break;
			case StmtType::MULTI_ASSIGN: for (auto *v : static_cast<MultiAssignStmt *>(st)->values) keep(v); break;
			default: break;
			}
		}, [&](Expr *x) {
			switch (x->type) {
			case ExprType::LIST: for (auto *p : static_cast<ListExpr *>(x)->elements) keep(p); break; // (a twin call as a list element is taken as a cell by handle())
			case ExprType::METHOD_CALL: keep(static_cast<MethodCallExpr *>(x)->object); break;
			case ExprType::INDEX: keep(static_cast<IndexExpr *>(x)->base); break;
			case ExprType::GET: mark(static_cast<GetExpr *>(x)->object); break;
			case ExprType::OWNERSHIP: mark(static_cast<OwnershipExpr *>(x)->expr); break;
			case ExprType::DICT: for (auto &kv : static_cast<DictExpr *>(x)->items) keep(kv.second); break; // generics v5.1: a dict value is the object itself
			case ExprType::TERNARY: keep(static_cast<TernaryExpr *>(x)->trueBranch); keep(static_cast<TernaryExpr *>(x)->falseBranch); break;
			case ExprType::COMPREHENSION: keep(static_cast<CompExpr *>(x)->expression); break;
			case ExprType::BINARY: { auto *b = static_cast<BinExpr *>(x); bool lg = b->op == TokenType::AND || b->op == TokenType::OR; if (lg) { keep(b->left); keep(b->right); } else { mark(b->left); mark(b->right); } break; } // `and` / `or` yield an operand itself
			default: break;
			}
		});
	}

// built-in methods that only read their receiver (`upper`, `strip` and the like are in place in the VM: they change the object)
static const std::set<std::string> &readOnlyMethods() {
	static const std::set<std::string> r = {"length", "get", "keys", "values", "items", "contains", "has", "index", "find", "index_of", "count", "join", "split", "startswith", "endswith", "starts_with", "ends_with", "is_empty", "first", "last", "slice", "copy", "to_list", "sum", "min", "max", "union", "intersection", "difference"};
	return r;
}

// D227: a by-value parameter that the callee only reads is a `const T &` natively. That is the copy the language asks for only while nothing can change the
// caller's value during the call, so the call asks here what the callee can write. Everything not recognised counts as "writes anything".
bool Emitter::sameTree(const FuncStmt *a, const FuncStmt *b) {
	auto ia = fns.find(const_cast<FuncStmt *>(a)), ib = fns.find(const_cast<FuncStmt *>(b));
	if (ia == fns.end() || ib == fns.end() || !ia->second.cls || !ib->second.cls) return true;
	for (const CInfo *c : ia->second.cls->mro) if (c == ib->second.cls) return true;
	for (const CInfo *c : ib->second.cls->mro) if (c == ia->second.cls) return true;
	return false;
}

const Emitter::DirectWrites &Emitter::directWrites(const FuncStmt *f) {
		auto it = directW.find(f);
		if (it != directW.end()) return it->second;
		if (!wReady) {
			wReady = true;
			for (Stmt *st : *progPtr)
				if (st->type == StmtType::LET) wGlobals.insert(static_cast<LetStmt *>(st)->name);
				else if (st->type == StmtType::MULTI_LET) for (auto &n : static_cast<MultiLetStmt *>(st)->names) wGlobals.insert(n);
			for (auto &kv : fns) if (kv.second.cls) wMethods[kv.first->name].push_back(kv.first);
		}
		DirectWrites d;
		Writes &w = d.w;
		if (!f || f->hasCaptures || !f->captures.empty() || !rebound.empty()) w.all = true;
		if (gSpawnTicks && f && !w.all) { // another task runs at a loop turn (ys::tk::tick) or a blocking call: code that has neither (what it calls is added by writesOf) cannot be interrupted
			bool yields = false;
			static const std::set<std::string> plainFn = {"length", "len", "abs", "min", "max", "sum", "string", "int", "float", "bool", "round", "ord", "chr", "typeof", "print", "println", "eprint", "eprintln", "range", "sorted", "reversed", "enumerate", "zip", "list", "set", "dict", "tuple", "hash", "isinstance", "any", "all"};
			visitStmts(f->body, [&](Stmt *st) {
				switch (st->type) {
				case StmtType::FOR_EACH: if (shortLoop(static_cast<ForEachStmt *>(st))) break; [[fallthrough]];
				case StmtType::WHILE: case StmtType::DO_WHILE: case StmtType::FOR: case StmtType::FUNC: case StmtType::CLASS: case StmtType::IMPORT: yields = true; break;
				default: break;
				}
			}, [&](Expr *x) {
				if (x->type == ExprType::COMPREHENSION || x->type == ExprType::LAMBDA) { yields = true; }
				if (x->type != ExprType::CALL && x->type != ExprType::METHOD_CALL) return;
				const Resolved *r = x->res;
				if (x->type == ExprType::CALL && !static_cast<CallExpr *>(x)->callee && (static_cast<CallExpr *>(x)->name == "super" || static_cast<CallExpr *>(x)->name == "__format__")) return; // (the call on `super()` is walked; a format spec only formats)
				if (!r || (x->type == ExprType::CALL && static_cast<CallExpr *>(x)->callee)) { yields = true; return; }
				switch (r->kind) {
				case Resolved::Builtin: if (!plainFn.count(r->name)) yields = true; break;
				case Resolved::BuiltinMethod: { TypeP o = x->type == ExprType::METHOD_CALL ? static_cast<MethodCallExpr *>(x)->object->sty : nullptr; if (!o || !(o->k == TK::Str || o->k == TK::List || o->k == TK::Dict || o->k == TK::Set || o->k == TK::Tuple || o->k == TK::Int || o->k == TK::Float || o->k == TK::Bool)) yields = true; break; }
				case Resolved::UserFunction: case Resolved::ImportedFunction: case Resolved::Method: case Resolved::StaticMethod: case Resolved::Constructor: case Resolved::SuperCall: case Resolved::Magic: case Resolved::MagicReverse: case Resolved::EnumMember: break;
				case Resolved::ModuleFunction: if (r->owner != "Math") yields = true; break; // (Math only computes) their bodies are walked by writesOf
				default: yields = true; break;
				}
			});
			if (yields) w.all = true;
		}
		std::set<std::string> own, refs;
		std::vector<Stmt *> body;
		if (f) {
			body = f->body;
			for (auto &p : f->params) (p.mode == CopyMode::REF ? refs : own).insert(p.name);
		}
		visitStmts(body, [&](Stmt *s) {
			if (s->type == StmtType::LET) {
				auto *l = static_cast<LetStmt *>(s);
				(l->value && l->value->type == ExprType::OWNERSHIP ? refs : own).insert(l->name);
			} else if (s->type == StmtType::MULTI_LET) for (auto &n : static_cast<MultiLetStmt *>(s)->names) own.insert(n);
			else if (s->type == StmtType::FOR_EACH) {
				auto *fe = static_cast<ForEachStmt *>(s);
				for (size_t i = 0; i < fe->loopVars.size(); i++) (i < fe->isRef.size() && fe->isRef[i] ? refs : own).insert(fe->loopVars[i]);
			}
		}, [](Expr *) {});
		auto isOwn = [&](Expr *x) { const std::string &n = static_cast<VarExpr *>(x)->name; return own.count(n) && !refs.count(n) && !wGlobals.count(n); };
		auto type = [&](TypeP t, bool one) { // a value of type t is written; one: through a reference that may be an element or a field
			if (!t) { w.all = true; return; }
			std::string c;
			try { c = cppT(t); } catch (...) { w.all = true; return; }
			if (c.empty()) { w.all = true; return; }
			if (c.find("ys::op<") != std::string::npos || c.find("ys::held<") != std::string::npos || c.find("ys::V") != std::string::npos) { w.obj = true; w.drops.insert(t); }
			w.t.insert(c);
			if (one) w.sub.insert(c);
		};
		std::function<void(Expr *, bool)> store = [&](Expr *t, bool compound) { // t is assigned, incremented, deleted or handed out as a reference
			if (!t) return;
			if (compound && (!t->sty || classOfType(t->sty))) w.all = true; // an operator method of the object
			switch (t->type) {
			case ExprType::VAR:
				if (isOwn(t)) { w.drops.insert(t->sty); break; } // (a parameter may have held the last handle)
				w.names.insert(static_cast<VarExpr *>(t)->name);
				w.fields.insert("$" + static_cast<VarExpr *>(t)->name); // (replacesPlace asks for it)
				if (refs.count(static_cast<VarExpr *>(t)->name)) { try { w.refT.insert(cppT(t->sty)); } catch (...) { w.all = true; } }
				type(t->sty, refs.count(static_cast<VarExpr *>(t)->name) > 0);
				break;
			case ExprType::INDEX: {
				Expr *b = static_cast<IndexExpr *>(t)->base;
				if (!b->sty || classOfType(b->sty)) { w.all = true; break; }
				if (b->type == ExprType::VAR && isOwn(b)) { w.drops.insert(b->sty); if (kindOf(b->sty) == K::LO) w.obj = true; break; }
				type(b->sty, false);
				try { w.ip.insert(cppT(b->sty)); } catch (...) {}
				break;
			}
			case ExprType::GET: w.fields.insert(static_cast<GetExpr *>(t)->name); type(t->sty, false); break;
			default: w.all = true;
			}
		};
		auto args = [&](const std::vector<Expr *> &as, bool pure) {
			for (Expr *a : as) {
				if (!a->sty || kindOf(a->sty) == K::FN) { if (!a->sty && pure) continue; w.all = true; continue; }
				if (pure || (a->type == ExprType::VAR && isOwn(a) && !classOfType(a->sty))) continue;
				K k = kindOf(a->sty);
				if (k == K::I || k == K::F || k == K::B || k == K::S) continue;
				type(a->sty, false);
			}
		};
		static const std::set<std::string> pureFn = {"length", "len", "print", "println", "eprint", "eprintln", "string", "int", "float", "bool", "abs", "min", "max", "sum", "range", "typeof", "round", "sorted", "reversed",
		                                             "enumerate", "zip", "chr", "ord", "any", "all", "list", "set", "dict", "tuple", "hash", "input", "isinstance"};
		static const std::set<std::string> pureMeth = {"length", "get", "keys", "values", "items", "contains", "has", "index", "find", "index_of", "count", "join", "split", "upper", "lower", "strip", "startswith", "endswith", "starts_with", "ends_with",
		                                              "copy", "slice", "first", "last", "is_empty", "sum", "min", "max", "to_list", "union", "intersection", "difference"};
		std::function<void(Expr *)> expr = [&](Expr *x) {
			if (x->type == ExprType::LAMBDA) { w.all = true; return; } // its body is not walked
			if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF) store(static_cast<OwnershipExpr *>(x)->expr, false);
			if (x->type == ExprType::INC_DEC) store(static_cast<IncDecExpr *>(x)->expr, true);
			const Resolved *r = x->res;
			const bool call = x->type == ExprType::CALL, meth = x->type == ExprType::METHOD_CALL;
			if (call && static_cast<CallExpr *>(x)->callee) { w.all = true; return; }
			if (call && !r && !static_cast<CallExpr *>(x)->callee && static_cast<CallExpr *>(x)->name == "super") return; // (the call made on it is the one that counts)
			if ((call || meth) && !r) { w.all = true; return; }
			if (!r) return;
			const std::vector<Expr *> none, &as = call ? static_cast<CallExpr *>(x)->args : meth ? static_cast<MethodCallExpr *>(x)->args : none;
			switch (r->kind) {
			case Resolved::Builtin: if (call) args(as, pureFn.count(r->name) > 0); break;
			case Resolved::ModuleFunction: if (call || meth) args(as, false); break;
			case Resolved::BuiltinMethod: {
				if (!meth) break;
				auto *m = static_cast<MethodCallExpr *>(x);
				args(as, false);
				Expr *o = m->object;
				const bool ownLocal = o->type == ExprType::VAR && isOwn(o) && o->sty && !classOfType(o->sty);
				const bool strRead = o->sty && o->sty->k == TK::Str && !strMutatingMethod(m->method) && m->method != "reserve"; // `s.isdigit()`: a str method that is not a twin's original does not change s
				const bool onCopy = o->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(o)->mode == CopyMode::DEEP; // `s.trimmed()` is `($s).trim()`: the change is on the copy
				if (!ownLocal && !strRead && !onCopy && !readOnlyMethods().count(m->method)) { try { if (o->sty) w.ip.insert(cppT(o->sty)); } catch (...) {} } // a change in place (`s.strip()`): the VM's other readers see it
				if (pureMeth.count(m->method)) break;
				if (ownLocal) w.drops.insert(o->sty);
				if (ownLocal || strRead || onCopy) break;
				type(o->sty, o->type == ExprType::VAR && refs.count(static_cast<VarExpr *>(o)->name) > 0);
				break;
			}
			case Resolved::FunctionValue: w.all = true; break;
			case Resolved::EnumMember: case Resolved::BoundMethod: case Resolved::UnboundMethod: break;
			case Resolved::Constructor: {
				auto ci = classes.find(r->owner);
				if (ci == classes.end()) { if (r->decl) w.all = true; else args(as, false); break; }
				if (r->decl) d.calls.push_back(r->decl);
				for (CInfo *c : ci->second.mro) {
					for (LetStmt *l : allFields(*c)) visit(l->value, expr);
					if (!r->decl) for (const FuncStmt *g : c->ctors) d.calls.push_back(g);
				}
				break;
			}
			case Resolved::Method: case Resolved::Magic: case Resolved::MagicReverse: {
				auto m = r->decl ? wMethods.find(r->decl->name) : wMethods.end();
				if (m == wMethods.end()) { w.all = true; break; }
				for (const FuncStmt *g : m->second) if (sameTree(g, r->decl)) d.calls.push_back(g); // an override of it may run
				break;
			}
			default: { // `super().m()` / `obj.m()`: the class of the object decides at run time (another branch of a diamond, an override): every method of that name
				if (r->kind == Resolved::SuperCall && !r->decl && r->name == "__construct__") { args(as, false); break; } // the constructor of a built-in error class: it only stores the message
				auto g = r->decl ? fns.find(const_cast<FuncStmt *>(r->decl)) : fns.end();
				if (g == fns.end()) w.all = true;
				else if (g->second.cls) { for (const FuncStmt *h : wMethods[r->decl->name]) if (sameTree(h, r->decl)) d.calls.push_back(h); }
				else d.calls.push_back(r->decl);
			}
			}
		};
		visitStmts(body, [&](Stmt *s) {
			switch (s->type) {
			case StmtType::ASSIGN: { auto *a = static_cast<AssignStmt *>(s); store(a->target, a->op != TokenType::ASSIGN); break; }
			case StmtType::MULTI_ASSIGN: for (Expr *t : static_cast<MultiAssignStmt *>(s)->targets) store(t, false); break;
			case StmtType::DELETE: store(static_cast<DeleteStmt *>(s)->target, false); break;
			case StmtType::FOR_EACH: {
				auto *fe = static_cast<ForEachStmt *>(s);
				for (size_t i = 0; i < fe->isRef.size(); i++) if (fe->isRef[i]) { if (i < fe->varStys.size()) type(fe->varStys[i], true); else w.all = true; }
				break;
			}
			case StmtType::FUNC: case StmtType::CLASS: case StmtType::IMPORT: w.all = true; break;
			default: break;
			}
		}, expr);
		if (f) for (auto &p : f->params) if (p.defaultValue) visit(p.defaultValue, expr);
		return directW.emplace(f, std::move(d)).first->second;
	}

// can a value of type t hold an object of class c (or of a class above or below it), at any depth?
bool Emitter::mayHoldClass(TypeP t, const CInfo *c) {
	std::set<TypeP> seen;
	std::function<bool(TypeP)> holds = [&](TypeP x) {
		if (!x) return true;
		if (!seen.insert(x).second) return false;
		switch (x->k) {
		case TK::Int: case TK::Float: case TK::Bool: case TK::Str: case TK::BigInt: case TK::None: case TK::Range: case TK::Enum: case TK::Bytes: case TK::Slice: case TK::Vector: return false;
		case TK::List: case TK::Set: case TK::Dict: case TK::Tuple: case TK::Union: case TK::Pair:
			for (TypeP a : x->args) if (holds(a)) return true;
			return x->args.empty();
		case TK::Class: {
			auto it = classes.find(x->name);
			if (it == classes.end()) return true;
			for (const CInfo *o : classOrder) {
				if (!isAncestor(&it->second, o) && !isAncestor(o, &it->second)) continue;
				if (isAncestor(o, c) || isAncestor(c, o)) return true;
				for (LetStmt *l : allFields(*o)) if (holds(l->sty)) return true;
			}
			return false;
		}
		default: return true;
		}
	};
	return holds(t);
}

bool Emitter::mayHoldFn(TypeP t) {
	if (!fnHoldersDone) {
		fnHoldersDone = true;
		for (bool more = true; more;) { // a class holds one when a field of it, of a base or of a descendant (the object may be one) can
			more = false;
			for (auto &kv : classes) {
				if (fnHolders.count(kv.first)) continue;
				bool h = false;
				for (const CInfo *b : kv.second.mro) { h = h || fnHolders.count(b->name); for (LetStmt *l : allFields(*b)) h = h || mayHoldFn(l->sty); }
				if (!h) continue;
				more = true;
				for (const CInfo *b : kv.second.mro) fnHolders.insert(b->name);
				fnHolders.insert(kv.first);
			}
		}
	}
	if (!t) return true;
	switch (t->k) {
	case TK::Int: case TK::Float: case TK::Bool: case TK::Str: case TK::BigInt: case TK::None: case TK::Range: case TK::Enum: case TK::Bytes: case TK::Slice: case TK::Vector: return false;
	case TK::List: case TK::Set: case TK::Dict: case TK::Tuple: case TK::Union: case TK::Pair:
		for (TypeP a : t->args) if (mayHoldFn(a)) return true;
		return t->args.empty();
	case TK::Class: return fnHolders.count(t->name) || (!classes.count(t->name) && t->name != "file");
	default: return true;
	}
}

bool Emitter::freesFns(std::vector<const std::vector<Stmt *> *> todo, bool viaValues) {
	std::set<const void *> seen;
	bool frees = false;
	auto add = [&](const FuncStmt *g) { if (g) todo.push_back(&g->body); else frees = true; };
	std::function<void(Expr *)> expr = [&](Expr *x) {
		if (frees) return;
		const bool call = x->type == ExprType::CALL, meth = x->type == ExprType::METHOD_CALL;
		const Resolved *r = x->res;
		static const std::vector<Expr *> none;
		const std::vector<Expr *> &as = call ? static_cast<CallExpr *>(x)->args : meth ? static_cast<MethodCallExpr *>(x)->args : none;
		if (call && static_cast<CallExpr *>(x)->callee) { frees = viaValues; return; }
		if (!r) { if (meth || (call && static_cast<CallExpr *>(x)->name != "super")) frees = true; return; }
		switch (r->kind) {
		case Resolved::Builtin: case Resolved::ModuleFunction: case Resolved::BuiltinMethod: {
			static const std::set<std::string> reads = {"length", "len", "string", "typeof", "print", "println", "eprint", "eprintln", "enumerate", "zip", "reversed", "isinstance", "hash", "bool"};
			for (Expr *a : as) {
				if (a->sty && a->sty->k == TK::Func) frees = frees || viaValues; // `xs.map(f)` calls it
				else if (mayHoldFn(a->sty) && !(r->kind == Resolved::Builtin && reads.count(r->name))) frees = true;
			}
			if (meth && r->kind == Resolved::BuiltinMethod && !readOnlyMethods().count(static_cast<MethodCallExpr *>(x)->method) && mayHoldFn(static_cast<MethodCallExpr *>(x)->object->sty)) frees = true;
			break;
		}
		case Resolved::FunctionValue: frees = frees || viaValues; break;
		case Resolved::EnumMember: case Resolved::BoundMethod: case Resolved::UnboundMethod: break;
		case Resolved::Constructor: {
			auto ci = classes.find(r->owner);
			if (ci == classes.end()) { if (r->decl) add(r->decl); break; } // (a built-in error class only keeps its message)
			for (CInfo *c : ci->second.mro) {
				for (LetStmt *l : allFields(*c)) visit(l->value, expr);
				for (const FuncStmt *g : c->ctors) add(g);
			}
			break;
		}
		default: // a method: every one of that name in the same family (an override may run)
			if (r->kind == Resolved::SuperCall && !r->decl && r->name == "__construct__") break;
			add(r->decl);
			if (r->decl) if (auto m = wMethods.find(r->decl->name); m != wMethods.end()) for (const FuncStmt *g : m->second) if (sameTree(g, r->decl)) add(g);
		}
	};
	std::set<std::string> own; // the variables of the body at hand that nothing else can reach: a closure that runs is never held by one of them alone when it is assigned (the call through it is over)
	auto place = [&](Expr *t) {
		if (t && t->type == ExprType::VAR && own.count(static_cast<VarExpr *>(t)->name)) return;
		if (t && mayHoldFn(t->sty)) frees = true;
	};
	while (!todo.empty() && !frees) {
		const std::vector<Stmt *> *b = todo.back();
		todo.pop_back();
		if (!seen.insert(b).second) continue;
		own.clear();
		std::set<std::string> shared = sharedNames;
		visitStmts(*b, [&](Stmt *s) {
			if (s->type == StmtType::LET) { auto *l = static_cast<LetStmt *>(s); (b == progPtr || (l->value && l->value->type == ExprType::OWNERSHIP) ? shared : own).insert(l->name); }
			else if (s->type == StmtType::FOR_EACH) for (auto &n : static_cast<ForEachStmt *>(s)->loopVars) shared.insert(n);
		}, [&](Expr *x) { if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->expr->type == ExprType::VAR) shared.insert(static_cast<VarExpr *>(static_cast<OwnershipExpr *>(x)->expr)->name); });
		for (auto &n : shared) own.erase(n);
		visitStmts(*b, [&](Stmt *s) {
			if (s->type == StmtType::ASSIGN) place(static_cast<AssignStmt *>(s)->target);
			else if (s->type == StmtType::MULTI_ASSIGN) for (Expr *t : static_cast<MultiAssignStmt *>(s)->targets) place(t);
			else if (s->type == StmtType::DELETE) place(static_cast<DeleteStmt *>(s)->target);
			else if (s->type == StmtType::CLASS || s->type == StmtType::IMPORT) frees = true;
			else if (s->type == StmtType::FUNC) todo.push_back(&static_cast<FuncStmt *>(s)->body);
		}, expr);
	}
	return frees;
}

bool Emitter::mayFreeClosures(const std::vector<Stmt *> &body) {
	if (gSpawnTicks) return true; // another task can do it at a turn of a loop or while this one waits
	if (valueFrees < 0) { // the lambdas, the functions and methods whose name is used as a value, and the hooks (they run without a call in the text)
		directWrites(nullptr); // fills wMethods
		std::vector<const std::vector<Stmt *> *> values, bodies = {progPtr};
		std::set<std::string> named;
		sharedNames = wGlobals;
		for (auto &m : mods) {
			bodies.push_back(&m.program);
			for (Stmt *s : m.program) if (s->type == StmtType::LET) sharedNames.insert(static_cast<LetStmt *>(s)->name);
		}
		auto params = [&](const std::vector<ParamSpec> &ps) { for (auto &p : ps) if (p.mode == CopyMode::REF) sharedNames.insert(p.name); };
		for (auto &kv : fns) { bodies.push_back(&kv.first->body); params(kv.first->params); }
		auto look = [&](Expr *x) {
			if (x->type == ExprType::LAMBDA) {
				auto *l = static_cast<LambdaExpr *>(x);
				values.push_back(&l->body);
				bodies.push_back(&l->body);
				params(l->params);
				for (auto &c : l->captures) if (c.wildcard) usedNames(l->body, sharedNames); else sharedNames.insert(c.name);
			}
			else if (x->sty && x->sty->k == TK::Func && x->type == ExprType::VAR) named.insert(static_cast<VarExpr *>(x)->name);
			else if (x->sty && x->sty->k == TK::Func && x->type == ExprType::GET) named.insert(static_cast<GetExpr *>(x)->name);
		};
		for (auto &kv : classes) for (LetStmt *l : allFields(kv.second)) visit(l->value, look);
		std::set<const void *> seen;
		for (size_t i = 0; i < bodies.size(); i++) if (seen.insert(bodies[i]).second) visitStmts(*bodies[i], [&](Stmt *s) {
			if (s->type == StmtType::FUNC) { params(static_cast<FuncStmt *>(s)->params); bodies.push_back(&static_cast<FuncStmt *>(s)->body); if (i > mods.size()) values.push_back(bodies.back()); } // (one of a file itself counts when its name is used as a value)
		}, look);
		for (auto &kv : fns) if (named.count(kv.first->name)) values.push_back(&kv.first->body);
		for (auto &kv : wMethods) if (isHookName(kv.first)) for (const FuncStmt *h : kv.second) values.push_back(&h->body);
		valueFrees = freesFns(std::move(values), false);
	}
	return freesFns({&body}, valueFrees) || (valueFrees && [&] { for (auto &kv : wMethods) if (isHookName(kv.first)) return true; return false; }());
}

const Emitter::Writes &Emitter::writesOf(const FuncStmt *f, bool method) {
		auto it = totalW.find(f);
		if (it != totalW.end()) return it->second;
		directWrites(f); // fills wMethods
		Writes w;
		std::set<const FuncStmt *> seen;
		std::vector<const FuncStmt *> todo = {f};
		if (method && f) for (const FuncStmt *g : wMethods[f->name]) if (sameTree(g, f)) todo.push_back(g);
		// hooks run without a call in the text: destructors, copies, conversions, iterators, comparisons. A hook of class C needs an object related to C: a function that, with
		// everything it calls, has no expression of such a class (ints, floats, strings, lists of those, other classes) cannot run it
		struct Touch { bool any = false; std::set<std::string> cls; };
		auto touches = [&](const FuncStmt *g, Touch &t) {
			auto addT = [&](TypeP ty) { std::function<void(TypeP)> go = [&](TypeP u) { if (!u) { t.any = true; return; } if ((u->k == TK::Any && u->name != "super") || u->k == TK::ClassObj || u->k == TK::Invalid || (u->k == TK::Class && u->name == "object")) t.any = true; /* a union holds its members in args */ if (u->k == TK::Class) t.cls.insert(u->name); for (TypeP x : u->args) go(x); if (u->ret) go(u->ret); }; go(ty); };
			if (!g || g->hasCaptures || !g->captures.empty()) { t.any = true; return; }
			auto own = fns.find(g);
			if (own != fns.end() && own->second.cls) t.cls.insert(own->second.cls->name); // `self` and `super()`
			addT(g->retSty);
			for (auto &p : g->params) addT(p.sty);
			std::set<Expr *> tested;
			visitStmts(g->body, [&](Stmt *st) {
				if (st->type == StmtType::FOR_EACH) for (const SType *u : static_cast<ForEachStmt *>(st)->varStys) addT(u);
				else if (st->type == StmtType::LET) addT(static_cast<LetStmt *>(st)->sty);
				else if (st->type == StmtType::MULTI_LET) for (const SType *u : static_cast<MultiLetStmt *>(st)->stys) addT(u);
				else if (st->type == StmtType::FUNC || st->type == StmtType::CLASS || st->type == StmtType::DELETE) t.any = true;
			}, [&](Expr *x) { if (x->type == ExprType::LAMBDA) t.any = true; if (x->type == ExprType::BINARY && (static_cast<BinExpr *>(x)->op == TokenType::IS || static_cast<BinExpr *>(x)->op == TokenType::IS_NOT)) tested.insert(static_cast<BinExpr *>(x)->right); if (x->type == ExprType::GET && static_cast<GetExpr *>(x)->object->type == ExprType::VAR && static_cast<GetExpr *>(x)->object->sty && static_cast<GetExpr *>(x)->object->sty->k == TK::ClassObj) tested.insert(static_cast<GetExpr *>(x)->object); /* `T.OP`: a member of the class itself */ if (tested.count(x)) return; /* `v is Expr`: the class name is a type test, no value */ if (x->type == ExprType::LIST && static_cast<ListExpr *>(x)->elements.empty()) return; /* `[]`: no value to touch (its element type may be unknown) */ addT(x->sty); });
		};
		Touch tc;
		{ std::set<const FuncStmt *> sn; std::vector<const FuncStmt *> td = {f}; // the calls of f in the text (and the methods that can run for them)
			if (method && f) for (const FuncStmt *g : wMethods[f->name]) if (sameTree(g, f)) td.push_back(g);
			while (!td.empty() && !tc.any) { const FuncStmt *g = td.back(); td.pop_back(); if (!sn.insert(g).second) continue; touches(g, tc); if (!g) break; const DirectWrites &dw = directWrites(g); td.insert(td.end(), dw.calls.begin(), dw.calls.end()); } }
		if (tc.any || !tc.cls.empty()) {
			std::set<std::string> held = tc.cls; // the classes of the values, and what their fields hold
			for (bool more = !tc.any; more;) {
				more = false;
				for (const std::string &n : std::set<std::string>(held)) {
					auto ci = classes.find(n);
					if (ci == classes.end()) continue;
					for (const CInfo *b : ci->second.mro) for (LetStmt *l : allFields(*b)) { std::set<std::string> fc; typeClasses(l->sty, fc); for (auto &x : fc) if (held.insert(x).second) more = true; }
					for (auto &kv : classes) for (const CInfo *b : kv.second.mro) if (b->name == n && held.insert(kv.first).second) more = true; // a subclass can be what the value holds
				}
			}
			for (auto &kv : wMethods) {
				if (!isHookName(kv.first)) continue;
				for (const FuncStmt *h : kv.second) {
					auto fi = fns.find(h);
					const bool run = tc.any || !fi->second.cls || [&] { for (const CInfo *b : fi->second.cls->mro) if (held.count(b->name)) return true; return false; }();
					if (run) todo.push_back(h);
				}
			}
		}
		while (!todo.empty()) {
			const FuncStmt *g = todo.back();
			todo.pop_back();
			if (!seen.insert(g).second) continue;
			const DirectWrites &d = directWrites(g);
			w.all = w.all || d.w.all;
			w.obj = w.obj || d.w.obj;
			w.drops.insert(d.w.drops.begin(), d.w.drops.end());
			w.t.insert(d.w.t.begin(), d.w.t.end());
			w.sub.insert(d.w.sub.begin(), d.w.sub.end());
			w.fields.insert(d.w.fields.begin(), d.w.fields.end());
			w.ip.insert(d.w.ip.begin(), d.w.ip.end());
			w.names.insert(d.w.names.begin(), d.w.names.end());
			w.refT.insert(d.w.refT.begin(), d.w.refT.end());
			todo.insert(todo.end(), d.calls.begin(), d.calls.end());
		}
		w.reach.assign(seen.begin(), seen.end());
		return totalW.emplace(f, std::move(w)).first->second;
	}

// Nothing in f or what it calls can change the number of elements of the list in a field called `name`, or give the field another list: no whole store to a field of that name, no `@` in
// the program that reaches such a field (a reference parameter then cannot be that list), and no call in f or its callees that resizes a list through a receiver that could be it
bool Emitter::fieldLenStable(const FuncStmt *f, const std::string &name) {
		if (!refFieldsBuilt) {
			refFieldsBuilt = true;
			std::function<void(Expr *)> names = [&](Expr *x) { if (x->type == ExprType::GET) refFields.insert(static_cast<GetExpr *>(x)->name); sw::kids(x, names); };
			auto scan = [&](const std::vector<Stmt *> &body) {
				visitStmts(body, [&](Stmt *st) {
					if (st->type != StmtType::FOR_EACH) return;
					auto *fe = static_cast<ForEachStmt *>(st);
					for (size_t i = 0; i < fe->isRef.size(); i++) if (fe->isRef[i]) for (Expr *c : fe->collections) names(c);
				}, [&](Expr *x) {
					if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF) names(static_cast<OwnershipExpr *>(x)->expr);
					if (x->type == ExprType::CALL) { auto *c = static_cast<CallExpr *>(x); for (size_t i = 0; i < c->modes.size() && i < c->args.size(); i++) if (c->modes[i] == CopyMode::REF) names(c->args[i]); } // (`f(@xs)`)
				});
			};
			for (auto &kv : fns) scan(kv.first->body);
			for (Stmt *st : *progPtr) if (st->type != StmtType::FUNC && st->type != StmtType::CLASS) scan({st});
		}
		if (refFields.count(name)) return false;
		const Writes &w = writesOf(f, true);
		if (w.all || w.fields.count(name)) return false; // (an object stored somewhere else does not touch the list of `this`: the object stays where it is)
		static const std::set<std::string> keeps = {"sort", "reverse"}, pureFn = {"length", "len", "min", "max", "sum", "sorted", "reversed", "enumerate", "zip", "any", "all", "list", "set", "tuple", "string", "str", "print", "println", "eprint", "eprintln", "hash", "typeof", "abs", "int", "float", "bool"};
		// a receiver that is the field itself, or that we cannot tell from it (an element, a call result), may be the list
		auto mayBe = [&](Expr *o) { return o->type != ExprType::VAR && !(o->type == ExprType::GET && static_cast<GetExpr *>(o)->name != name); };
		std::function<bool(Expr *)> has = [&](Expr *x) { if (x->type == ExprType::GET && static_cast<GetExpr *>(x)->name == name) return true; bool r = false; sw::kids(x, [&](Expr *k) { if (has(k)) r = true; }); return r; };
		bool ok = true;
		for (const FuncStmt *g : w.reach) {
			if (!g) continue;
			visitStmts(g->body, [&](Stmt *st) {
				if (st->type == StmtType::DELETE && mayBe(static_cast<DeleteStmt *>(st)->target->type == ExprType::INDEX ? static_cast<IndexExpr *>(static_cast<DeleteStmt *>(st)->target)->base : static_cast<DeleteStmt *>(st)->target)) ok = false;
				if (st->type == StmtType::ASSIGN) { Expr *t = static_cast<AssignStmt *>(st)->target; if (t->type == ExprType::INDEX && (static_cast<IndexExpr *>(t)->index->type == ExprType::SLICE || static_cast<IndexExpr *>(t)->index->type == ExprType::RANGE) && mayBe(static_cast<IndexExpr *>(t)->base)) ok = false; }
			}, [&](Expr *x) {
				if (x->type == ExprType::METHOD_CALL) {
					auto *m = static_cast<MethodCallExpr *>(x);
					if (m->method == "__construct__" && !(x->res && x->res->kind == Resolved::SuperCall && g->name == "__construct__")) ok = false; // (an object built again in place gets new fields)
					if (m->object->sty && m->object->sty->k == TK::List && !readOnlyMethods().count(m->method) && !keeps.count(m->method) && mayBe(m->object)) ok = false;
				} else if (x->type == ExprType::CALL && x->res && (x->res->kind == Resolved::Builtin || x->res->kind == Resolved::ModuleFunction || x->res->kind == Resolved::ImportedFunction) && !pureFn.count(static_cast<CallExpr *>(x)->name)) {
					for (Expr *a : static_cast<CallExpr *>(x)->args) if (a && has(a)) ok = false;
				}
			});
		}
		return ok;
	}

bool Emitter::mayOverwrite(const FuncStmt *f, bool method, Expr *arg, TypeP t, bool held) {
		const Writes &w = writesOf(f, method);
		if (w.all) return true;
		if (w.obj && !held) { // an object can be freed: the value must not live in one the call does not keep alive (`self.v` and `b.v` of a plain local b are kept)
			Expr *o = arg;
			while (o->type == ExprType::INDEX) o = static_cast<IndexExpr *>(o)->base;
			if (o->type == ExprType::GET) o = static_cast<GetExpr *>(o)->object;
			if (o->type != ExprType::VAR || (static_cast<VarExpr *>(o)->name != "self" && !localArg(o, kindOf(o->sty)))) return true;
		}
		const std::string p = cppT(t);
		const bool uni = p.find("std::variant<") != std::string::npos || p.find("std::optional<") != std::string::npos;
		for (const std::string &x : w.t) if (x.find(p) != std::string::npos || (uni && p.find(x) != std::string::npos)) return true;
		for (const std::string &x : w.sub) if (p.find(x) != std::string::npos) return true;
		return false;
	}

// `push(@rows[i], v)`: the callee works on the inner list itself. Nothing it runs gives the element, or a reference to such a list, another value (the VM's reference would follow or be dead)
bool Emitter::rowArg(Expr *x, const ParamSpec &p, const FuncStmt *f, bool method) {
		if (!p.sty || !x->sty || bigT(p.sty) || !heldKind(kindOf(p.sty)) || cppT(p.sty) != cppT(x->sty)) return false;
		const Writes &w = writesOf(f, method);
		if (w.all) return false;
		if (x->type == ExprType::INDEX) {
			auto *ix = static_cast<IndexExpr *>(x);
			if (!ix->base->sty || ix->index->type == ExprType::RANGE || ix->index->type == ExprType::SLICE) return false;
			const K bk = kindOf(ix->base->sty);
			if (bk != K::G && bk != K::D) return false;
			Expr *o = ix->base;
			while (o->type == ExprType::INDEX) o = static_cast<IndexExpr *>(o)->base;
			if (o->type != ExprType::VAR && (w.obj || o->type != ExprType::GET)) return false; // (the object that holds the lists may not be freed meanwhile)
		} else { // `let r = @rows[i]`, or a cell parameter handed on
			const VarInfo *v = x->type == ExprType::VAR ? find(static_cast<VarExpr *>(x)->name) : nullptr;
			if (!v || !v->boxed || !v->isAlias || v->capBoxed || v->k != kindOf(p.sty)) return false;
		}
		const std::string t = cppT(p.sty);
		for (const std::string &c : w.t) if (c != t && c.find(t) != std::string::npos) return false;
		for (const FuncStmt *g : w.reach) {
			std::set<std::string> refs; // the names that can stand for a list of this type
			for (const ParamSpec &q : g->params) if (q.mode == CopyMode::REF && (!q.sty || cppT(q.sty) == t)) refs.insert(q.name);
			visitStmts(g->body, [&](Stmt *st) {
				if (st->type == StmtType::LET) { auto *l = static_cast<LetStmt *>(st); if (l->value && l->value->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(l->value)->mode == CopyMode::REF) refs.insert(l->name); }
				else if (st->type == StmtType::FOR_EACH) { auto *fe = static_cast<ForEachStmt *>(st); for (size_t i = 0; i < fe->loopVars.size() && i < fe->isRef.size(); i++) if (fe->isRef[i]) refs.insert(fe->loopVars[i]); }
			}, [](Expr *) {});
			bool replaced = false;
			auto whole = [&](Expr *e) { if (e && e->type == ExprType::VAR && refs.count(static_cast<VarExpr *>(e)->name)) replaced = true; };
			visitStmts(g->body, [&](Stmt *st) {
				if (st->type == StmtType::ASSIGN) whole(static_cast<AssignStmt *>(st)->target);
				else if (st->type == StmtType::MULTI_ASSIGN) for (Expr *e : static_cast<MultiAssignStmt *>(st)->targets) whole(e);
			}, [](Expr *) {});
			if (replaced) return false;
		}
		return true;
	}

// An operand read before the other one runs: a string, list or number the VM already holds when the right operand's call changes the variable it came from.
// Calls that store a new value are told apart from built-in methods that change the object itself (`s.strip()`, `l.append(x)`): the VM's reader sees those.
bool Emitter::runsCode(Expr *e) {
		bool r = false;
		if (e) visit(e, [&](Expr *x) {
			if (x->type == ExprType::INC_DEC) r = true;
			if (x->type != ExprType::CALL && x->type != ExprType::METHOD_CALL) return;
			static const std::set<std::string> pure = {"length", "abs", "min", "max", "sum", "string", "int", "float", "bool", "round", "ord", "chr", "typeof"};
			if (x->res && x->res->kind == Resolved::Builtin && pure.count(x->res->name)) return;
			if (x->res && x->res->kind == Resolved::BuiltinMethod && x->type == ExprType::METHOD_CALL && readOnlyMethods().count(static_cast<MethodCallExpr *>(x)->method)) return;
			r = true;
		});
		return r;
	}

bool Emitter::lastInLine(Expr *arg) {
		if (!printSiblings) return true;
		const auto at = std::find(printSiblings->begin(), printSiblings->end(), arg);
		return at == printSiblings->end() || std::none_of(at + 1, printSiblings->end(), [&](Expr *x) { return runsCode(x); });
	}

// cl runs the elements of `T{f(a), g(b)}` last to first when T has a constructor and one of them takes a class by value (VS 2022 and VS 2026, with every option; an aggregate and an
// initializer_list keep the order). The order can only be seen when one element acts (a call, an operation that can raise) and another one is not a constant.
bool Emitter::bindInTurn(const std::vector<Expr *> &xs) {
#ifndef _MSC_VER
		static const bool cl = getenv("YS_CL_ORDER") != nullptr; // (tests of the cl form on other systems)
		if (!cl) return false;
#endif
		size_t seen = 0;
		bool acts = false;
		for (Expr *x : xs) {
			if (x->type == ExprType::NUMBER || x->type == ExprType::STRING || x->type == ExprType::BOOL) continue;
			seen++;
			while (x->type == ExprType::GET) x = static_cast<GetExpr *>(x)->object; // `c.label`, `self.pos.x`: only read
			acts = acts || x->type != ExprType::VAR;
		}
		return acts && seen > 1;
	}

int Emitter::laterWrites(Expr *reader, Expr *writer) {
		if (!reader || !writer) return 0;
		bool unknown = false;
		std::set<std::string> refNames;
		visit(writer, [&](Expr *x) {
			eachRefArg(x, [&](Expr *v) { if (v->type == ExprType::VAR) refNames.insert(static_cast<VarExpr *>(v)->name); });
			if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF && static_cast<OwnershipExpr *>(x)->expr->type == ExprType::VAR) { refNames.insert(static_cast<VarExpr *>(static_cast<OwnershipExpr *>(x)->expr)->name); }
			if (x->type == ExprType::CALL && (static_cast<CallExpr *>(x)->callee || (x->res && x->res->kind == Resolved::FunctionValue))) unknown = true; // a closure may write any variable it captured
		});
		std::set<const Expr *> alias; // the places the reader's value can be (or hold): a change in place of one of those is seen through the value
		std::function<void(Expr *)> aliasOf = [&](Expr *x) {
			if (!x) return;
			switch (x->type) {
			case ExprType::VAR: case ExprType::GET: case ExprType::INDEX: alias.insert(x); break;
			case ExprType::LIST: for (Expr *y : static_cast<ListExpr *>(x)->elements) aliasOf(y); break;
			case ExprType::TUPLE: for (Expr *y : static_cast<TupleExpr *>(x)->elements) aliasOf(y); break;
			case ExprType::SET: for (Expr *y : static_cast<SetExpr *>(x)->elements) aliasOf(y); break;
			case ExprType::TERNARY: aliasOf(static_cast<TernaryExpr *>(x)->trueBranch); aliasOf(static_cast<TernaryExpr *>(x)->falseBranch); break;
			case ExprType::BINARY: { auto *b = static_cast<BinExpr *>(x); if (b->op == TokenType::AND || b->op == TokenType::OR) { aliasOf(b->left); aliasOf(b->right); } break; }
			default: break;
			}
		};
		aliasOf(reader);
		std::vector<Expr *> cands;
		visit(reader, [&](Expr *x) {
			if (x->type == ExprType::GET || x->type == ExprType::INDEX) cands.push_back(x);
			else if (x->type == ExprType::VAR) {
				VarInfo *vi = find(static_cast<VarExpr *>(x)->name);
				if (!vi || vi->global || vi->boxed || vi->capBoxed || vi->isAlias || vi->viaRef || unknown || refNames.count(static_cast<VarExpr *>(x)->name)) cands.push_back(x);
			}
		});
		if (cands.empty()) return 0;
		const std::set<std::string> &readM = readOnlyMethods();
		static const std::set<std::string> pureFn = {"length", "len", "print", "println", "eprint", "eprintln", "string", "int", "float", "bool", "abs", "min", "max", "sum", "range", "typeof", "round", "sorted", "reversed", "enumerate", "zip", "chr", "ord", "any", "all", "list", "set", "dict", "tuple", "hash", "isinstance", "bytes"};
		bool rebinds = false, inPlace = false;
		visit(writer, [&](Expr *x) {
			if (x->type == ExprType::INC_DEC) { rebinds = true; return; }
			const bool call = x->type == ExprType::CALL, meth = x->type == ExprType::METHOD_CALL;
			if (!call && !meth) return;
			const Resolved *r = x->res;
			if (!r) { rebinds = true; return; }
			if (r->kind == Resolved::Builtin && call && pureFn.count(r->name)) return;
			if (r->kind == Resolved::EnumMember || r->kind == Resolved::BoundMethod || r->kind == Resolved::UnboundMethod) return;
			for (Expr *c : cands) {
				try {
					std::string ct = c->sty ? cppT(c->sty) : std::string();
					if (r->kind == Resolved::BuiltinMethod && meth) {
						Expr *o = static_cast<MethodCallExpr *>(x)->object;
						if (!readM.count(static_cast<MethodCallExpr *>(x)->method) && (!o->sty || !c->sty || cppT(o->sty) == ct)) (alias.count(c) ? inPlace : rebinds) = true;
					} else if ((userFn(r) || r->kind == Resolved::Method || r->kind == Resolved::Magic || r->kind == Resolved::MagicReverse) && r->decl && fns.count(r->decl)) {
						const bool method = virt(r);
						if (!c->sty || !mayOverwrite(r->decl, method, c, c->sty)) continue;
						if (writesOf(r->decl, method).ip.count(ct) && alias.count(c)) inPlace = true; else rebinds = true;
					} else rebinds = true;
				} catch (...) { rebinds = true; }
			}
		});
		return inPlace ? 2 : rebinds ? 1 : 0;
	}

bool Emitter::replacesField(const std::vector<Stmt *> &body, const std::string &field) {
		FuncStmt *f = new FuncStmt(*cur->f); // the statements as a function of their own (kept: the maps above are keyed by address)
		f->params.clear();
		f->body = body;
		return writesOf(f, false).fields.count(field) > 0;
	}

// `place` (a chain of fields and elements) names a field or a global variable that a call in `writer` assigns as a whole
bool Emitter::replacesPlace(Expr *place, Expr *writer) {
		std::set<std::string> names;
		for (Expr *p = place; p; p = p->type == ExprType::GET ? static_cast<GetExpr *>(p)->object : p->type == ExprType::INDEX ? static_cast<IndexExpr *>(p)->base : nullptr) {
			if (p->type == ExprType::GET) names.insert(static_cast<GetExpr *>(p)->name);
			else if (p->type == ExprType::VAR) { VarInfo *v = find(static_cast<VarExpr *>(p)->name); if (v && v->global) names.insert("$" + static_cast<VarExpr *>(p)->name); }
		}
		bool r = false;
		visit(writer, [&](Expr *x) {
			if (r || (x->type != ExprType::CALL && x->type != ExprType::METHOD_CALL) || !x->res || !x->res->decl || !fns.count(x->res->decl)) return;
			for (const std::string &n : writesOf(x->res->decl, virt(x->res)).fields) if (names.count(n)) r = true;
		});
		return r;
	}

bool Emitter::liveList(Expr *col, const std::vector<Stmt *> &body, const std::string &I, std::string &out, Em &c) {
		if (!cur || !cur->f) return false;
		if (col->type == ExprType::GET) {
			auto *g = static_cast<GetExpr *>(col);
			StaticRef sr;
			if (staticRefOf(g, sr) || !isPlainCls(g->object->sty) || !simpleObj(g->object) || mayBeNull(g->object) || narrowedOpt(g) || trackedF(g->object->sty, g->name) || weakF(g->object->sty, g->name)) return false;
			if (replacesField(body, g->name)) return false; // the VM stays on the list the field held: a copy
			const std::string tail = "->" + FLD(g->name) + fsfx(g->name, col->sty);
			if (c.c.size() <= tail.size() || c.c.compare(c.c.size() - tail.size(), tail.size(), tail) != 0) return false;
			std::string o = c.c.substr(0, c.c.size() - tail.size());
			if (o != "this") { // the object stays alive and the same through the loop
				const std::string k = tmp();
				out += I + (lentPath(g->object, body) ? "const auto &" : "const auto ") + k + " = " + ex(g->object).c + ";\n"; // (no count when nothing in the body replaces it)
				o = k;
			}
			c.c = o + tail;
			return true;
		}
		if (col->type == ExprType::INDEX && static_cast<IndexExpr *>(col)->base->sty && kindOf(static_cast<IndexExpr *>(col)->base->sty) == K::G && c.c.compare(0, 7, "ys::dr(") == 0) {
			int depth = 0; // the whole text is one `ys::dr(...)`
			for (size_t i = 6; i < c.c.size(); i++) {
				if (c.c[i] == '(') depth++;
				if (c.c[i] == ')' && --depth == 0 && i + 1 != c.c.size()) return false;
			}
			const std::string k = tmp();
			out += I + "const auto " + k + " = " + c.c.substr(7, c.c.size() - 8) + ";\n"; // the cell: a store of another row into the list leaves the loop on this one
			c.c = "ys::dr(" + k + ")";
			return true;
		}
		return false;
	}

bool heldKind(K k) { return isList(k) || k == K::G || k == K::LO || k == K::LX || k == K::D || k == K::SE; }

void Emitter::effNode(Eff &e, Expr *x) {
	const bool call = x->type == ExprType::CALL, meth = x->type == ExprType::METHOD_CALL;
	const Resolved *r = x->res;
	if (call || meth) {
		const auto &as = call ? static_cast<CallExpr *>(x)->args : static_cast<MethodCallExpr *>(x)->args;
		const FuncStmt *d = r && fns.count(r->decl) ? r->decl : nullptr;
		for (size_t i = 0; i < as.size(); i++) {
			Expr *v = as[i];
			const bool at = v->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(v)->mode == CopyMode::REF;
			if (!at && !(d && i < d->params.size() && d->params[i].mode == CopyMode::REF)) continue;
			if (at) v = static_cast<OwnershipExpr *>(v)->expr;
			if (v->type != ExprType::VAR) continue;
			const Writes *w = d ? &writesOf(d, virt(r)) : nullptr;
			std::string t;
			try { if (v->sty) t = cppT(v->sty); } catch (...) {}
			if (!w || w->all || t.empty() || w->refT.count(t)) e.given.insert(static_cast<VarExpr *>(v)->name);
		}
	}
	if (call && static_cast<CallExpr *>(x)->callee) { e.all = true; return; }
	if (!r) { if (call || meth) e.all = true; return; }
	switch (r->kind) {
	case Resolved::Builtin: case Resolved::BuiltinMethod: case Resolved::ModuleFunction: // these run user code only through a function they are given
		if (call || meth) for (Expr *a : call ? static_cast<CallExpr *>(x)->args : static_cast<MethodCallExpr *>(x)->args) if (!a->sty || a->sty->k == TK::Func) e.all = true;
		return;
	case Resolved::EnumMember: case Resolved::BoundMethod: case Resolved::UnboundMethod: return;
	case Resolved::FunctionValue: if (call || meth) e.all = true; return;
	default: break;
	}
	if (!r->decl) { if (r->kind == Resolved::Constructor && classes.count(r->owner)) return; if (call || meth) e.all = true; return; }
	if (!fns.count(r->decl)) { e.all = true; return; }
	const Writes &w = writesOf(r->decl, virt(r));
	e.all = e.all || w.all;
	e.names.insert(w.names.begin(), w.names.end());
	e.fields.insert(w.fields.begin(), w.fields.end());
	e.refT.insert(w.refT.begin(), w.refT.end());
	e.t.insert(w.t.begin(), w.t.end());
	e.ip.insert(w.ip.begin(), w.ip.end());
}

Emitter::Eff Emitter::effOf(const std::vector<Expr *> &xs) {
	Eff e;
	for (Expr *x : xs) if (x) visit(x, [&](Expr *y) { effNode(e, y); });
	return e;
}

// dry: before the program is emitted (no scopes): by name alone
bool Emitter::rebinds(const Eff &e, Expr *base, bool dry, bool str) {
	if (!base || !base->sty || (!e.all && e.names.empty() && e.fields.empty() && e.t.empty() && e.given.empty())) return false;
	std::string t;
	try { const K k = kindOf(base->sty); if (!heldKind(k) && !(str && k == K::S)) return false; t = cppT(base->sty); } catch (...) { return false; }
	if (e.all && !everReady) { // a function value, a closure, another task: any store of the program may run
		everReady = true;
		std::function<void(const std::vector<Stmt *> &, bool)> walk;
		auto place = [&](Expr *x, bool ctor) {
			if (!x) return;
			if (x->type == ExprType::VAR) everEff.names.insert(static_cast<VarExpr *>(x)->name);
			if (x->type == ExprType::GET && !(ctor && static_cast<GetExpr *>(x)->object->type == ExprType::VAR && static_cast<VarExpr *>(static_cast<GetExpr *>(x)->object)->name == "self")) everEff.fields.insert(static_cast<GetExpr *>(x)->name);
		};
		auto strIn = [&](Expr *x) { // a string changed in place, by the name of the place
			while (x->type == ExprType::METHOD_CALL) x = static_cast<MethodCallExpr *>(x)->object;
			if (x->sty && x->sty->k == TK::Str) everStr.insert(x->type == ExprType::VAR ? static_cast<VarExpr *>(x)->name : x->type == ExprType::GET ? "." + static_cast<GetExpr *>(x)->name : "[]");
		};
		walk = [&](const std::vector<Stmt *> &b, bool ctor) {
			visitStmts(b, [&](Stmt *s) {
				if (s->type == StmtType::ASSIGN) { Expr *to = static_cast<AssignStmt *>(s)->target; place(to, ctor); if (to->type == ExprType::INDEX) strIn(static_cast<IndexExpr *>(to)->base); }
				else if (s->type == StmtType::MULTI_ASSIGN) for (Expr *to : static_cast<MultiAssignStmt *>(s)->targets) place(to, ctor);
				else if (s->type == StmtType::FUNC) { for (auto &c : static_cast<FuncStmt *>(s)->captures) if (c.mode == CopyMode::REF) everCaptured.insert(c.wildcard ? "*" : c.name); walk(static_cast<FuncStmt *>(s)->body, static_cast<FuncStmt *>(s)->name == "__construct__"); }
				else if (s->type == StmtType::CLASS) { auto *c = static_cast<ClassStmt *>(s); for (auto *cb : {&c->publicBody, &c->privateBody, &c->protectedBody}) walk(*cb, false); }
			}, [&](Expr *x) {
				visit(x, [&](Expr *y) {
					if (y->type == ExprType::METHOD_CALL && aliasMutKind(static_cast<MethodCallExpr *>(y))) strIn(static_cast<MethodCallExpr *>(y)->object);
					if (y != x && y->type != ExprType::LAMBDA && y->type != ExprType::OWNERSHIP) return;
					if (y->type == ExprType::LAMBDA) { for (auto &c : static_cast<LambdaExpr *>(y)->captures) if (c.mode == CopyMode::REF) everCaptured.insert(c.wildcard ? "*" : c.name); walk(static_cast<LambdaExpr *>(y)->body, false); }
					else if (y->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(y)->mode == CopyMode::REF) { place(static_cast<OwnershipExpr *>(y)->expr, false); strIn(static_cast<OwnershipExpr *>(y)->expr); }
				});
			});
		};
		walk(*progPtr, false);
	}
	switch (base->type) {
	case ExprType::VAR: {
		const std::string &n = static_cast<VarExpr *>(base)->name;
		if (e.given.count(n)) return true;
		if (!dry) {
			VarInfo *vi = find(n);
			if (!vi) return false;
			if (!(vi->global || vi->viaRef || vi->isAlias || vi->capBoxed)) return e.all && (everCaptured.count(n) || everCaptured.count("*")) && everEff.names.count(n); // a local: only a closure that captured it
			if ((vi->viaRef || vi->isAlias) && (e.all || e.t.count(t))) return true; // the place has another name too
		}
		return e.refT.count(t) || e.names.count(n) || (e.all && everEff.names.count(n));
	}
	case ExprType::GET: { const std::string &n = static_cast<GetExpr *>(base)->name; if (objMoves(static_cast<GetExpr *>(base)->object, e, dry)) return true; return e.refT.count(t) || e.fields.count(n) || (e.all && everEff.fields.count(n)); }
	case ExprType::INDEX: { // a row: the list (or dict) it is in may drop it
		if (e.all) return true;
		for (const std::string &x : e.t) if (x.find(t) != std::string::npos) return true;
		return false;
	}
	default: return false;
	}
}

// the calls of `e` can give the variable or field `obj` another object (dry: as in rebinds)
bool Emitter::objMoves(Expr *obj, const Eff &e, bool dry) {
	if (!obj || !obj->sty || obj->sty->k != TK::Class || kindOf(obj->sty) != K::O) return false;
	const std::string t = cppT(obj->sty);
	if (obj->type == ExprType::GET) return e.all || e.refT.count(t) || e.fields.count(static_cast<GetExpr *>(obj)->name) || objMoves(static_cast<GetExpr *>(obj)->object, e, dry);
	if (obj->type != ExprType::VAR) return false;
	const std::string &n = static_cast<VarExpr *>(obj)->name;
	if (n == "self") return false;
	if (e.given.count(n)) return true;
	VarInfo *vi = dry ? nullptr : find(n);
	if (!dry && (!vi || !(vi->global || vi->viaRef || vi->isAlias || vi->capBoxed || vi->boxed || (e.all && refCaptured(n))))) return false;
	return e.all || e.names.count(n) || e.refT.count(t);
}

// A loop that reads a set with `x is in S` and, as far as the compiler can prove, never changes S (no store to its place, no change in place of a set of its type by the
// body, the calls, the hooks or the loop header) looks S up through OrdTable::View. Not proved: the lookups stay as they were.
std::vector<std::string> Emitter::setViews(ForEachStmt *f, std::string &pre) {
	std::vector<std::string> mine;
	if (!proofsOn || gSpawnTicks || !cur || !cur->f || compParts.count(f)) return mine;
	std::vector<Expr *> places;
	visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) {
		if (x->type != ExprType::BINARY || (static_cast<BinExpr *>(x)->op != TokenType::IS_IN && static_cast<BinExpr *>(x)->op != TokenType::IS_NOT_IN)) return;
		Expr *r = static_cast<BinExpr *>(x)->right;
		if (r->sty && kindOf(r->sty) == K::SE && (r->type == ExprType::VAR || (r->type == ExprType::GET && static_cast<GetExpr *>(r)->object->type == ExprType::VAR && static_cast<VarExpr *>(static_cast<GetExpr *>(r)->object)->name == "self"))) places.push_back(r);
	});
	for (Expr *place : places) {
		const std::string name = place->type == ExprType::VAR ? static_cast<VarExpr *>(place)->name : static_cast<GetExpr *>(place)->name;
		std::string setT;
		try { setT = cppT(place->sty); } catch (...) { continue; }
		auto isSet = [&](TypeP t) { if (!t) return true; try { return cppT(t) == setT; } catch (...) { return true; } };
		const bool var = place->type == ExprType::VAR;
		if (var) {
			VarInfo *vi = find(name);
			if (!vi || vi->global || vi->boxed || vi->capBoxed || vi->isAlias || vi->viaRef || vi->refElem || refCaptured(name)) continue;
		} else {
			auto *g = static_cast<GetExpr *>(place);
			StaticRef sr;
			if (staticRefOf(g, sr) || !isPlainCls(g->object->sty) || narrowedOpt(g) || trackedF(g->object->sty, g->name) || weakF(g->object->sty, g->name) || replacesField(f->body, name)) continue;
		}
		bool bad = false;
		auto stores = [&](Expr *t) { if (isSet(t->sty) || (t->type == ExprType::VAR && static_cast<VarExpr *>(t)->name == name) || (t->type == ExprType::GET && static_cast<GetExpr *>(t)->name == name)) bad = true; };
		visitStmts(f->body, [&](Stmt *st) {
			switch (st->type) {
			case StmtType::ASSIGN: stores(static_cast<AssignStmt *>(st)->target); break;
			case StmtType::MULTI_ASSIGN: for (Expr *t : static_cast<MultiAssignStmt *>(st)->targets) stores(t); break;
			case StmtType::LET: if (static_cast<LetStmt *>(st)->name == name) bad = true; break; // a variable of the same name inside the loop
			case StmtType::MULTI_LET: for (auto &n : static_cast<MultiLetStmt *>(st)->names) if (n == name) bad = true; break;
			case StmtType::FOR_EACH: { auto *fe = static_cast<ForEachStmt *>(st); for (auto &v : fe->loopVars) if (v == name) bad = true; for (bool r : fe->isRef) if (r) bad = true; break; }
			case StmtType::DELETE: case StmtType::FUNC: case StmtType::CLASS: case StmtType::IMPORT: bad = true; break;
			default: break;
			}
		}, [&](Expr *x) {
			if (x->type == ExprType::LAMBDA || (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF)) bad = true;
			else if (x->type == ExprType::METHOD_CALL && x->res && x->res->kind == Resolved::BuiltinMethod && !readOnlyMethods().count(static_cast<MethodCallExpr *>(x)->method) && isSet(static_cast<MethodCallExpr *>(x)->object->sty)) bad = true;
		});
		for (Expr *c : f->collections) visit(c, [&](Expr *x) { if (x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL || x->type == ExprType::LAMBDA) bad = true; }); // (the header runs before the view is made, but the view must also hold if it is evaluated again)
		if (bad) continue;
		const Eff e = bodyEff(f);
		auto touches = [&](const Writes &w) { if (w.all) return true; for (auto *x : {&w.t, &w.ip, &w.sub, &w.refT}) for (const std::string &y : *x) if (y.find(setT) != std::string::npos) return true; return false; };
		if (e.all || rebinds(e, place, false)) continue;
		for (auto *x : {&e.t, &e.ip, &e.refT}) for (const std::string &y : *x) if (y.find(setT) != std::string::npos) bad = true;
		for (auto &kv : wMethods) if (isHookName(kv.first)) for (const FuncStmt *h : kv.second) if (touches(writesOf(h, true))) bad = true; // a hook runs where the text shows no call (a destructor, a copy)
		if (bad) continue;
		const std::string text = ex(place).c;
		if (lookupViews.count(text)) continue; // an outer loop holds it
		const std::string v = tmp("view");
		pre += ind(0) + "    auto " + v + " = " + text + ".view();\n";
		lookupViews[text] = v;
		mine.push_back(text);
	}
	return mine;
}

// `if abs(w) < c: { ...; return / skip / break / throw }` (c a positive literal) with a `let const w` (declared once in the function), and then `x / w` later in the same block: w is not 0 there,
// so the division needs no zero test. (A NaN passes the guard and is no zero either.)
void Emitter::markGuardedDivs(FuncStmt *f) {
	if (!proofsOn) return;
	std::map<std::string, int> declared;
	std::set<std::string> consts;
	bool bail = false;
	for (auto &p : f->params) { declared[p.name]++; if (p.isConst) consts.insert(p.name); }
	visitStmts(f->body, [&](Stmt *s) {
		if (s->type == StmtType::LET) { auto *l = static_cast<LetStmt *>(s); declared[l->name]++; if (l->isConst) consts.insert(l->name); }
		else if (s->type == StmtType::MULTI_LET) for (auto &n : static_cast<MultiLetStmt *>(s)->names) declared[n]++;
		else if (s->type == StmtType::FOR_EACH) for (auto &n : static_cast<ForEachStmt *>(s)->loopVars) declared[n]++;
		else if (s->type == StmtType::FUNC || s->type == StmtType::CLASS) bail = true;
	}, [&](Expr *x) { if (x->type == ExprType::LAMBDA || x->type == ExprType::COMPREHENSION) bail = true; });
	if (bail || consts.empty()) return;
	auto guard = [&](Stmt *s, const std::set<std::string> &vis) -> std::string { // the name w of such a guard, else ""; vis: the const names declared before it in scope (else it reads an outer or global w)
		if (s->type != StmtType::IF) return "";
		auto *i = static_cast<IfStmt *>(s);
		if (!i->elifs.empty() || !i->elseBody.empty() || i->body.empty() || i->condition->type != ExprType::BINARY) return "";
		auto *c = static_cast<BinExpr *>(i->condition);
		if ((c->op != TokenType::LT && c->op != TokenType::LTE) || c->right->type != ExprType::NUMBER || (c->left->type != ExprType::CALL && c->left->type != ExprType::METHOD_CALL)) return "";
		auto *n = static_cast<NumberExpr *>(c->right);
		if (!(n->val > 0)) return "";
		const Resolved *r = c->left->res;
		if (!r || !((r->kind == Resolved::Builtin && r->name == "abs") || (r->kind == Resolved::ModuleFunction && r->owner == "Math" && r->name == "Abs"))) return "";
		const auto &as = c->left->type == ExprType::CALL ? static_cast<CallExpr *>(c->left)->args : static_cast<MethodCallExpr *>(c->left)->args;
		if (as.size() != 1 || as[0]->type != ExprType::VAR) return "";
		const std::string &w = static_cast<VarExpr *>(as[0])->name;
		if (!vis.count(w) || declared[w] != 1) return "";
		const StmtType last = i->body.back()->type;
		return last == StmtType::RETURN || last == StmtType::SKIP || last == StmtType::CONTINUE || last == StmtType::BREAK || last == StmtType::THROW ? w : "";
	};
	std::function<void(const std::vector<Stmt *> &, std::set<std::string>)> block = [&](const std::vector<Stmt *> &ss, std::set<std::string> vis) {
		std::set<std::string> safe; // the guards so far in this block
		for (Stmt *s : ss) {
			if (!safe.empty()) visitStmt(s, [](Stmt *) {}, [&](Expr *x) {
				if (x->type == ExprType::BINARY && static_cast<BinExpr *>(x)->op == TokenType::SLASH && static_cast<BinExpr *>(x)->right->type == ExprType::VAR && safe.count(static_cast<VarExpr *>(static_cast<BinExpr *>(x)->right)->name)) divSafe.insert(static_cast<BinExpr *>(x)->right);
			});
			const std::string w = guard(s, vis);
			if (!w.empty()) safe.insert(w);
			switch (s->type) {
			case StmtType::IF: { auto *i = static_cast<IfStmt *>(s); block(i->body, vis); for (auto &e : i->elifs) block(e.second, vis); block(i->elseBody, vis); break; }
			case StmtType::FOR_EACH: block(static_cast<ForEachStmt *>(s)->body, vis); break;
			case StmtType::WHILE: block(static_cast<WhileStmt *>(s)->body, vis); break;
			case StmtType::LET: if (static_cast<LetStmt *>(s)->isConst) vis.insert(static_cast<LetStmt *>(s)->name); break;
			default: break;
			}
		}
	};
	std::set<std::string> constParams;
	for (auto &p : f->params) if (p.isConst) constParams.insert(p.name);
	block(f->body, constParams);
}

Expr *Emitter::tempRoot(Expr *x) {
	bool part = false, top = true;
	for (; x; top = false) {
		if (dtorWrap.count(x)) return nullptr; // its value is taken and the object destroyed at once (ex)
		if (splitPiece(x)) { if (top) return nullptr; part = true; break; } // a new string, not an element of a list
		if (x->type == ExprType::GET) { x = static_cast<GetExpr *>(x)->object; part = true; }
		else if (x->type == ExprType::INDEX) { x = static_cast<IndexExpr *>(x)->base; part = true; }
		else if (x->type == ExprType::METHOD_CALL && (aliasMutKind(static_cast<MethodCallExpr *>(x)) & 1)) x = static_cast<MethodCallExpr *>(x)->object; // returns its receiver
		else break;
	}
	if (!x || !part || !x->sty || x->type == ExprType::VAR || rawEm.count(x)) return nullptr;
	const K k = kindOf(x->sty);
	return (k == K::O && x->sty->k == TK::Class) || heldKind(k) ? x : nullptr;
}

Emitter::TempObj::TempObj(Emitter &em, Expr *x) : e(em) {
	Expr *o = e.tempRoot(x);
	if (!o) return;
	Em v = e.ex(o);
	const std::string t = e.tmp("owner");
	pre = "auto &&" + t + " = " + v.c + "; "; // a new value lives as long as the name
	v.c = t;
	if (!v.ty) v.ty = o->sty;
	e.rawEm[o] = v;
	obj = o;
}

bool Emitter::holdPlace(Expr *base, std::string &bind, std::string &place) {
	TempObj owner(*this, base);
	if (owner.obj) { place = ex(base).c; bind = owner.pre; if (base->type == ExprType::INDEX && !pinned.count(place)) { std::string b2; if (holdPlace(base, b2, place)) bind += b2; } return true; }
	const std::string c = ex(base).c;
	auto whole = [&](size_t open) { // the parenthesis opened at `open` closes at the end of the text
		int depth = 0;
		for (size_t i = open; i < c.size(); i++) {
			if (c[i] == '"' || c[i] == '\'') return false;
			if (c[i] == '(') depth++;
			if (c[i] == ')' && --depth == 0) return i + 1 == c.size();
		}
		return false;
	};
	if (pinned.count(c)) { place = c; return true; }
	const std::string k = tmp("held");
	if (c.compare(0, 7, "ys::dr(") == 0 && whole(6)) { bind = "auto " + k + " = " + c.substr(7, c.size() - 8) + "; "; pinned.insert(place = "ys::dr(" + k + ")"); return true; }
	if (c.compare(0, 2, "(*") == 0 && whole(0)) { bind = "auto " + k + " = " + c.substr(2, c.size() - 3) + "; "; pinned.insert(place = "(*" + k + ")"); return true; }
	if (base->type != ExprType::VAR && base->type != ExprType::GET) return false;
	if (c.size() > 4 && c.compare(c.size() - 4, 4, ".r()") == 0) { bind = "auto " + k + " = " + c.substr(0, c.size() - 4) + ".cell(); "; pinned.insert(place = "(*" + k + ")"); return true; }
	if (!pinsOn() && !(strPins && base->sty && base->sty->k == TK::Str)) return false;
	if (base->type == ExprType::GET) {
		auto *g = static_cast<GetExpr *>(base);
		StaticRef sr;
		if (!staticRefOf(g, sr) && isPlainCls(g->object->sty) && simpleObj(g->object) && !(g->object->type == ExprType::VAR && static_cast<VarExpr *>(g->object)->name == "self")) bind = "const auto " + tmp("owner") + " = " + ex(g->object).c + "; "; // the object stays as long as its field is held
	}
	bind += "ys::Pin " + k + "(" + c + "); ";
	pinned.insert(place = k + ".r()");
	return true;
}

bool Emitter::holdFor(Expr *x, const std::vector<Expr *> &later, std::string &pre, std::string &c) {
	if (!x || !x->sty || !(x->type == ExprType::VAR || x->type == ExprType::GET || x->type == ExprType::INDEX) || !heldKind(kindOf(x->sty)) || !rebinds(effOf(later), x, false)) return false;
	std::string bind, place;
	if (!holdPlace(x, bind, place)) return false;
	pre += bind;
	c = place;
	return true;
}

std::string Emitter::hoist(Expr *&slot) {
	bool calls = false;
	if (!slot || !slot->sty || slot->type == ExprType::LAMBDA || slot->type == ExprType::RANGE || slot->type == ExprType::SLICE || slot->type == ExprType::SPREAD) return "";
	visit(slot, [&](Expr *x) { if (x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL) calls = true; });
	if (!calls) return "";
	const K k = kindOf(slot->sty);
	const std::string nm = "__arg" + std::to_string(++uniq);
	std::string text;
	bool cell = isCellKind(k);
	if (cell) text = "auto ";
	else if (k == K::I || k == K::F || k == K::B || k == K::FX || k == K::O) text = cppT(slot->sty) + " ";
	else unsup("a call as the argument while it stores a new list, dict or set where this one is", slot->line, slot->col);
	std::string val = cell ? handle(slot, slot->sty) : "";
	if (!cell) {
		Em e = ex(slot);
		if (e.k != k || (e.big && !safeInt(slot))) unsup("a call as the argument while it stores a new list, dict or set where this one is", slot->line, slot->col);
		Sink sk{"ys::S_TYPED", "", slot->line, slot->col};
		val = conv(e, k, sk, slot->line, slot->col, slot->sty);
	}
	VarInfo &vi = declare(nm, k, false, slot->line, slot->col, slot->sty);
	vi.cpp = tmp("arg");
	vi.boxed = cell;
	auto *v = new VarExpr(nm);
	v->sty = slot->sty; v->line = slot->line; v->col = slot->col;
	slot = v;
	return text + vi.cpp + " = " + val + "; ";
}

std::string Emitter::rebindTo(const std::string &place, K k, const std::string &val) {
	return (heldKind(k) && pinsOn()) || (k == K::S && (pinsOn(), strPins)) ? "ys::rebind(" + place + ", " + val + ")" : place + " = " + val;
}

bool Emitter::pinsOn() {
	if (pinState >= 0) return pinState;
	pinState = 0;
	bool on = false;
	auto check = [&](Expr *base, const std::vector<Expr *> &w) { if (!on && base && (base->type == ExprType::VAR || base->type == ExprType::GET) && base->sty && rebinds(effOf(w), base, true)) on = true; };
	std::function<void(const std::vector<Stmt *> &)> walk;
	std::function<void(Expr *)> node = [&](Expr *x) {
		if (on && strPins) return;
		switch (x->type) {
		case ExprType::INDEX: check(static_cast<IndexExpr *>(x)->base, {static_cast<IndexExpr *>(x)->index}); break;
		case ExprType::METHOD_CALL: {
			auto *m = static_cast<MethodCallExpr *>(x);
			check(m->object, m->args);
			if (!strPins && m->object->type == ExprType::VAR && !m->args.empty() && m->object->sty && m->object->sty->k == TK::Str && aliasMutKind(m) && rebinds(effOf(m->args), m->object, true, true)) strPins = true;
			break;
		}
		case ExprType::CALL: { auto &as = static_cast<CallExpr *>(x)->args; for (size_t i = 0; i + 1 < as.size(); i++) check(as[i], std::vector<Expr *>(as.begin() + i + 1, as.end())); break; }
		case ExprType::COMPREHENSION: {
			auto *c = static_cast<CompExpr *>(x);
			std::vector<Expr *> w = {c->expression, c->valueExpr, c->filter};
			for (auto &cl : c->rest) { w.push_back(cl.iterable); w.push_back(cl.cond); }
			check(c->iterable, w);
			for (auto &cl : c->rest) check(cl.iterable, w);
			break;
		}
		case ExprType::LAMBDA: walk(static_cast<LambdaExpr *>(x)->body); break;
		case ExprType::BINARY: check(static_cast<BinExpr *>(x)->left, {static_cast<BinExpr *>(x)->right}); break;
		case ExprType::FSTRING: { auto &ps = static_cast<FStringExpr *>(x)->parts; for (size_t i = 0; i + 1 < ps.size(); i++) check(ps[i], std::vector<Expr *>(ps.begin() + i + 1, ps.end())); break; }
		default: break;
		}
	};
	walk = [&](const std::vector<Stmt *> &b) {
		visitStmts(b, [&](Stmt *s) {
			if (on && strPins) return;
			if (s->type == StmtType::ASSIGN) { auto *a = static_cast<AssignStmt *>(s); if (a->target->type == ExprType::INDEX) check(static_cast<IndexExpr *>(a->target)->base, {a->value, static_cast<IndexExpr *>(a->target)->index}); }
			else if (s->type == StmtType::FOR_EACH) {
				auto *f = static_cast<ForEachStmt *>(s);
				Eff e;
				visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) { effNode(e, x); });
				for (Expr *c : f->collections) {
					if (c && (c->type == ExprType::VAR || c->type == ExprType::GET) && rebinds(e, c, true)) on = true;
					const SType *ct = c && c->sty ? classOfType(c->sty) : nullptr; // `return self.field` as __traverse__
					FuncStmt *tf = ct && classes.count(ct->name) ? findDunder(&classes[ct->name], "__traverse__") : nullptr;
					if (tf && tf->body.size() == 1 && tf->body[0]->type == StmtType::RETURN) { Expr *r = static_cast<ReturnStmt *>(tf->body[0])->value; if (r && r->type == ExprType::GET && rebinds(e, r, true)) on = true; }
				}
			}
			else if (s->type == StmtType::FUNC) walk(static_cast<FuncStmt *>(s)->body);
			else if (s->type == StmtType::CLASS) { auto *c = static_cast<ClassStmt *>(s); for (auto *cb : {&c->publicBody, &c->privateBody, &c->protectedBody}) walk(*cb); }
		}, node);
	};
	walk(*progPtr);
	pinState = on;
	return pinState;
}

bool Emitter::localArg(Expr *x, K want) {
		if (x->type != ExprType::VAR) return false;
		VarInfo *vi = find(static_cast<VarExpr *>(x)->name);
		if (!vi || vi->global || vi->boxed || vi->isAlias || vi->dyn || vi->eref || vi->capBoxed || vi->viaRef || vi->refElem || vi->constRef || vi->k != want) return false;
		return !refCaptured(static_cast<VarExpr *>(x)->name);
	}

bool Emitter::refCaptured(const std::string &n) {
	if (!cur || !cur->f) return false;
	auto it = capWrittenIn.find(cur->f);
	if (it == capWrittenIn.end()) it = capWrittenIn.emplace(cur->f, capWritten(cur->f->body)).first;
	return it->second.count(n) > 0;
}

void Emitter::computeKeepOpt(const std::vector<Stmt *> &program) {
		keepOpt = true;
		std::set<std::string> globalNames, refVars;
		std::vector<const std::vector<Stmt *> *> bodies{&program}; // (`visitStmts` does not enter functions and classes)
		auto add = [&](FuncStmt *f) { bodies.push_back(&f->body); for (auto &p : f->params) if (p.mode == CopyMode::REF) refVars.insert(p.name); };
		std::vector<const std::vector<Stmt *> *> programs{&program}; // the imported modules too (sp6): their names and bodies are taken together, which is the more careful reading of every rule below
		for (auto &m : mods) { programs.push_back(&m.program); bodies.push_back(&m.program); }
		for (const std::vector<Stmt *> *prog : programs)
		for (Stmt *st : *prog) {
			if (st->type == StmtType::LET) globalNames.insert(static_cast<LetStmt *>(st)->name);
			else if (st->type == StmtType::MULTI_LET) for (auto &n : static_cast<MultiLetStmt *>(st)->names) globalNames.insert(n);
			else if (st->type == StmtType::FUNC) add(static_cast<FuncStmt *>(st));
			else if (st->type == StmtType::CLASS) {
				auto *c = static_cast<ClassStmt *>(st);
				for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody}) {
					bodies.push_back(body);
					for (Stmt *ms : *body) if (ms->type == StmtType::FUNC) add(static_cast<FuncStmt *>(ms));
				}
			}
		}
		auto each = [&](const std::vector<Stmt *> &b, const std::function<void(Stmt *)> &sf, const std::function<void(Expr *)> &ef) { // with the bodies of closures
			std::function<void(Expr *)> deep = [&](Expr *x) { ef(x); if (x->type == ExprType::LAMBDA) visitStmts(static_cast<LambdaExpr *>(x)->body, sf, deep); };
			visitStmts(b, sf, deep);
		};
		for (auto *b : bodies)
			each(*b, [&](Stmt *st) { if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->value && static_cast<LetStmt *>(st)->value->type == ExprType::OWNERSHIP) refVars.insert(static_cast<LetStmt *>(st)->name); }, [&](Expr *x) {
				auto name = [&](Expr *e) {
					if (e && e->type == ExprType::OWNERSHIP) e = static_cast<OwnershipExpr *>(e)->expr;
					if (e && e->type == ExprType::VAR) refVars.insert(static_cast<VarExpr *>(e)->name);
				};
				if (x->type == ExprType::LAMBDA) { // the closure can give a variable it holds by reference another object while a method of the old one runs
					auto *l = static_cast<LambdaExpr *>(x);
					for (auto &p : l->params) if (p.mode == CopyMode::REF) refVars.insert(p.name);
					for (auto &c : l->captures) if (c.mode == CopyMode::REF) { if (c.wildcard) usedNames(l->body, refVars); else refVars.insert(c.name); }
				}
				if (x->type == ExprType::OWNERSHIP) name(x);
				const std::vector<Expr *> *args = nullptr;
				if (x->type == ExprType::CALL && x->res && x->res->decl) args = &static_cast<CallExpr *>(x)->args;
				else if (x->type == ExprType::METHOD_CALL && x->res && x->res->decl) args = &static_cast<MethodCallExpr *>(x)->args;
				if (args)
					for (size_t i = 0; i < args->size() && i < x->res->decl->params.size(); i++)
						if (x->res->decl->params[i].mode == CopyMode::REF) name((*args)[i]);
			});
		for (auto *b : bodies)
			each(*b, [&](Stmt *st) { if (st->type == StmtType::FOR_EACH) for (bool flag : static_cast<ForEachStmt *>(st)->isRef) if (flag) keepOpt = false; }, [&](Expr *x) {
				if (x->type == ExprType::METHOD_CALL) {
					auto *m = static_cast<MethodCallExpr *>(x);
					bool safe = false;
					if (m->res && m->res->kind == Resolved::SuperCall) safe = true;
					else if (m->res && m->res->kind == Resolved::Method && m->object->type == ExprType::VAR) {
						const std::string &n = static_cast<VarExpr *>(m->object)->name;
						safe = n == "self" || (!globalNames.count(n) && !refVars.count(n));
					}
					if (!safe) unsafeKeep.insert(m->method);
				}
			});
	}

void Emitter::computePure() {
		if (pureDone) return;
		pureDone = true;
		if (!mods.empty() || !copyClasses.empty()) return;
		auto &globalNames = pGlobals;
		for (Stmt *st : (*progPtr))
			if (st->type == StmtType::LET) globalNames.insert(static_cast<LetStmt *>(st)->name);
			else if (st->type == StmtType::MULTI_LET) for (auto &n : static_cast<MultiLetStmt *>(st)->names) globalNames.insert(n);
		auto &byName = pByName; // methods by name
		std::vector<const FuncStmt *> cand;
		for (auto &kv : fns) {
			const FuncStmt *f = kv.first;
			FnInfo &fi = kv.second;
			if (fi.isCtor || !fi.f || f->name.compare(0, 2, "__") == 0 || f->hasCaptures || f->isCached || !f->captures.empty()) continue;
			bool okParams = true;
			for (auto &p : f->params) if (p.mode != CopyMode::SHALLOW || p.isVariadic || p.isKwargs || !p.sty) okParams = false;
			if (!okParams) continue;
			cand.push_back(f);
		}
		for (auto &kv : fns) if (kv.second.cls) byName[kv.first->name].push_back(kv.first);
		for (const FuncStmt *f : cand) pureFns.insert(f);
		pExprOk = [this](Expr *e, const FuncStmt *self) -> bool {
			auto &exprOk = pExprOk;
			auto &gNames = pGlobals;
			auto &mByName = pByName;
			if (!e) return true;
			if (e->res && (e->res->kind == Resolved::Magic || e->res->kind == Resolved::MagicReverse)) return false;
			switch (e->type) {
			case ExprType::NUMBER: case ExprType::BOOL: case ExprType::STRING: return true;
			case ExprType::VAR: return true;
			case ExprType::GET: { auto *g = static_cast<GetExpr *>(e); return isPlainCls(g->object->sty) && exprOk(g->object, self); }
			case ExprType::BINARY: {
				auto *b = static_cast<BinExpr *>(e);
				if (b->op == TokenType::COLON || !b->left || !b->right) return false;
				if (b->op == TokenType::IS || b->op == TokenType::IS_NOT) return exprOk(b->left, self) && (b->right->type == ExprType::VAR || b->right->type == ExprType::NUMBER);
				if (!b->left->sty || !b->right->sty || !scalarKind(kindOf(b->left->sty)) || !scalarKind(kindOf(b->right->sty))) return false;
				return exprOk(b->left, self) && exprOk(b->right, self);
			}
			case ExprType::TERNARY: { auto *t = static_cast<TernaryExpr *>(e); return exprOk(t->condition, self) && exprOk(t->trueBranch, self) && exprOk(t->falseBranch, self); }
			case ExprType::INDEX: {
				auto *ix = static_cast<IndexExpr *>(e);
				if (!ix->base->sty || !ix->index->sty || ix->index->type == ExprType::RANGE || ix->index->type == ExprType::SLICE) return false;
				K bk = kindOf(ix->base->sty);
				return (scalarListKind(bk) || bk == K::S) && scalarKind(kindOf(ix->index->sty)) && exprOk(ix->base, self) && exprOk(ix->index, self);
			}
			case ExprType::INC_DEC: {
				auto *x = static_cast<IncDecExpr *>(e);
				return x->expr->type == ExprType::VAR && x->expr->sty && scalarKind(kindOf(x->expr->sty)) && !gNames.count(static_cast<VarExpr *>(x->expr)->name);
			}
			case ExprType::CALL: {
				auto *c = static_cast<CallExpr *>(e);
				if (c->callee || !c->res) return false;
				for (auto *a : c->args) if (!exprOk(a, self)) return false;
				if (c->res->kind == Resolved::Builtin) {
					if (c->name != "length" || c->args.size() != 1 || !c->args[0]->sty) return false;
					K ak = kindOf(c->args[0]->sty);
					return scalarListKind(ak) || ak == K::S || ak == K::LO;
				}
				return userFn(c->res) && c->res->decl && pureFns.count(c->res->decl);
			}
			case ExprType::METHOD_CALL: {
				auto *m = static_cast<MethodCallExpr *>(e);
				if (!m->res || !m->res->decl || !isPlainCls(m->object->sty) || !exprOk(m->object, self)) return false;
				for (auto *a : m->args) if (!exprOk(a, self)) return false;
				if (m->res->kind == Resolved::SuperCall) return pureFns.count(m->res->decl) > 0;
				if (m->res->kind != Resolved::Method) return false;
				auto it = mByName.find(m->method);
				if (it == mByName.end()) return false;
				for (const FuncStmt *g : it->second) if (!pureFns.count(g)) return false;
				return true;
			}
			default: return false;
			}
		};
		pBlockOk = [this](const std::vector<Stmt *> &body, const FuncStmt *self, const std::set<std::string> &refParams) -> bool {
			auto &gNames = pGlobals;
			auto &exprOk = pExprOk;
			auto &blockOk = pBlockOk;
			for (Stmt *st : body) {
				switch (st->type) {
				case StmtType::LET: {
					auto *l = static_cast<LetStmt *>(st);
					if (l->asNarrow || l->name.compare(0, 5, "self.") == 0 || !l->value || l->value->type == ExprType::OWNERSHIP || !exprOk(l->value, self)) return false;
					break;
				}
				case StmtType::ASSIGN: {
					auto *a = static_cast<AssignStmt *>(st);
					if (a->lockType || !exprOk(a->value, self) || !a->target->sty) return false;
					if (a->target->type == ExprType::VAR) {
						const std::string &n = static_cast<VarExpr *>(a->target)->name;
						if (n == "self" || gNames.count(n) || refParams.count(n)) return false;
					} else if (a->target->type == ExprType::GET) {
						auto *g = static_cast<GetExpr *>(a->target);
						if (!scalarKind(kindOf(a->target->sty)) || !isPlainCls(g->object->sty) || !exprOk(g->object, self)) return false;
					} else if (a->target->type == ExprType::INDEX) {
						auto *ix = static_cast<IndexExpr *>(a->target);
						if (!ix->base->sty || !scalarListKind(kindOf(ix->base->sty)) || !exprOk(a->target, self)) return false;
					} else return false;
					break;
				}
				case StmtType::RETURN: if (!exprOk(static_cast<ReturnStmt *>(st)->value, self)) return false; break;
				case StmtType::EXPR: if (!exprOk(static_cast<ExprStmt *>(st)->expr, self)) return false; break;
				case StmtType::BREAK: case StmtType::CONTINUE: break;
				case StmtType::IF: {
					auto *i = static_cast<IfStmt *>(st);
					if (!exprOk(i->condition, self) || !blockOk(i->body, self, refParams) || !blockOk(i->elseBody, self, refParams)) return false;
					for (auto &el : i->elifs) if (!exprOk(el.first, self) || !blockOk(el.second, self, refParams)) return false;
					break;
				}
				case StmtType::WHILE: if (!exprOk(static_cast<WhileStmt *>(st)->condition, self) || !blockOk(static_cast<WhileStmt *>(st)->body, self, refParams)) return false; break;
				case StmtType::DO_WHILE: if (!exprOk(static_cast<DoWhileStmt *>(st)->condition, self) || !blockOk(static_cast<DoWhileStmt *>(st)->body, self, refParams)) return false; break;
				case StmtType::FOR: {
					auto *f = static_cast<ForStmt *>(st);
					if (!exprOk(f->condition, self) || !blockOk(f->inits, self, refParams) || !blockOk(f->steps, self, refParams) || !blockOk(f->body, self, refParams)) return false;
					break;
				}
				case StmtType::FOR_EACH: {
					auto *f = static_cast<ForEachStmt *>(st);
					for (bool b : f->isRef) if (b) return false;
					for (Expr *c : f->collections) {
						if (c->type != ExprType::RANGE) return false;
						auto *r = static_cast<RangeExpr *>(c);
						if ((r->start && !exprOk(r->start, self)) || (r->end && !exprOk(r->end, self)) || (r->step && !exprOk(r->step, self))) return false;
					}
					if (!blockOk(f->body, self, refParams)) return false;
					break;
				}
				default: return false;
				}
			}
			return true;
		};
		for (bool changed = true; changed;) {
			changed = false;
			for (const FuncStmt *f : cand) {
				if (!pureFns.count(f)) continue;
				std::set<std::string> refParams;
				for (auto &p : f->params) if (p.mode == CopyMode::REF) refParams.insert(p.name);
				if (!pBlockOk(f->body, f, refParams)) { pureFns.erase(f); changed = true; }
			}
		}
		for (auto &kv : byName) {
			bool all = true;
			for (const FuncStmt *g : kv.second) if (!pureFns.count(g)) all = false;
			if (all) pureMethodNames.insert(kv.first);
		}
	}

bool Emitter::escMentions(Expr *e, const std::string &n) { // total: an unknown or unwalked node counts as a mention
		bool hit = false;
		std::function<void(Expr *)> go = [&](Expr *x) {
			if (!x || hit) return;
			if (x->type == ExprType::LAMBDA) { hit = true; return; }
			if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == n) { hit = true; return; }
			if (x->type == ExprType::CALL && static_cast<CallExpr *>(x)->name == n) { hit = true; return; }
			kids(x, go);
		};
		go(e);
		return hit;
	}

	// every use of the name n (a stack candidate, or `self` inside a method) in body keeps the object where it is. self: method mode (`self`)
bool Emitter::escBodyOk(const std::vector<Stmt *> &body, const std::string &n, bool selfMode, const Stmt *decl, std::set<const FuncStmt *> &seen) {
		bool ok = true;
		std::set<const Expr *> allowed;
		std::vector<const Expr *> vars;
		visitStmts(body, [&](Stmt *st) {
			switch (st->type) {
			case StmtType::FUNC: case StmtType::CLASS: case StmtType::IMPORT: ok = false; break;
			case StmtType::LET: if (static_cast<LetStmt *>(st)->name == n && st != decl) ok = false; break;
			case StmtType::MULTI_LET: for (auto &x : static_cast<MultiLetStmt *>(st)->names) if (x == n) ok = false; break;
			case StmtType::FOR_EACH: for (auto &x : static_cast<ForEachStmt *>(st)->loopVars) if (x == n) ok = false; break;
			case StmtType::TRY: for (auto &c : static_cast<TryStmt *>(st)->catches) if (c.binding == n) ok = false; break;
			default: break;
			}
		}, [&](Expr *x) {
			if (!ok) return;
			switch (x->type) {
			case ExprType::VAR: if (static_cast<VarExpr *>(x)->name == n) vars.push_back(x); break;
			case ExprType::CALL: if (static_cast<CallExpr *>(x)->name == n) ok = false; break;
			case ExprType::LAMBDA: case ExprType::SET: case ExprType::TUPLE: case ExprType::VECTOR: case ExprType::DICT: case ExprType::SPREAD:
				if (escMentions(x, n)) ok = false;
				break;
			case ExprType::OWNERSHIP: { Expr *r = escRoot(static_cast<OwnershipExpr *>(x)->expr); if (r && r->type == ExprType::VAR && static_cast<VarExpr *>(r)->name == n) ok = false; break; }
			case ExprType::GET: {
				auto *g = static_cast<GetExpr *>(x);
				if (g->object->type != ExprType::VAR || static_cast<VarExpr *>(g->object)->name != n) break;
				if (!g->sty || (!selfMode && !escValueKind(kindOf(g->sty)))) { ok = false; break; }
				allowed.insert(g->object);
				break;
			}
			case ExprType::METHOD_CALL: {
				auto *m = static_cast<MethodCallExpr *>(x);
				if (m->res && m->res->kind == Resolved::SuperCall) { ok = false; break; }
				if (m->object->type != ExprType::VAR || static_cast<VarExpr *>(m->object)->name != n) break;
				if (!m->res || m->res->kind != Resolved::Method || !m->res->decl) { ok = false; break; }
				auto it = fns.find(m->res->decl);
				if (it == fns.end() || !it->second.cls || it->second.isCtor || it->second.retFld || it->second.retElem >= 0) { ok = false; break; }
				if (!selfMode) { K rk = it->second.ret; if (!(rk == K::I || rk == K::F || rk == K::B || rk == K::N || rk == K::S)) { ok = false; break; } }
				if (!escSelfSafe(it->second.f, seen)) { ok = false; break; }
				allowed.insert(m->object);
				break;
			}
			default: break;
			}
		});
		if (!ok) return false;
		for (const Expr *v : vars) if (!allowed.count(v)) return false;
		return true;
	}

bool Emitter::escSelfSafe(const FuncStmt *f, std::set<const FuncStmt *> &seen) { // the body lets `self` go nowhere (a cycle of calls is assumed safe: it only adds uses that are checked once)
		if (seen.count(f)) return true;
		seen.insert(f);
		if (!f || f->hasCaptures || f->isCached || !f->captures.empty()) return false;
		for (auto &p : f->params) if (p.name == "self" || (p.defaultValue && escMentions(p.defaultValue, "self"))) return false;
		return escBodyOk(f->body, "self", true, nullptr, seen);
	}

	// the stack candidates of function f
std::set<std::string> Emitter::stackObjects(FuncStmt *f) {
		std::set<std::string> res;
		if (!proofsOn || !mods.empty() || !copyClasses.empty() || f->hasCaptures || !f->captures.empty()) return res;
		std::vector<LetStmt *> cands;
		visitStmts(f->body, [&](Stmt *st) {
			if (st->type != StmtType::LET) return;
			auto *l = static_cast<LetStmt *>(st);
			if (l->isConst || l->asNarrow || !l->value || !l->sty || l->value->type != ExprType::CALL || l->name.compare(0, 5, "self.") == 0 || l->name.compare(0, 4, "obj.") == 0) return;
			auto *c = static_cast<CallExpr *>(l->value);
			if (c->callee || !c->res || c->res->kind != Resolved::Constructor || kindOf(l->sty) != K::O) return;
			auto ci = classes.find(c->res->owner);
			if (ci == classes.end()) return;
			const CInfo &C = ci->second;
			if (gValCls.count(C.name)) return; // (held in place: a local of it is on the stack already)
			if (C.fam || C.par || !C.parents.empty() || C.mro.size() != 1 || isErrC(&C) || !C.errRoot.empty() || !C.decl) return;
			for (FuncStmt *m : C.methods) if (m->name.compare(0, 2, "__") == 0 && m->name != "__construct__") return;
			if (!C.statics.empty()) return;
			long long arrBytes = 0; // a big array field in a frame that can reach itself ends the 64 KB stack of a task (same cap as stackListLocals)
			for (LetStmt *fl : allFields(C)) if (fl->sty && isStackArray(fl->sty)) arrBytes += nativeBytes(fl->sty);
			if (arrBytes > 512) return;
			FuncStmt *d = const_cast<FuncStmt *>(c->res->decl);
			if (d) { // a public constructor of this class (a private one from inside the class is left alone)
				bool pub = false;
				for (Stmt *s : C.decl->publicBody) if (s == d) pub = true;
				if (!pub || !fns.count(d) || fns[d].cls != &C) return;
			} else if (!C.ctors.empty()) return;
			cands.push_back(l);
		}, [](Expr *) {});
		for (LetStmt *l : cands) {
			bool dup = false;
			for (auto &p : f->params) if (p.name == l->name) dup = true;
			if (dup) continue;
			auto *c = static_cast<CallExpr *>(l->value);
			CInfo &C = classes[c->res->owner];
			std::set<const FuncStmt *> seen;
			bool ok = true;
			if (const FuncStmt *d = c->res->decl) ok = escSelfSafe(d, seen);
			for (LetStmt *fl : allFields(C)) if (fl->value && escMentions(fl->value, "self")) ok = false;
			if (ok && escBodyOk(f->body, l->name, false, l, seen)) res.insert(l->name);
		}
		return res;
	}

	// The local `dict[str, V]` (V an int, float or bool) of function f that can be a ys::ChDict: made by `{}`, declared once, and every mention is
	// `d[s[i]] = v` (plain assignment) or `d.get(s[i], dflt)` with s a string and the key one indexing. Then the insertion order, the count and the keys are never seen,
	// and a one-byte key is all there is (the emitter already makes these two forms by byte, dput_ch / dget_ch). A mention anywhere else (a loop, a print, `@d`, `$d`, a call,
	// a return, `length`, `is in`, `del`, a rebinding, a lambda or nested function) keeps the dict as it is.
std::set<std::string> Emitter::chDictLocals(FuncStmt *f) {
		std::set<std::string> res;
		if (!proofsOn || f->hasCaptures || !f->captures.empty()) return res;
		std::map<std::string, int> declared;
		std::map<std::string, LetStmt *> cands;
		bool bail = false;
		for (auto &p : f->params) declared[p.name]++;
		auto oneStr = [&](Expr *e) { // `s[i]`: one indexing of a string by an int
			if (!e || e->type != ExprType::INDEX) return false;
			auto *ix = static_cast<IndexExpr *>(e);
			if (!ix->base->sty || kindOf(ix->base->sty) != K::S || !ix->index->sty || ix->index->type == ExprType::RANGE || ix->index->type == ExprType::SLICE) return false;
			return kindOf(ix->index->sty) == K::I && !bigT(ix->index->sty);
		};
		std::set<const Expr *> allowed;
		visitStmts(f->body, [&](Stmt *st) {
			switch (st->type) {
			case StmtType::LET: {
				auto *l = static_cast<LetStmt *>(st);
				declared[l->name]++;
				if (l->isConst || l->asNarrow || !l->value || !l->sty || l->value->type != ExprType::DICT || !static_cast<DictExpr *>(l->value)->items.empty()) break;
				if (l->name.find('.') != std::string::npos || l->sty->k != TK::Dict || l->sty->args.size() != 2 || isOrdered(l->sty)) break;
				TypeP kt = l->sty->args[0], vt = l->sty->args[1];
				K vk = kindOf(vt);
				if (!kt || !vt || kt->k != TK::Str || bigT(kt) || !(vk == K::I || vk == K::F || vk == K::B) || bigT(vt) || vt->k == TK::Union || dictCell(vt)) break;
				cands[l->name] = l;
				break;
			}
			case StmtType::MULTI_LET: for (auto &n : static_cast<MultiLetStmt *>(st)->names) declared[n]++; break;
			case StmtType::FOR_EACH: for (auto &n : static_cast<ForEachStmt *>(st)->loopVars) declared[n]++; break;
			case StmtType::TRY: for (auto &c : static_cast<TryStmt *>(st)->catches) if (!c.binding.empty()) declared[c.binding]++; break;
			case StmtType::FUNC: bail = true; break;
			case StmtType::ASSIGN: {
				auto *a = static_cast<AssignStmt *>(st);
				if (a->op == TokenType::ASSIGN && a->target->type == ExprType::INDEX) {
					auto *ix = static_cast<IndexExpr *>(a->target);
					K vk = a->value->sty ? kindOf(a->value->sty) : K::X;
					if (ix->base->type == ExprType::VAR && oneStr(ix->index) && (vk == K::I || vk == K::F || vk == K::B)) allowed.insert(ix->base);
				}
				break;
			}
			default: break;
			}
		}, [&](Expr *x) {
			if (x->type == ExprType::LAMBDA) bail = true;
			if (x->type == ExprType::METHOD_CALL) {
				auto *m = static_cast<MethodCallExpr *>(x);
				if (m->object->type == ExprType::VAR && m->method == "get" && m->args.size() == 2 && oneStr(m->args[0])) allowed.insert(m->object);
			}
		});
		if (bail) return res;
		for (auto &kv : cands) if (declared[kv.first] == 1) res.insert(kv.first);
		if (res.empty()) return res;
		visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) {
			if (x->type == ExprType::VAR && res.count(static_cast<VarExpr *>(x)->name) && !allowed.count(x)) res.erase(static_cast<VarExpr *>(x)->name);
		});
		return res;
	}

	// Can a call of f reach f again? Every call whose callee is not known by name (a function value, a hook that runs without a call in the text) counts as yes.
bool Emitter::reachesSelf(const FuncStmt *f) {
		directWrites(nullptr); // fills wMethods
		for (auto &kv : wMethods) if (isHookName(kv.first)) return true;
		std::vector<const std::vector<Stmt *> *> todo = {&f->body};
		std::set<const void *> seen;
		bool hit = false;
		auto add = [&](const FuncStmt *g) { if (!g || g == f) hit = true; else todo.push_back(&g->body); };
		std::function<void(Expr *)> expr = [&](Expr *x) {
			if (hit || (x->type != ExprType::CALL && x->type != ExprType::METHOD_CALL)) return;
			const Resolved *r = x->res;
			if (x->type == ExprType::CALL && static_cast<CallExpr *>(x)->callee) { hit = true; return; }
			if (!r) { if (x->type == ExprType::METHOD_CALL || static_cast<CallExpr *>(x)->name != "super") hit = true; return; }
			const std::vector<Expr *> &as = x->type == ExprType::CALL ? static_cast<CallExpr *>(x)->args : static_cast<MethodCallExpr *>(x)->args;
			switch (r->kind) {
			case Resolved::Builtin: case Resolved::BuiltinMethod: case Resolved::EnumMember:
				for (Expr *a : as) if (!a->sty || a->sty->k == TK::Func) hit = true; // `xs.map(g)` calls g
				break;
			case Resolved::ModuleFunction:
				for (Expr *a : as) if (!a->sty || a->sty->k == TK::Func) hit = true;
				if (r->decl) add(r->decl);
				break;
			case Resolved::Constructor: {
				auto ci = classes.find(r->owner);
				if (ci == classes.end()) { if (r->decl) add(r->decl); break; }
				for (CInfo *c : ci->second.mro) {
					for (LetStmt *l : allFields(*c)) if (l->value) visit(l->value, expr);
					for (const FuncStmt *g : c->ctors) add(g);
				}
				break;
			}
			case Resolved::FunctionValue: case Resolved::BoundMethod: case Resolved::UnboundMethod: hit = true; break;
			default: // a method: every one of that name in the same family
				if (r->kind == Resolved::SuperCall && !r->decl && r->name == "__construct__") break;
				add(r->decl);
				if (r->decl) if (auto m = wMethods.find(r->decl->name); m != wMethods.end()) for (const FuncStmt *g : m->second) if (sameTree(g, r->decl)) add(g);
			}
		};
		while (!todo.empty() && !hit) {
			const std::vector<Stmt *> *b = todo.back();
			todo.pop_back();
			if (!seen.insert(b).second) continue;
			visitStmts(*b, [&](Stmt *s) {
				if (s->type == StmtType::FUNC) todo.push_back(&static_cast<FuncStmt *>(s)->body);
				else if (s->type == StmtType::CLASS || s->type == StmtType::IMPORT) hit = true;
			}, expr);
		}
		return hit;
	}

	// The local `dict[int, V]` (V an int, float or bool) of function f that can be a ys::IDict (strict_rt_dict.hpp): made by `{}`, declared once, and every mention is `d[k] = v`
	// (plain assignment), `d.get(k, dflt)`, `length(d)` or `for [const] k, v in d` whose body does not write d. d is then never passed, returned, captured, deleted from or seen
	// by a reference, so the loop's view of its entries and the slot of an assignment cannot be moved by a later write. The frame grows by a kilobyte: not in a function that can call itself.
std::set<std::string> Emitter::idictLocals(FuncStmt *f) {
		std::set<std::string> res;
		if (!proofsOn || getenv("YS_NO_IDICT") || f->hasCaptures || !f->captures.empty()) return res;
		std::map<std::string, int> declared;
		std::map<std::string, LetStmt *> cands;
		std::set<std::string> loopWrites; // dicts that the body of a loop over them writes
		bool bail = false;
		for (auto &p : f->params) declared[p.name]++;
		std::set<const Expr *> allowed;
		visitStmts(f->body, [&](Stmt *st) {
			switch (st->type) {
			case StmtType::LET: {
				auto *l = static_cast<LetStmt *>(st);
				declared[l->name]++;
				if (l->isConst || l->asNarrow || !l->value || !l->sty || l->value->type != ExprType::DICT || !static_cast<DictExpr *>(l->value)->items.empty()) break;
				if (l->name.find('.') != std::string::npos || l->sty->k != TK::Dict || l->sty->args.size() != 2 || isOrdered(l->sty)) break;
				TypeP kt = l->sty->args[0], vt = l->sty->args[1];
				if (!kt || !vt || kt->k != TK::Int || bigT(kt) || kindOf(kt) != K::I) break;
				K vk = kindOf(vt);
				if (!(vk == K::I || vk == K::F || vk == K::B) || bigT(vt) || vt->k == TK::Union || dictCell(vt)) break;
				cands[l->name] = l;
				break;
			}
			case StmtType::MULTI_LET: for (auto &n : static_cast<MultiLetStmt *>(st)->names) declared[n]++; break;
			case StmtType::FOR_EACH: {
				auto *fe = static_cast<ForEachStmt *>(st);
				for (auto &n : fe->loopVars) declared[n]++;
				bool ref = false;
				for (bool r : fe->isRef) ref = ref || r;
				if (fe->collections.size() == 1 && fe->collections[0]->type == ExprType::VAR && !ref) {
					allowed.insert(fe->collections[0]);
					const std::string &dn = static_cast<VarExpr *>(fe->collections[0])->name;
					visitStmts(fe->body, [&](Stmt *b) {
						if (b->type == StmtType::ASSIGN && static_cast<AssignStmt *>(b)->target->type == ExprType::INDEX) {
							Expr *base = static_cast<IndexExpr *>(static_cast<AssignStmt *>(b)->target)->base;
							if (base->type == ExprType::VAR && static_cast<VarExpr *>(base)->name == dn) loopWrites.insert(dn);
						}
					}, [](Expr *) {});
				}
				break;
			}
			case StmtType::TRY: for (auto &c : static_cast<TryStmt *>(st)->catches) if (!c.binding.empty()) declared[c.binding]++; break;
			case StmtType::FUNC: bail = true; break;
			case StmtType::ASSIGN: {
				auto *a = static_cast<AssignStmt *>(st);
				if (a->op == TokenType::ASSIGN && a->target->type == ExprType::INDEX && static_cast<IndexExpr *>(a->target)->base->type == ExprType::VAR) allowed.insert(static_cast<IndexExpr *>(a->target)->base);
				break;
			}
			default: break;
			}
		}, [&](Expr *x) {
			if (x->type == ExprType::LAMBDA) bail = true;
			if (x->type == ExprType::METHOD_CALL) {
				auto *m = static_cast<MethodCallExpr *>(x);
				if (m->object->type == ExprType::VAR && m->method == "get" && m->args.size() == 2) allowed.insert(m->object);
			}
			if (x->type == ExprType::CALL) {
				auto *c = static_cast<CallExpr *>(x);
				if (!c->callee && c->res && c->res->kind == Resolved::Builtin && c->name == "length" && c->args.size() == 1 && c->args[0]->type == ExprType::VAR) allowed.insert(c->args[0]);
			}
		});
		if (bail) return res;
		for (auto &kv : cands) if (declared[kv.first] == 1 && !loopWrites.count(kv.first)) res.insert(kv.first);
		if (res.empty()) return res;
		visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) {
			if (x->type == ExprType::VAR && res.count(static_cast<VarExpr *>(x)->name) && !allowed.count(x)) res.erase(static_cast<VarExpr *>(x)->name);
		});
		if (!res.empty() && reachesSelf(f)) res.clear();
		return res;
	}

	// A float local that starts at 0.0 and is only changed by `x += n` / `x -= n` with an int n is an int64 while the function runs, and every read of it is `(double)x`: if the
	// sum of |n| over all turns of the counted loops (`for i in A..B` with literal bounds; a statement under any other loop spoils it) stays below 2**52, every partial
	// sum is an integer a double holds exactly, so the double sum and the int sum are the same number (a sum of 0 is +0.0 either way). The let, the updates and the reads are retyped in place.
void Emitter::intAccumulators(FuncStmt *f) {
		if (!proofsOn || getenv("YS_NO_INTACC") || f->hasCaptures || !f->captures.empty()) return;
		std::map<std::string, int> declared;
		std::map<std::string, LetStmt *> cands;
		bool bail = false;
		for (auto &p : f->params) declared[p.name]++;
		visitStmts(f->body, [&](Stmt *st) {
			switch (st->type) {
			case StmtType::LET: {
				auto *l = static_cast<LetStmt *>(st);
				declared[l->name]++;
				if (l->isConst || l->asNarrow || l->spec || !l->value || !l->sty || l->sty->k != TK::Float || kindOf(l->sty) != K::F || l->value->type != ExprType::NUMBER) break;
				auto *n = static_cast<NumberExpr *>(l->value);
				if (n->isFloat && n->val == 0.0 && !n->fw && !std::signbit(n->val)) cands[l->name] = l;
				break;
			}
			case StmtType::MULTI_LET: for (auto &n : static_cast<MultiLetStmt *>(st)->names) declared[n]++; break;
			case StmtType::FOR_EACH: for (auto &n : static_cast<ForEachStmt *>(st)->loopVars) declared[n]++; break;
			case StmtType::TRY: for (auto &c : static_cast<TryStmt *>(st)->catches) if (!c.binding.empty()) declared[c.binding]++; break;
			case StmtType::FUNC: case StmtType::CLASS: bail = true; break;
			default: break;
			}
		}, [&](Expr *x) {
			if (x->type == ExprType::LAMBDA) bail = true;
			else if (x->type == ExprType::COMPREHENSION) { // its variables are names of the function too
				auto *c = static_cast<CompExpr *>(x);
				std::vector<std::string> vs{c->varName};
				for (auto &cl : c->rest) vs.push_back(cl.var);
				for (auto &v : vs) for (size_t i = 0; i < v.size();) {
					size_t j = i;
					while (j < v.size() && (std::isalnum((unsigned char)v[j]) || v[j] == '_')) j++;
					if (j > i) declared[v.substr(i, j - i)]++;
					i = j + 1;
				}
			}
		});
		if (bail || cands.empty()) return;
		std::set<std::string> live;
		for (auto &kv : cands) if (declared[kv.first] == 1) live.insert(kv.first);
		if (live.empty()) return;
		// every mention is an update (the target of `+=` / `-=` with an int value) or a plain read
		std::set<const Expr *> reads, targets;
		std::map<std::string, std::vector<AssignStmt *>> updates;
		auto readOf = [&](Expr *x) { if (x && x->type == ExprType::VAR && live.count(static_cast<VarExpr *>(x)->name)) reads.insert(x); };
		visitStmts(f->body, [&](Stmt *st) {
			if (st->type == StmtType::ASSIGN) {
				auto *a = static_cast<AssignStmt *>(st);
				if (a->target->type == ExprType::VAR && live.count(static_cast<VarExpr *>(a->target)->name) && (a->op == TokenType::PLUS_EQ || a->op == TokenType::MINUS_EQ) && a->value && a->value->sty && a->value->sty->k == TK::Int && kindOf(a->value->sty) == K::I && !bigT(a->value->sty)) {
					targets.insert(a->target);
					updates[static_cast<VarExpr *>(a->target)->name].push_back(a);
				}
				if (a->op == TokenType::ASSIGN) readOf(a->value);
			} else if (st->type == StmtType::RETURN) readOf(static_cast<ReturnStmt *>(st)->value);
			else if (st->type == StmtType::LET) readOf(static_cast<LetStmt *>(st)->value);
		}, [&](Expr *x) {
			if (x->type == ExprType::BINARY && static_cast<BinExpr *>(x)->op != TokenType::COLON) { readOf(static_cast<BinExpr *>(x)->left); readOf(static_cast<BinExpr *>(x)->right); }
			else if (x->type == ExprType::CALL) {
				auto *c = static_cast<CallExpr *>(x);
				if (!c->callee && c->res && c->res->kind == Resolved::Builtin) for (Expr *a : c->args) readOf(a);
			}
		});
		visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) {
			if (x->type == ExprType::VAR && live.count(static_cast<VarExpr *>(x)->name) && !reads.count(x) && !targets.count(x)) live.erase(static_cast<VarExpr *>(x)->name);
		});
		// a statement of an update is itself visited with its target as a VAR: the target is in `targets`; any other statement that assigns the name is an ASSIGN with a VAR target not in `targets`
		visitStmts(f->body, [&](Stmt *st) {
			if (st->type == StmtType::ASSIGN && static_cast<AssignStmt *>(st)->target->type == ExprType::VAR && !targets.count(static_cast<AssignStmt *>(st)->target)) live.erase(static_cast<VarExpr *>(static_cast<AssignStmt *>(st)->target)->name);
			if (st->type == StmtType::MULTI_ASSIGN) for (Expr *t : static_cast<MultiAssignStmt *>(st)->targets) if (t->type == ExprType::VAR) live.erase(static_cast<VarExpr *>(t)->name);
		}, [&](Expr *x) { if (x->type == ExprType::INC_DEC && static_cast<IncDecExpr *>(x)->expr->type == ExprType::VAR) live.erase(static_cast<VarExpr *>(static_cast<IncDecExpr *>(x)->expr)->name); });
		if (live.empty()) return;
		// the number of turns of the counted loops around each update (0: not bounded)
		auto trips = [&](Stmt *st) -> long long {
			if (st->type != StmtType::FOR_EACH) return 0;
			auto *fe = static_cast<ForEachStmt *>(st);
			if (fe->collections.size() != 1 || fe->collections[0]->type != ExprType::RANGE) return 0;
			auto *r = static_cast<RangeExpr *>(fe->collections[0]);
			long long a, b, step = 1;
			auto lit = [](Expr *e, long long &v) { if (!e || e->type != ExprType::NUMBER || !e->sty || e->sty->k != TK::Int) return false; auto *n = static_cast<NumberExpr *>(e); if (n->isFloat || n->fw || n->raw.empty()) return false; char *end = nullptr; v = strtoll(n->raw.c_str(), &end, 0); return !*end && v > -(1LL << 40) && v < (1LL << 40); };
			if (!r->startInclusive || !lit(r->start, a) || !lit(r->end, b)) return 0;
			if (r->step && (!lit(r->step, step) || step < 1)) return 0;
			long long n = r->endInclusive ? (b >= a ? (b - a) / step + 1 : 0) : (b > a ? (b - a + step - 1) / step : 0);
			return n > 0 ? n : 1; // (a loop that never runs adds nothing: counted as one turn)
		};
		std::map<const Stmt *, std::vector<Stmt *>> around; // update -> the loops that contain it
		visitStmts(f->body, [&](Stmt *st) {
			if (st->type != StmtType::FOR_EACH && st->type != StmtType::WHILE && st->type != StmtType::DO_WHILE && st->type != StmtType::FOR) return;
			const std::vector<Stmt *> &body = st->type == StmtType::FOR_EACH ? static_cast<ForEachStmt *>(st)->body : st->type == StmtType::WHILE ? static_cast<WhileStmt *>(st)->body : st->type == StmtType::DO_WHILE ? static_cast<DoWhileStmt *>(st)->body : static_cast<ForStmt *>(st)->body;
			visitStmts(body, [&](Stmt *in) { around[in].push_back(st); }, [](Expr *) {});
			if (st->type == StmtType::FOR) { auto *fs = static_cast<ForStmt *>(st); visitStmts(fs->steps, [&](Stmt *in) { around[in].push_back(st); }, [](Expr *) {}); }
		}, [](Expr *) {});
		for (auto &kv : updates) {
			if (!live.count(kv.first)) continue;
			double sum = 0;
			for (AssignStmt *u : kv.second) {
				auto t = rf.term.find(u);
				if (t == rf.term.end()) { sum = 1e30; break; }
				double n = (double)t->second;
				for (Stmt *lp : around[u]) { long long k = trips(lp); if (!k) { n = 1e30; break; } n *= (double)k; }
				sum += n;
			}
			if (!(sum < 4503599627370496.0)) live.erase(kv.first); // 2**52
		}
		if (live.empty()) return;
		for (auto &n : live) {
			LetStmt *l = cands[n];
			accLets.insert(l);
			l->sty = tInt();
			auto *num = static_cast<NumberExpr *>(l->value);
			num->isFloat = false; num->val = 0; num->raw = "0"; num->sty = tInt();
			for (AssignStmt *u : updates[n]) { u->target->sty = tInt(); rf.safe.insert(u); }
		}
		visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::VAR && reads.count(x) && live.count(static_cast<VarExpr *>(x)->name)) accReads.insert(x); });
	}

	// A local list made by `[x] * N` (N a constant in 1..64, a list of int / float / bool) whose every mention is `v[i]` (read, store, compound store; not a slice),
	// `length(v)` or `for [const] e in v` is the same program as a stack_array[T, N]: the list can never be resized, shared, passed or returned, so its identity and
	// length are never seen, and the elements live in the frame instead of a malloc block. The let, its value and every mention are retyped in place.
void Emitter::stackListLocals(FuncStmt *f) {
		if (!proofsOn || getenv("YS_NO_STACKLIST") || f->hasCaptures || !f->captures.empty()) return;
		std::map<std::string, int> declared;
		std::map<std::string, LetStmt *> cands;
		bool bail = false;
		for (auto &p : f->params) declared[p.name]++;
		std::set<const Expr *> allowed;
		visitStmts(f->body, [&](Stmt *st) {
			switch (st->type) {
			case StmtType::LET: {
				auto *l = static_cast<LetStmt *>(st);
				declared[l->name]++;
				if (l->isConst || l->asNarrow || !l->value || !l->sty || l->value->type != ExprType::BINARY) break;
				auto *b = static_cast<BinExpr *>(l->value);
				if (b->repN < 1 || b->repN > 64 || l->name.find('.') != std::string::npos || l->sty->k != TK::List || isStackArray(l->sty) || l->sty->args.size() != 1) break;
				TypeP el = l->sty->args[0] ? strictEnumUnder(l->sty->args[0]) : nullptr; // a list of enum members is a list of ints
				if (!el || bigT(el) || !(el->k == TK::Int || el->k == TK::Float || el->k == TK::Bool)) break;
				cands[l->name] = l;
				break;
			}
			case StmtType::MULTI_LET: for (auto &n : static_cast<MultiLetStmt *>(st)->names) declared[n]++; break;
			case StmtType::FOR_EACH: {
				auto *fe = static_cast<ForEachStmt *>(st);
				for (auto &n : fe->loopVars) declared[n]++;
				bool ref = false;
				for (bool r : fe->isRef) ref = ref || r;
				if (fe->collections.size() == 1 && fe->collections[0]->type == ExprType::VAR && !ref) allowed.insert(fe->collections[0]);
				break;
			}
			case StmtType::DELETE: { // `delete v[i]` takes the element out of the list
				Expr *t = static_cast<DeleteStmt *>(st)->target;
				if (t && t->type == ExprType::INDEX && static_cast<IndexExpr *>(t)->base->type == ExprType::VAR) declared[static_cast<VarExpr *>(static_cast<IndexExpr *>(t)->base)->name] += 2;
				break;
			}
			case StmtType::TRY: for (auto &c : static_cast<TryStmt *>(st)->catches) if (!c.binding.empty()) declared[c.binding]++; break;
			case StmtType::FUNC: case StmtType::CLASS: bail = true; break;
			default: break;
			}
		}, [&](Expr *x) {
			if (x->type == ExprType::LAMBDA) bail = true;
			if (x->type == ExprType::INDEX) {
				auto *ix = static_cast<IndexExpr *>(x);
				if (ix->base->type == ExprType::VAR && ix->index && ix->index->type != ExprType::SLICE && ix->index->type != ExprType::RANGE) allowed.insert(ix->base);
			}
			if (x->type == ExprType::CALL) {
				auto *c = static_cast<CallExpr *>(x);
				if (!c->callee && c->res && c->res->kind == Resolved::Builtin && c->name == "length" && c->args.size() == 1 && c->args[0]->type == ExprType::VAR) allowed.insert(c->args[0]);
			}
		});
		if (bail) return;
		std::set<std::string> res;
		for (auto &kv : cands) if (declared[kv.first] == 1) res.insert(kv.first);
		if (res.empty()) return;
		visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) {
			if (x->type == ExprType::VAR && res.count(static_cast<VarExpr *>(x)->name) && !allowed.count(x)) res.erase(static_cast<VarExpr *>(x)->name);
		});
		if (res.empty()) return;
		std::map<std::string, TypeP> ty;
		for (auto &n : res) {
			LetStmt *l = cands[n];
			ty[n] = tStack(strictEnumUnder(l->sty->args[0]), static_cast<BinExpr *>(l->value)->repN);
			l->sty = l->value->sty = ty[n];
		}
		visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) {
			if (x->type == ExprType::VAR && ty.count(static_cast<VarExpr *>(x)->name)) x->sty = ty[static_cast<VarExpr *>(x)->name];
		});
	}

	// A list field of a class that is always given a list of one fixed length (`[x] * N`, N a constant, or a literal of N numbers), never resized, handed out or shared
	// (its only mentions are `F[i]`, `length(F)`, `for e in F` and those whole assignments) is a stack_array[T, N] in the object: the same program, one heap block less
	// and no pointer or size to load. Every mention of the field is retyped in place; the name must belong to one class of the program.
void Emitter::stackFields(const std::vector<Stmt *> &program) {
		if (!proofsOn || getenv("YS_NO_STACKFIELD") || !trackedOwners.empty()) return;
		for (auto &kv : classes) if (kv.second.skipSuper) return;
		struct Cand { CInfo *cls = nullptr; int decls = 0; bool ok = true; long long n = 0; TypeP el = nullptr; std::vector<LetStmt *> lets; std::vector<Expr *> vals, gets; };
		std::map<std::string, Cand> cands;
		std::map<std::string, int> owners;
		for (auto &kv : classes) {
			std::set<std::string> once;
			for (LetStmt *l : allFields(kv.second)) if (once.insert(l->name).second) owners[l->name]++;
			for (LetStmt *l : kv.second.statics) owners[l->name]++;
		}
		for (auto &kv : classes)
			for (LetStmt *l : allFields(kv.second)) {
				if (owners[l->name] != 1 || !l->sty || l->sty->k != TK::List || isStackArray(l->sty) || l->sty->args.size() != 1) continue;
				TypeP el = l->sty->args[0] ? strictEnumUnder(l->sty->args[0]) : nullptr;
				if (!el || bigT(el) || !(el->k == TK::Int || el->k == TK::Float || el->k == TK::Bool)) continue;
				Cand &c = cands[l->name.substr(5)];
				c.cls = &kv.second;
				c.el = el;
			}
		if (cands.empty()) return;
		auto bad = [&](const std::string &f) { auto it = cands.find(f); if (it != cands.end()) it->second.ok = false; };
		// the length of a whole value assigned to the field: `[x] * N` or a literal of numbers; 0: not such a value
		auto fixedLen = [&](Expr *v, const Cand &c) -> long long {
			if (!v || !v->sty || v->sty->k != TK::List || v->sty->args.size() != 1 || !v->sty->args[0] || strictEnumUnder(v->sty->args[0])->str() != c.el->str()) return 0;
			if (v->type == ExprType::BINARY) return static_cast<BinExpr *>(v)->repN;
			if (v->type != ExprType::LIST) return 0;
			auto &els = static_cast<ListExpr *>(v)->elements;
			for (Expr *e : els) {
				Expr *x = e && e->type == ExprType::BINARY && static_cast<BinExpr *>(e)->unary ? static_cast<BinExpr *>(e)->right : e;
				if (!x || !(x->type == ExprType::NUMBER || x->type == ExprType::BOOL) || !e->sty || bigT(e->sty)) return 0;
			}
			return (long long)els.size() <= 1024 ? (long long)els.size() : 0;
		};
		std::set<const Expr *> allowed;
		// a `let self.F` is only safe as a statement of the constructor body that nothing which can see `self` (or super()) precedes: else a read of F before the let
		// is an AttributeError in the VM and a zero array natively
		std::set<const Stmt *> firstLets;
		for (Stmt *st : program) {
			if (st->type != StmtType::CLASS) continue;
			auto *cs = static_cast<ClassStmt *>(st);
			for (auto *bd : {&cs->publicBody, &cs->privateBody, &cs->protectedBody})
				for (Stmt *mb : *bd) {
					if (mb->type != StmtType::FUNC || static_cast<FuncStmt *>(mb)->name != "__construct__") continue;
					bool seen = false;
					for (Stmt *b : static_cast<FuncStmt *>(mb)->body) {
						if (b->type == StmtType::LET && static_cast<LetStmt *>(b)->name.compare(0, 5, "self.") == 0 && !seen) firstLets.insert(b);
						visitStmts({b}, [&](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::LAMBDA || (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == "self") || (x->type == ExprType::CALL && static_cast<CallExpr *>(x)->name == "super")) seen = true; });
					}
				}
		}
		std::function<void(const std::vector<Stmt *> &)> scan;
		auto fieldOf = [&](Expr *x) -> Cand * { // the candidate a field read names, or null; a read on a class that is not the owner (or a descendant) spoils it
			if (!x || x->type != ExprType::GET) return nullptr;
			auto it = cands.find(static_cast<GetExpr *>(x)->name);
			if (it == cands.end()) return nullptr;
			const SType *oc = static_cast<GetExpr *>(x)->object->sty ? classOfType(static_cast<GetExpr *>(x)->object->sty) : nullptr;
			auto ci = oc ? classes.find(oc->name) : classes.end();
			if (ci == classes.end() || std::find(ci->second.mro.begin(), ci->second.mro.end(), it->second.cls) == ci->second.mro.end()) { it->second.ok = false; return nullptr; }
			return &it->second;
		};
		auto sf = [&](Stmt *st) {
			switch (st->type) {
			case StmtType::LET: {
				auto *l = static_cast<LetStmt *>(st);
				if (l->name.compare(0, 5, "self.") != 0) break;
				auto it = cands.find(l->name.substr(5));
				if (it == cands.end()) break;
				Cand &c = it->second;
				long long n = fixedLen(l->value, c);
				if (!n || (c.n && c.n != n) || l->isConst || l->asNarrow || !firstLets.count(l)) { c.ok = false; break; }
				c.n = n; c.decls++; c.lets.push_back(l); c.vals.push_back(l->value);
				break;
			}
			case StmtType::ASSIGN: {
				auto *a = static_cast<AssignStmt *>(st);
				Cand *c = fieldOf(a->target);
				if (!c) break;
				long long n = a->op == TokenType::ASSIGN ? fixedLen(a->value, *c) : 0;
				if (!n || (c->n && c->n != n)) { c->ok = false; break; }
				c->n = n; c->vals.push_back(a->value); allowed.insert(a->target); c->gets.push_back(a->target);
				break;
			}
			case StmtType::DELETE: { // `delete v[i]` takes the element out of the list
				Expr *t = static_cast<DeleteStmt *>(st)->target;
				if (t && t->type == ExprType::INDEX && static_cast<IndexExpr *>(t)->base->type == ExprType::GET) bad(static_cast<GetExpr *>(static_cast<IndexExpr *>(t)->base)->name);
				break;
			}
			case StmtType::FOR_EACH: {
				auto *fe = static_cast<ForEachStmt *>(st);
				bool ref = false;
				for (bool r : fe->isRef) ref = ref || r;
				if (fe->collections.size() == 1 && !ref && fe->collections[0]->type == ExprType::GET) allowed.insert(fe->collections[0]);
				break;
			}
			case StmtType::FUNC: scan(static_cast<FuncStmt *>(st)->body); for (auto &p : static_cast<FuncStmt *>(st)->params) if (p.defaultValue) visit(p.defaultValue, [](Expr *) {}); break;
			default: break;
			}
		};
		std::vector<Expr *> mentions;
		std::function<void(Expr *)> ef = [&](Expr *x) {
			if (x->type == ExprType::LAMBDA) scan(static_cast<LambdaExpr *>(x)->body);
			if (x->type == ExprType::GET) mentions.push_back(x);
			if (x->type == ExprType::INDEX) {
				auto *ix = static_cast<IndexExpr *>(x);
				if (ix->base->type == ExprType::GET && ix->index && ix->index->type != ExprType::SLICE && ix->index->type != ExprType::RANGE) allowed.insert(ix->base);
			}
			if (x->type == ExprType::CALL) {
				auto *c = static_cast<CallExpr *>(x);
				if (!c->callee && c->res && c->res->kind == Resolved::Builtin && c->name == "length" && c->args.size() == 1 && c->args[0]->type == ExprType::GET) allowed.insert(c->args[0]);
			}
		};
		scan = [&](const std::vector<Stmt *> &body) { visitStmts(body, sf, ef); };
		for (Stmt *st : program) {
			if (st->type == StmtType::CLASS) {
				auto *cs = static_cast<ClassStmt *>(st);
				for (auto *bd : {&cs->publicBody, &cs->privateBody, &cs->protectedBody})
					for (Stmt *mb : *bd) {
						if (mb->type == StmtType::FUNC) { scan(static_cast<FuncStmt *>(mb)->body); for (auto &p : static_cast<FuncStmt *>(mb)->params) if (p.defaultValue) visit(p.defaultValue, ef); }
						else scan({mb});
					}
			} else if (st->type == StmtType::FUNC) {
				scan(static_cast<FuncStmt *>(st)->body);
				for (auto &p : static_cast<FuncStmt *>(st)->params) if (p.defaultValue) visit(p.defaultValue, ef);
			} else scan({st});
		}
		for (Expr *g : mentions) {
			Cand *c = fieldOf(g);
			if (!c) continue;
			if (!allowed.count(g)) c->ok = false;
			else if (std::find(c->gets.begin(), c->gets.end(), g) == c->gets.end()) c->gets.push_back(g);
		}
		for (auto &kv : cands) {
			Cand &c = kv.second;
			if (!c.ok || c.decls == 0 || c.n < 1) continue;
			TypeP t = tStack(c.el, c.n);
			for (LetStmt *l : c.lets) l->sty = t;
			for (LetStmt *l : allFields(*c.cls)) if (l->name == "self." + kv.first) l->sty = t;
			for (Expr *v : c.vals) v->sty = t;
			for (Expr *g : c.gets) g->sty = t;
		}
	}

	// the name n is used in body only as the object of a field read or a method call, or against None (never stored, passed on or assigned)
bool Emitter::onlyWalkUses(const std::vector<Stmt *> &body, const std::string &n) {
		std::set<const Expr *> allowed;
		bool ok = true;
		visitStmts(body, [](Stmt *) {}, [&](Expr *x) {
			if (x->type == ExprType::GET && static_cast<GetExpr *>(x)->object->type == ExprType::VAR) allowed.insert(static_cast<GetExpr *>(x)->object);
			else if (x->type == ExprType::METHOD_CALL && static_cast<MethodCallExpr *>(x)->object->type == ExprType::VAR) allowed.insert(static_cast<MethodCallExpr *>(x)->object);
			else if (x->type == ExprType::BINARY && (static_cast<BinExpr *>(x)->op == TokenType::IS || static_cast<BinExpr *>(x)->op == TokenType::IS_NOT) && static_cast<BinExpr *>(x)->left->type == ExprType::VAR) allowed.insert(static_cast<BinExpr *>(x)->left);
		});
		visitStmts(body, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == n && !allowed.count(x)) ok = false; });
		return ok;
	}

	// the locals of the handle-pure function f that can be raw pointers: declared once, assigned only places read from `self` / a parameter nobody
	// reassigns / another such local, and used only as the object of a field read or a method call or against None
std::set<std::string> Emitter::borrowNames(FuncStmt *f, FnInfo &fi) {
		std::set<std::string> res;
		if (!pureFns.count(f)) return res;
		std::set<std::string> roots;
		if (fi.cls) roots.insert("self");
		std::map<std::string, int> declared;
		std::set<std::string> assignedNames;
		for (auto &p : f->params) declared[p.name]++;
		std::map<std::string, std::vector<Expr *>> values; // every value a local is given
		std::map<std::string, LetStmt *> lets;
		visitStmts(f->body, [&](Stmt *st) {
			if (st->type == StmtType::LET) { auto *l = static_cast<LetStmt *>(st); declared[l->name]++; lets[l->name] = l; values[l->name].push_back(l->value); }
			else if (st->type == StmtType::FOR_EACH) for (auto &n : static_cast<ForEachStmt *>(st)->loopVars) declared[n]++;
			else if (st->type == StmtType::ASSIGN) {
				auto *a = static_cast<AssignStmt *>(st);
				if (a->target->type == ExprType::VAR) {
					const std::string &n = static_cast<VarExpr *>(a->target)->name;
					assignedNames.insert(n);
					if (a->op == TokenType::ASSIGN) values[n].push_back(a->value); else values[n].push_back(nullptr); // a compound assignment is not a place read
				}
			}
		}, [](Expr *) {});
		for (auto &p : f->params)
			if (kindOf(p.sty) == K::O && p.mode == CopyMode::SHALLOW && !assignedNames.count(p.name) && declared[p.name] == 1) roots.insert(p.name);
		std::set<std::string> cands;
		for (auto &kv : lets) {
			LetStmt *l = kv.second;
			if (declared[kv.first] != 1 || l->isConst || !l->sty || kindOf(l->sty) != K::O || cppT(l->sty).compare(0, 9, "ys::op<$c") != 0) continue;
			cands.insert(kv.first);
		}
		std::function<bool(Expr *, const std::string &)> chain = [&](Expr *e, const std::string &var) -> bool {
			if (!e || e->type != ExprType::GET) return false;
			auto *g = static_cast<GetExpr *>(e);
			if (!e->sty || kindOf(e->sty) != K::O || cppT(e->sty) != cppT(lets[var]->sty)) return false;
			Expr *o = g->object;
			if (o->type == ExprType::VAR) { const std::string &n = static_cast<VarExpr *>(o)->name; return roots.count(n) || (cands.count(n) && n != var) || (cands.count(n) && n == var); }
			if (o->type == ExprType::GET) { // a longer chain: each link is a field read of an object, rooted the same way
				Expr *r = o;
				while (r->type == ExprType::GET) {
					if (!r->sty || kindOf(r->sty) != K::O) return false;
					r = static_cast<GetExpr *>(r)->object;
				}
				if (r->type != ExprType::VAR) return false;
				const std::string &n = static_cast<VarExpr *>(r)->name;
				return roots.count(n) || cands.count(n);
			}
			return false;
		};
		for (bool changed = true; changed;) {
			changed = false;
			// a use that is not a field read / method call / None test of the name makes it a counted handle
			std::set<const Expr *> allowed;
			visitStmts(f->body, [&](Stmt *st) {
				if (st->type == StmtType::ASSIGN && static_cast<AssignStmt *>(st)->target->type == ExprType::VAR) allowed.insert(static_cast<AssignStmt *>(st)->target);
			}, [&](Expr *x) {
				if (x->type == ExprType::GET && static_cast<GetExpr *>(x)->object->type == ExprType::VAR) allowed.insert(static_cast<GetExpr *>(x)->object);
				else if (x->type == ExprType::METHOD_CALL && static_cast<MethodCallExpr *>(x)->object->type == ExprType::VAR) allowed.insert(static_cast<MethodCallExpr *>(x)->object);
				else if (x->type == ExprType::BINARY && (static_cast<BinExpr *>(x)->op == TokenType::IS || static_cast<BinExpr *>(x)->op == TokenType::IS_NOT) && static_cast<BinExpr *>(x)->left->type == ExprType::VAR) allowed.insert(static_cast<BinExpr *>(x)->left);
			});
			std::set<std::string> bad;
			visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) {
				if (x->type == ExprType::VAR && cands.count(static_cast<VarExpr *>(x)->name) && !allowed.count(x)) bad.insert(static_cast<VarExpr *>(x)->name);
			});
			for (auto &kv : values) {
				if (!cands.count(kv.first)) continue;
				for (Expr *v : kv.second) if (!chain(v, kv.first)) bad.insert(kv.first);
			}
			for (auto &n : bad) if (cands.erase(n)) changed = true;
		}
		return cands;
	}

bool Emitter::needsKeep(FuncStmt *f) {
		if (pureFns.count(f)) return false; // nothing it runs can drop a reference
		if (f->name == "__destruct__") return false; // it runs from the C++ destructor: a handle to `this` made there must not own it
		if (keepOpt && f->name.compare(0, 2, "__") != 0 && !unsafeKeep.count(f->name)) return false;
		if (dtorClasses.empty() && hookHolders(COPY_HOOK).empty()) { // all it stores or removes are values that cannot hold an object of this class: every handle to `this` stays
			const CInfo *c = fns[f].cls;
			auto stays = [&](const FuncStmt *g) {
				const Writes &w = writesOf(g, true);
				if (w.all || !c || std::any_of(w.t.begin(), w.t.end(), [](const std::string &t) { return t.find("ys::Fn<") != std::string::npos; })) return false;
				return std::none_of(w.drops.begin(), w.drops.end(), [&](TypeP t) { return mayHoldClass(t, c); });
			};
			bool ok = stays(f);
			for (auto &kv : wMethods) if (ok && isHookName(kv.first)) for (const FuncStmt *h : kv.second) ok = ok && stays(h); // (a hook can run without a call in the tree: text, comparison)
			if (ok) return false;
		}
		bool r = false;
		// a value that holds no object and is no function: storing, clearing or printing it runs no user code and drops no object
		auto plain = [&](TypeP t) { if (!t) return false; K k = kindOf(t); return scalarKind(k) || scalarListKind(k) || k == K::LX || k == K::VC || k == K::NM || k == K::N; };
		auto plainE = [&](Expr *e) { return !e || (e->type == ExprType::BINARY && static_cast<BinExpr *>(e)->op == TokenType::COLON) || plain(e->sty); };
		static const std::set<std::string> quiet = {"length", "print", "println", "eprint", "eprintln", "string", "int", "float", "bool", "abs", "min", "max", "sum", "range", "round", "chr", "ord", "typeof", "sorted", "reversed", "any", "all", "list"};
		visitStmts(f->body, [&](Stmt *st) {
			if (st->type == StmtType::ASSIGN && !plain(static_cast<AssignStmt *>(st)->target->sty)) r = true;
			if (st->type == StmtType::MULTI_ASSIGN) for (auto *t : static_cast<MultiAssignStmt *>(st)->targets) if (!plain(t->sty)) r = true;
			if (st->type == StmtType::DELETE) r = true;
		}, [](Expr *) {});
		if (r) return true;
		// nothing it runs, calls included, stores or removes a value that can hold an object: every handle to `this` that was there stays
		if (const Writes &w = writesOf(f, true); !w.all && !w.obj && std::none_of(w.t.begin(), w.t.end(), [](const std::string &t) { return t.find("ys::Fn<") != std::string::npos; })) return false;
		visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) {
			if (x->type == ExprType::FSTRING) { for (Expr *p : static_cast<FStringExpr *>(x)->parts) if (!plain(p->sty)) r = true; }
			else if (x->type == ExprType::BINARY && x->res && (x->res->kind == Resolved::Magic || x->res->kind == Resolved::MagicReverse)) r = true;
			else if (x->type == ExprType::CALL) {
				auto *c = static_cast<CallExpr *>(x);
				if (c->callee || !x->res || x->res->kind != Resolved::Builtin || !quiet.count(c->name)) r = true;
				for (Expr *a : c->args) if (!plainE(a)) r = true;
			} else if (x->type == ExprType::METHOD_CALL) {
				auto *m = static_cast<MethodCallExpr *>(x);
				bool math = x->res && x->res->kind == Resolved::ModuleFunction && x->res->owner == "Math";
				if (!math && (!x->res || x->res->kind != Resolved::BuiltinMethod || !plain(m->object->sty))) r = true;
				for (Expr *a : m->args) if (!plainE(a)) r = true;
			}
		});
		return r;
	}

// the classes whose objects have a hook (of this kind), or hold an object that has one
const std::set<std::string> &Emitter::hookHolders(HookKind kind) {
		static const std::set<std::string> equal = {"__identical__", "__distinct__", "__equals__", "__differs__"};
		std::set<std::string> &r = hookHold[kind];
		if (hookHoldDone[kind]) return r;
		hookHoldDone[kind] = true;
		for (bool more = true; more;) {
			more = false;
			for (CInfo *ci : classOrder) {
				if (r.count(ci->name)) continue;
				bool in = false;
				for (FuncStmt *m : ci->methods) in = in || (kind == COPY_HOOK ? m->name == "__copy__" : kind == EQUAL_HOOK ? equal.count(m->name) > 0 : isHookName(m->name));
				for (CInfo *o : classOrder) in = in || (r.count(o->name) && (isAncestor(o, ci) || isAncestor(ci, o)));
				for (LetStmt *l : allFields(*ci)) in = in || holdsAny(l->sty, r);
				if (in) { r.insert(ci->name); more = true; }
			}
		}
		return r;
	}

// Can the body run a function of the program at the VM's next call level (or itself again)? Then it counts a level (ys::Frame); any other function only checks that one is free. The VM runs some
// code in a run of its own, where levels are counted from 0: truth tests, text conversion, `+=` with `__plus_eq__`, `is in`, `$x`, destructors, functions given to a built-in. The levels of
// a function that does nothing else are not counted, except where it could reach itself that way (a hook, a function that is itself given to a built-in): that must end in a RecursionError.
// callees: the functions it calls at the next level; known: nothing else counts a level there
bool Emitter::hasCalls(FuncStmt *f, std::vector<const FuncStmt *> *callees, bool *known) {
		bool calls = false;
		auto other = [&] { calls = true; if (known) *known = false; };
		auto user = [&](Expr *x) {
			calls = true;
			if (!callees) return;
			const FuncStmt *d = x->res ? x->res->decl : nullptr;
			if (!d && x->res && (x->res->kind == Resolved::Constructor || x->res->kind == Resolved::SuperCall)) return; // (a class without a constructor, or a built-in error class)
			bool ok = d && fns.count(d) && x->res->kind != Resolved::FunctionValue && x->res->kind != Resolved::BoundMethod && x->res->kind != Resolved::UnboundMethod && (fns[d].cls || !rebound.count(d->name));
			if (ok) for (auto &p : d->params) if (p.defaultValue) visit(p.defaultValue, [&](Expr *y) { if (y->type == ExprType::CALL || y->type == ExprType::METHOD_CALL) ok = false; });
			if (ok) callees->push_back(d);
			else *known = false;
		};
		const bool hook = isHookName(f->name);
		const std::set<std::string> &held = hookHolders(hook ? ANY_HOOK : COPY_HOOK);
		const std::set<std::string> &anyHook = hookHolders(ANY_HOOK);
		std::set<const Expr *> member; // `x` of `x.f` and `x.m()`: the object itself is not used as a value
		auto isObj = [](Expr *e) { return e && e->sty && kindOf(e->sty) == K::O; };
		auto holdsObj = [&](Expr *e, const std::set<std::string> &hooks) { return isObj(e) && holdsAny(e->sty, hooks); };
		auto givesFn = [&](const std::vector<Expr *> &as) { // a function by name or in a variable; a lambda written here is judged by its own body
			for (Expr *a : as) if (a->sty && kindOf(a->sty) == K::FN && a->type != ExprType::LAMBDA) other();
		};
		visitStmts(f->body, [&](Stmt *s) {
			if (s->type == StmtType::ASSIGN) {
				auto *a = static_cast<AssignStmt *>(s);
				if (a->op == TokenType::ASSIGN) { if (a->target->type == ExprType::INDEX) member.insert(a->target); } // (`obj[i] = v` runs `__put__` in a run of its own)
				else if (isObj(a->target)) other();
			}
			if (s->type == StmtType::FOR_EACH) for (Expr *c : static_cast<ForEachStmt *>(s)->collections) if (isObj(c)) other(); // `__traverse__`, `__advance__`
		}, [&](Expr *x) {
			const auto kind = x->res ? x->res->kind : Resolved::UserFunction;
			const bool builtin = x->res && (kind == Resolved::Builtin || kind == Resolved::BuiltinMethod || kind == Resolved::ModuleFunction);
			if (x->type == ExprType::CALL) {
				auto *c = static_cast<CallExpr *>(x);
				if (builtin) givesFn(c->args);
				else if (c->name == "super" && c->args.empty()) calls = true; // (the method called on it is the callee)
				else user(x);
				if (builtin && c->name == "length" && c->args.size() == 1) member.insert(c->args[0]); // the length of a list or text runs no hook
			}
			else if (x->type == ExprType::METHOD_CALL) { if (builtin) givesFn(static_cast<MethodCallExpr *>(x)->args); else user(x); }
			else if (x->type == ExprType::GET) member.insert(static_cast<GetExpr *>(x)->object);
			else if (x->type == ExprType::BINARY) { // `===` and `==` name no hook in the tree
				auto *b = static_cast<BinExpr *>(x);
				const auto &hooks = b->op == TokenType::STRICT_EQ || b->op == TokenType::STRICT_NEQ ? hookHolders(EQUAL_HOOK) : anyHook;
				if (b->op != TokenType::IS_IN && b->op != TokenType::IS_NOT_IN && b->op != TokenType::IS && b->op != TokenType::IS_NOT && (x->res || (!hooks.empty() && (holdsObj(b->left, hooks) || holdsObj(b->right, hooks))))) {
					if (x->res && x->res->decl) user(x);
					else if (b->op == TokenType::STRICT_EQ || b->op == TokenType::STRICT_NEQ) { // the left object's `__identical__` / `__distinct__`, else the right one's; without any: identity
						calls = true;
						const char *name = b->op == TokenType::STRICT_EQ ? "__identical__" : "__distinct__";
						if (callees) for (auto &kv : fns) if (kv.second.cls && kv.first->name == name) for (Expr *side : {b->left, b->right}) {
							auto c = isObj(side) ? classes.find(side->sty->name) : classes.end();
							if (isObj(side) && (c == classes.end() || isAncestor(&c->second, kv.second.cls) || isAncestor(kv.second.cls, &c->second))) callees->push_back(kv.first);
						}
					} else other();
				}
			} else if (x->res && (kind == Resolved::Magic || kind == Resolved::MagicReverse) && !member.count(x)) user(x);
			if (!held.empty() && !member.count(x) && holdsAny(x->sty, held)) {
				calls = true;
				if (known && (!isOperatorHook(f->name) || holdsAny(x->sty, hookHolders(COPY_HOOK)))) *known = false;
			}
		});
		return calls;
	}

	// renames the top-level variable `n` of module m (its declaration and every read / write in the module) to `n__ymod<id>`. Refused when the name is also a
	// binder (parameter, loop variable, nested let, catch variable, comprehension variable), is called, appears in a lambda, or is imported from the module.
void Emitter::renameModuleVar(ModInfo &m, const std::string n, const std::vector<Stmt *> &fileProg, bool allowImport) {
		auto bad = [&](const char *why, Stmt *at) { unsup("name '" + n + "' declared by the file and a module (" + why + ")", at->line, at->col); };
		auto importsIt = [&](const std::vector<Stmt *> &prog) {
			std::vector<ImportStmt *> imps;
			auto sf = [&](Stmt *x) { if (x->type == StmtType::IMPORT) imps.push_back(static_cast<ImportStmt *>(x)); };
			for (Stmt *st : prog) {
				if (st->type == StmtType::IMPORT) sf(st);
				else if (st->type == StmtType::FUNC) visitStmts(static_cast<FuncStmt *>(st)->body, sf, [](Expr *) {});
			}
			for (ImportStmt *im : imps)
				if (im->libName == m.path && (std::find(im->symbols.begin(), im->symbols.end(), n) != im->symbols.end() || std::find(im->symbols.begin(), im->symbols.end(), "*") != im->symbols.end())) return true;
			return false;
		};
		if (!allowImport && importsIt(fileProg)) bad("imported from the module", m.program[0]);
		for (auto &o : mods) if (!allowImport && importsIt(o.program)) bad("imported from the module", m.program[0]);
		const std::string nn = n + "__ymod" + std::to_string(m.id);
		std::vector<Stmt *> roots; // each top-level statement, and the methods of the classes
		for (Stmt *st : m.program) {
			if (st->type == StmtType::CLASS) {
				auto *c = static_cast<ClassStmt *>(st);
				for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody}) for (Stmt *ms : *body) roots.push_back(ms);
			} else roots.push_back(st);
		}
		auto bodyOf = [](Stmt *root) { return root->type == StmtType::FUNC ? static_cast<FuncStmt *>(root)->body : std::vector<Stmt *>{root}; };
		for (Stmt *root : roots) {
			if (root->type == StmtType::FUNC) for (auto &p : static_cast<FuncStmt *>(root)->params) if (p.name == n) bad("a parameter of that name", root);
			visitStmts(bodyOf(root), [&](Stmt *x) {
				if (x->type == StmtType::LET && static_cast<LetStmt *>(x)->name == n && x != root) bad("declared again in a block", x);
				if (x->type == StmtType::MULTI_LET) for (auto &nm : static_cast<MultiLetStmt *>(x)->names) if (nm == n) bad("a multiple let", x);
				if (x->type == StmtType::FOR_EACH) for (auto &nm : static_cast<ForEachStmt *>(x)->loopVars) if (nm == n) bad("a loop variable", x);
				if (x->type == StmtType::TRY) for (auto &c : static_cast<TryStmt *>(x)->catches) if (c.binding == n) bad("a catch variable", x);
			}, [&](Expr *x) {
				if (x->type == ExprType::LAMBDA) bad("a lambda in the module", root);
				if (x->type == ExprType::COMPREHENSION && static_cast<CompExpr *>(x)->varName == n) bad("a comprehension variable", root);
				if (x->type == ExprType::CALL && static_cast<CallExpr *>(x)->name == n) bad("called", root);
			});
		}
		for (Stmt *root : roots)
			visitStmts(bodyOf(root), [&](Stmt *x) { if (x->type == StmtType::LET && static_cast<LetStmt *>(x)->name == n) static_cast<LetStmt *>(x)->name = nn; },
				[&](Expr *x) { if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == n) static_cast<VarExpr *>(x)->name = nn; });
	}

} // namespace ysemit

bool strInPlaceMethod(const std::string &name) { // the string methods that work in place (the rows of `# ---- strings` in strict_sigs.cpp before the non-mutating twins)
	static const std::set<std::string> inPlace = {"append", "camel_case", "capitalize", "casefold", "center", "dedent", "escape", "indent", "insert", "kebab_case", "ljust", "lower", "lstrip", "pad_left", "pad_right", "remove", "remove_prefix", "remove_suffix", "repeat", "replace", "replace_first", "replace_last", "reserve", "resize", "reverse", "rjust", "rstrip", "slug", "snake_case", "sort", "squeeze", "strip", "swapcase", "title", "trim", "trim_left", "trim_right", "truncate", "unescape", "upper", "wrap", "zfill"};
	return inPlace.count(name) != 0;
}
