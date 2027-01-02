// Emitter expressions: `ex0`, indexing, binary operators, fixed-width arithmetic, tuples and vectors.
// Part of the native backend emitter for `#mode=strict` files (see strict_emit_internal.hpp for the split).
#include "strict_emit_internal.hpp"
#include <regex>

namespace ysemit {

bool Emitter::isMixed(Expr *x) {
		if (!x) return false;
		if (x->type == ExprType::OWNERSHIP) return isMixed(static_cast<OwnershipExpr *>(x)->expr);
		if (x->type == ExprType::VAR) { VarInfo *vi = find(static_cast<VarExpr *>(x)->name); return vi && vi->vmixed; }
		return mixedVec.count(x) > 0;
	}

bool Emitter::vecPure(Expr *x) { // no call that could change a vector or a variable
		bool ok = true;
		visit(x, [&](Expr *y) {
			if (y->type == ExprType::CALL) { auto *c = static_cast<CallExpr *>(y); if (!(c->res && c->res->kind == Resolved::Builtin && !c->callee && (c->name == "length" || c->name == "vector" || c->name == "sum" || c->name == "max" || c->name == "min"))) ok = false; }
			else if (y->type == ExprType::METHOD_CALL) { const std::string &m = static_cast<MethodCallExpr *>(y)->method; if (!(m == "dimension" || m == "magnitude" || m == "unitVec" || m == "dot" || m == "projectOnto")) ok = false; }
			else if (y->type == ExprType::LAMBDA || y->type == ExprType::COMPREHENSION) ok = false;
		});
		return ok;
	}

std::string Emitter::vecElemV(const Em &e, char want, int line, int col) { // the VM value of an element; want: 'I' / 'F' (the declared element type), 0: as it is
		if (e.k == K::F) { if (want == 'I') unsup("float into an int vector", line, col); return "ys::V::f(" + e.c + ")"; }
		if (e.k != K::I) unsup("vector element of this type", line, col);
		if (want == 'F') { if (e.big) unsup("bigint into a float vector", line, col); return "ys::V::f((double)(" + e.c + "))"; }
		return "ys::V::i(" + (e.big ? "ys::vec_small(" + e.c + ", " + std::to_string(line) + ", " + std::to_string(col) + ")" : e.c) + ")";
	}

Em Emitter::ex(Expr *e, bool discard) {
		if (e->res && e->res->atRunTime) unsup("an overload of '" + e->res->name + "' that is chosen by the value at run time", e->line, e->col);
		if (!rawEm.empty()) if (auto rw = rawEm.find(e); rw != rawEm.end()) return rw->second;
		if (e->type == ExprType::LIST || e->type == ExprType::TUPLE || e->type == ExprType::DICT || e->type == ExprType::METHOD_CALL) { // N9: a stored in-place result
			bool store = e->type != ExprType::METHOD_CALL;
			if (!store) store = putsInto(static_cast<MethodCallExpr *>(e));
			if (store) for (Expr *k : aliasKids(e)) aliasStore(k);
		}
		if (e->type == ExprType::INDEX || e->type == ExprType::METHOD_CALL) { // `s[f()]`, `s.append(f())` where f gives s a new string: the VM works on the old one
			Expr *b = e->type == ExprType::INDEX ? static_cast<IndexExpr *>(e)->base : static_cast<MethodCallExpr *>(e)->object;
			const int ch = b->sty && b->sty->k == TK::Str ? strChange(b, e->type == ExprType::INDEX ? std::vector<Expr *>{static_cast<IndexExpr *>(e)->index} : static_cast<MethodCallExpr *>(e)->args) : 0;
			if (ch == 3 && e->type == ExprType::INDEX) unsup("an operand that a later operand of the same expression both changes in place and replaces", e->line, e->col);
			const bool inPlace = e->type == ExprType::METHOD_CALL && aliasMutKind(static_cast<MethodCallExpr *>(e)); // the call may leave the string where it is: no copy, methodCall pins the variable
			if (inPlace && (ch & 1) && b->type != ExprType::VAR) unsup("a string method whose arguments can give the field or element a new string", e->line, e->col);
			if (ch == 1 && !inPlace) {
				const std::string t = tmp(), pre = "\001 std::string " + t + " = " + ex(b).c + "; ";
				rawEm[b] = Em{t, K::S, false, b->sty};
				Em r = ex(e, discard);
				rawEm.erase(b);
				r.c = pre + r.c + "; })";
				return r;
			}
		}
		if (!aliasBusy.count(e) && (e->type == ExprType::CALL || e->type == ExprType::METHOD_CALL || e->type == ExprType::BINARY || e->type == ExprType::TUPLE || e->type == ExprType::LIST || e->type == ExprType::DICT || e->type == ExprType::FSTRING) && aliasConflict(e)) return aliasEmit(e, discard); // N9
		if (e->sty && objKeyed(e->sty) && !soOk.count(e)) unsup("a set of objects or a dict keyed by objects used other than through a `let` literal, length, `is in`, a loop, an index or a print", e->line, e->col);
		WCtx wsave = wctx; // D190: only the chain of variables, fields and elements of a write target is checked for the const bit, not what it calls or indexes with
		if (wctx.on && e->type != ExprType::VAR && e->type != ExprType::GET && e->type != ExprType::INDEX) wctx.on = false;
		Em r = ex0(e, discard);
		wctx = std::move(wsave);
		if (r.k == K::TR && !discard && !trWant.count(e)) {
			if (kindOf(e->sty) != K::TL) unsup("the result of a function that returns " + e->sty->str() + " used other than by unpacking it or a literal index", e->line, e->col);
			r = Em{"ys::tl_of(" + r.c + ")", K::TL, false, e->sty};
		}
		if (!r.ty) r.ty = e->sty;
		if (e->type == ExprType::INDEX && r.k == K::RG && libClassType(e->sty) && gConstSrc.count(e) && !gConstMay.count(e)) r.c = "ys::const_of(" + r.c + ")"; // an element of a const container is const
		if (!discard && r.k != K::N && r.k != K::NL && dtorWrap.count(e)) { const std::string v = tmp(); r.c = "\001 auto " + v + " = " + r.c + "; " + v + "; })"; }
		if (!hookAt.empty()) if (auto h = hookAt.find(e); h != hookAt.end() && h->second != 3 && r.k == K::O) r.c = std::string(h->second == 1 ? "ys::hk_held(" : "ys::hk_fresh(") + r.c + ")"; // __copy__ (checkHooks)
		return r;
	}

// `min(a, b)`, `max`, `abs` of ints: nothing but the number comes of it
bool plainNumFn(const CallExpr *c) {
	if (c->callee || !c->res || c->res->kind != Resolved::Builtin || !(c->name == "abs" ? c->args.size() == 1 : (c->name == "min" || c->name == "max") && c->args.size() > 1)) return false;
	return std::all_of(c->args.begin(), c->args.end(), [](Expr *a) { return a && a->sty && a->sty->k == TK::Int; });
}

bool Emitter::compPure(CompExpr *c) { // no call, lambda, increment or comprehension anywhere in it: evaluating it twice cannot be seen
		bool ok = true;
		auto chk = [&](Expr *e) {
			if (e) visit(e, [&](Expr *y) {
				switch (y->type) {
				case ExprType::BOOL: case ExprType::NUMBER: case ExprType::STRING: case ExprType::VAR: case ExprType::BINARY: case ExprType::INDEX: case ExprType::RANGE: case ExprType::TERNARY: case ExprType::GET: break;
				default: ok = false;
				}
			});
		};
		chk(c->expression); chk(c->iterable); chk(c->filter);
		for (auto &cl : c->rest) { chk(cl.iterable); chk(cl.cond); }
		return ok;
	}

	// the number of elements of a comprehension without filter over one list variable or a plain int range; "" when it is not known
std::string Emitter::compSize(CompExpr *c) {
		if (!c->iterable) return "";
		if (c->filter || !c->rest.empty()) { // a filter or inner loops: only constant ranges give an upper bound, kept small
			double room = 1;
			auto lit = [](Expr *x, double &v) { if (!x || x->type != ExprType::NUMBER || static_cast<NumberExpr *>(x)->isFloat) return false; v = static_cast<NumberExpr *>(x)->val; return true; };
			auto trips = [&](Expr *it) {
				double a, b;
				if (!it || it->type != ExprType::RANGE) return false;
				auto *rg = static_cast<RangeExpr *>(it);
				if (rg->step || !rg->startInclusive || !lit(rg->start, a) || !lit(rg->end, b)) return false;
				room *= std::max(0.0, b - a + (rg->endInclusive ? 1 : 0));
				return room <= 64; // (more, and a filter that keeps two of a thousand numbers held 8 KB for them)
			};
			if (!trips(c->iterable)) return "";
			for (auto &cl : c->rest) if (cl.iterable && !trips(cl.iterable)) return "";
			return room >= 1 ? std::to_string((long long)room) : "";
		}
		Expr *it = c->iterable;
		std::string n;
		if (it->type == ExprType::VAR) {
			Em e = ex(it);
			if ((isList(e.k) || e.k == K::LO || e.k == K::G) && e.c.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_$") == std::string::npos) n = e.c + ".size()";
		} else if (it->type == ExprType::RANGE) {
			auto *rg = static_cast<RangeExpr *>(it);
			auto simple = [&](Expr *x, std::string &o) {
				if (!x) return false;
				if (x->type == ExprType::NUMBER) { Em e = ex(x); if (e.k != K::I || e.big) return false; o = e.c; return true; }
				if (x->type == ExprType::VAR) { Em e = ex(x); if (e.k != K::I || e.big || e.c.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_$") != std::string::npos) return false; o = e.c; return true; }
				return false;
			};
			std::string a, b;
			if (!rg->step && rg->startInclusive && !rg->endInclusive && simple(rg->start, a) && simple(rg->end, b)) n = "ys::range_len(" + a + ", " + b + ")";
		}
		return n;
	}

std::string Emitter::vmTypeWord(TypeP t) {
		switch (t->k) {
		case TK::Int: return "int()";
		case TK::Float: return "float()";
		case TK::Bool: return "bool()";
		case TK::Str: return "string()";
		case TK::List: return "list()[" + vmTypeWord(t->args[0]) + "]";
		case TK::Tuple: {
			std::string r = "tuple()[";
			for (size_t i = 0; i < t->args.size(); i++) r += (i ? ", " : "") + vmTypeWord(t->args[i]);
			return r + "]";
		}
		case TK::Dict: if (t->args.size() == 2) return "dict()[" + vmTypeWord(t->args[0]) + ", " + vmTypeWord(t->args[1]) + "]"; [[fallthrough]];
		default: unsup("type text of " + t->str(), 0, 0);
		}
	}
bool Emitter::hasTypeWord(TypeP t) {
		if (!t) return false;
		if (t->k == TK::Int || t->k == TK::Float || t->k == TK::Bool || t->k == TK::Str) return true;
		return (t->k == TK::List || t->k == TK::Tuple || (t->k == TK::Dict && t->args.size() == 2)) && !t->args.empty() && std::all_of(t->args.begin(), t->args.end(), [this](TypeP a) { return hasTypeWord(a); });
	}

void Emitter::switchStmt(SwitchStmt *sw, std::string &out, int d) {
		std::string I = ind(d);
		Em T = ex(sw->target);
		if (!(T.k == K::I || T.k == K::F || T.k == K::B || T.k == K::S || T.k == K::NL || (T.k == K::O && T.ty && T.ty->k == TK::Class && T.ty->name != "object") || T.k == K::LI || T.k == K::LF || T.k == K::LB || ((T.k == K::U || T.k == K::NM || T.k == K::P) && T.ty && !isClassUnion(T.ty)))) unsup("switch on this type", sw->line, sw->col); // 8L: a union of scalars (`===` per member)
		if (T.k == K::O) for (auto &kv : classes) for (FuncStmt *f : kv.second.methods) if (f->name == "__identical__") unsup("switch on an object while a class defines __identical__ (the VM calls it)", sw->line, sw->col); // LT8B: otherwise the match is the deep `===`
		std::string t = tmp();
		std::string ty = (T.k == K::U || T.k == K::NM || T.k == K::P) ? cppT(T.ty) : T.k == K::NL ? "std::nullptr_t" : T.k == K::O ? cppT(T.ty) : (T.k == K::LI || T.k == K::LF || T.k == K::LB) ? cppK(T.k, T.ty) : T.big ? "ys::I" : T.k == K::B ? "bool" : T.k == K::I ? "long long" : T.k == K::F ? "double" : "std::string"; // LT2: None and lists of scalars too
		// the VM re-evaluates the subject after a body that does not leave: the switch is a loop
		bool named = T.k == K::S && (isOneStrAt(T.c) || T.c.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_->$") == std::string::npos); // a variable, a field: the text is only read before a body runs, no copy
		for (auto &c : sw->cases) named = named && c.value->type == ExprType::STRING;
		bool letters = named && !sw->cases.empty(); // every case is one byte: the C++ compiler compares (or jumps by) a number
		for (auto &c : sw->cases) letters = letters && static_cast<StringExpr *>(c.value)->val.size() == 1;
		out += I + "for (;;) {\n" + I + "    " + (letters ? "const int " + t + " = " + (isOneStrAt(T.c) ? "(unsigned char)" + oneCh(T.c) : "ys::only_ch(" + T.c + ")") : (named ? "const std::string &" : ty + " ") + t + " = " + T.c) + ";\n";
		Em tv{t, T.k, T.big, T.ty};
		loops.push_back({"", true});
		bool first = true;
		IfChain chain(sw->cases.size(), t + "m");
		out += chain.begin(I + "    ");
		for (auto &c : sw->cases) {
			Em C = ex(c.value);
			std::string cond;
			if (letters) {
				const unsigned char b = (unsigned char)static_cast<StringExpr *>(c.value)->val[0];
				cond = t + " == " + (std::isalnum(b) ? std::string("'") + (char)b + "'" : std::to_string((int)b));
			} else cond = binary(TokenType::STRICT_EQ, tv, C, false, false, c.value, nullptr, c.value->line, c.value->col, sw->target->sty, c.value->sty).c;
			out += I + "    " + (first ? "" : chain.next(I + "    ")) + "if (" + cond + ") {\n";
			first = false;
			scoped(c.body, out, d + 2);
			out += I + "    }\n";
		}
		out += I + "    " + (first ? "" : "else ") + "{\n";
		scoped(sw->defaultBody, out, d + 2);
		out += I + "    }\n" + chain.end(I + "    ");
		std::string lab = loops.back().label; // a switch entry never takes a label itself
		loops.pop_back();
		out += I + "}\n";
		(void)lab;
	}

std::string Emitter::vmTypeName(TypeP t, int line, int col) { // the VM's typeName of the value a hook returned
		if (t) switch (t->k) {
			case TK::Int: return "int"; case TK::Float: return "float"; case TK::Bool: return "bool"; case TK::None: return "None";
			case TK::List: return "list"; case TK::Dict: return "dict"; case TK::Set: return "set"; case TK::Tuple: return "tuple"; default: break;
		}
		unsup("__display__ / __to_string__ / __inspect__ that returns a value of this type", line, col);
	}

bool Emitter::nonStrHook() { // some class has a __display__ / __to_string__ / __inspect__ that does not return a string: the print site is kept for the VM's TypeError
		if (nonStrHookV < 0) {
			nonStrHookV = 0;
			for (auto &kv : classes) for (FuncStmt *f : kv.second.methods) if ((f->name == "__display__" || f->name == "__to_string__" || f->name == "__inspect__") && f->params.empty() && kindOf(f->retSty) != K::S) nonStrHookV = 1;
		}
		return nonStrHookV == 1;
	}

std::string Emitter::fmtAny(const Em &v, int line, int col) {
		switch (v.k) {
		case K::S: return v.c;
		case K::I:
			if (ftOk(v)) {
				const std::string s = ftUse({&v}, [&](const std::vector<std::string> &f) { return "ys::fmt_i(" + f[0] + ")"; }, [&](const std::vector<std::string> &g) { return "ys::fmt_i(" + g[0] + ")"; });
				if (s[0] != '\001') textOf[s] = {{{s.substr(10, s.size() - 11), true}}, false};
				return s;
			}
			if (!v.big) textOf["ys::fmt_i(" + v.c + ")"] = {{{v.c, true}}, false};
			return "ys::fmt_i(" + v.c + ")";
		case K::F: return "ys::fmt_f(" + v.c + ")";
		case K::B: return "ys::fmt_b(" + v.c + ")";
		case K::FX: return "ys::fx::fmt<" + cppT(v.ty) + ">(" + v.c + ")";
		case K::LX: return "ys::fx::fmt_list(" + v.c + ")";
		case K::LI: return "ys::fmt_li(" + v.c + ")";
		case K::LF: return "ys::fmt_lf(" + v.c + ")";
			case K::M: return "ys::fmt_mat(" + v.c + ")";
			case K::LB: return "ys::fmt_lb(" + v.c + ")";
			case K::G:
				if (v.ty && v.ty->args.size() == 1 && v.ty->args[0]->k == TK::List && noVmForm(v.ty)) unsup("text of a list of lists of functions, bitsets or ordered maps", line, col);
				return "ys::fmt_g(" + v.c + ")";
			case K::D: return "ys::fmt_d(" + v.c + ")";
			case K::SE: return "ys::fmt_set(" + v.c + ")";
			case K::T: case K::TO: return "ys::dfmt(" + v.c + ")";
			case K::FN: return "ys::fmt_fn(" + v.c + ")";
			case K::RG: if (libList(v.ty)) return "ys::show_in_list(" + v.c + ")"; return "ys::V::str(" + v.c + ")"; // N3: objects inside a list show by __inspect__
			case K::VC: return "ys::V::str((" + v.c + ").v)";
			case K::TL: return "ys::V::str(" + v.c + ")";
			case K::NM: return "ys::fmt_num(" + v.c + ")";
			case K::U:
				if (v.ty && v.ty->k == TK::Union) for (auto *m : v.ty->args) if (m->k == TK::Func || (m->k == TK::Class && kindOf(m) == K::HD)) unsup("a union with a function or a task / channel / lock member in a string", line, col);
				if ((isClassUnion(v.ty) || isGenUnion(v.ty)) && nonStrHook()) return "(ys::disp_at(" + std::to_string(line) + ", " + std::to_string(col) + "), ys::fmt_un(" + v.c + "))";
				return "ys::fmt_un(" + v.c + ")";
			case K::O: return (nonStrHook() ? "(ys::disp_at(" + std::to_string(line) + ", " + std::to_string(col) + "), ys::fmt_o(" : "ys::fmt_o(") + v.c + (nonStrHook() ? "))" : ")");
			case K::LO: return (nonStrHook() ? "(ys::disp_at(" + std::to_string(line) + ", " + std::to_string(col) + "), ys::fmt_lo(" : "ys::fmt_lo(") + v.c + (nonStrHook() ? "))" : ")");
			case K::NL: return "std::string(\"None\")";
			case K::P: return "ys::fmt_opt(" + v.c + ")";
			case K::ER: return "(" + v.c + ").str()";
			case K::CL: return "ys::fmt_cls(" + v.c + ")";
			case K::N: if (v.ty && v.ty->k == TK::None && !v.c.empty()) return "((void)(" + v.c + "), std::string(\"None\"))"; unsup("a value of this type in a string", line, col); // the result of a call that returns nothing
			default: unsup("a value of this type in a string", line, col);
		}
	}

// working x out runs no code of the program and changes nothing (it may raise)
bool Emitter::quietText(Expr *x) {
	if (!x) return true;
	auto all = [&](const std::vector<Expr *> &v) { for (Expr *y : v) if (!quietText(y)) return false; return true; };
	auto plain = [](TypeP t) { return t && (t->k == TK::Int || t->k == TK::Float || t->k == TK::Bool || t->k == TK::Str || t->k == TK::Fixed || t->k == TK::BigInt); };
	static const std::set<std::string> fns = {"length", "abs", "min", "max", "string", "int", "float", "bool", "round", "ord", "chr"};
	static const std::set<std::string> meths = {"length", "contains", "startswith", "endswith", "uppered", "lowered", "trimmed", "padded_left", "padded_right", "replaced", "get", "find", "index", "count"};
	switch (x->type) {
	case ExprType::NUMBER: case ExprType::BOOL: case ExprType::STRING: return true;
	case ExprType::VAR: return !x->res;
	case ExprType::GET: return (!x->res || x->res->kind == Resolved::EnumMember) && quietText(static_cast<GetExpr *>(x)->object);
	case ExprType::INDEX: {
		auto *ix = static_cast<IndexExpr *>(x);
		const SType *b = ix->base->sty;
		return !x->res && b && (b->k == TK::List || b->k == TK::Dict || b->k == TK::Str || b->k == TK::Tuple) && quietText(ix->base) && plain(ix->index->sty) && quietText(ix->index);
	}
	case ExprType::BINARY: { auto *b = static_cast<BinExpr *>(x); return !x->res && (!b->left || (plain(b->left->sty) && quietText(b->left))) && (!b->right || (plain(b->right->sty) && quietText(b->right))); }
	case ExprType::TERNARY: { auto *t = static_cast<TernaryExpr *>(x); return plain(x->sty) && quietText(t->condition) && quietText(t->trueBranch) && quietText(t->falseBranch); }
	case ExprType::FSTRING: { for (Expr *y : static_cast<FStringExpr *>(x)->parts) if (y->type != ExprType::STRING && !plain(y->sty) && !(y->type == ExprType::CALL && static_cast<CallExpr *>(y)->name == "__format__")) return false; return all(static_cast<FStringExpr *>(x)->parts); }
	case ExprType::CALL: {
		auto *c = static_cast<CallExpr *>(x);
		if (c->name == "__format__" && c->args.size() == 2) return plain(c->args[0]->sty) && all(c->args);
		return !c->callee && x->res && x->res->kind == Resolved::Builtin && fns.count(x->res->name) && plain(x->sty) && all(c->args) && (x->res->name == "length" || std::all_of(c->args.begin(), c->args.end(), [&](Expr *a) { return plain(a->sty); }));
	}
	case ExprType::METHOD_CALL: {
		auto *m = static_cast<MethodCallExpr *>(x);
		return x->res && x->res->kind == Resolved::BuiltinMethod && meths.count(m->method) && plain(x->sty) && m->object->sty && (m->object->sty->k == TK::Str || m->object->sty->k == TK::Dict || m->object->sty->k == TK::List) && quietText(m->object) && all(m->args);
	}
	default: return false;
	}
}

Emitter::Text Emitter::textPieces(const Em &v, Expr *e, int line, int col) {
	Text r{{}, quietText(e)};
	const std::string c = fmtAny(v, line, col);
	std::string q;
	size_t n;
	auto it = textOf.find(c);
	if (it != textOf.end()) { r.p = it->second.p; r.quiet = r.quiet || it->second.quiet; }
	else if (asStrLit(c, q, n)) { if (n) r.p.push_back({q, true}); return r; }
	else r.p.push_back({c, c[0] == '\001' || v.k == K::F || v.k == K::B || (v.k == K::I && !v.big)});
	// the objects a call makes on the way die with the value of the operand, not with the whole text
	if (!r.quiet && !dtorClasses.empty()) r = {{{c[0] == '\001' ? c : "\001 " + c + "; })", true}}, false};
	return r;
}
void Emitter::keepPieces(Text &t) { for (Piece &p : t.p) if (!p.kept) { p.c = "std::string(" + p.c + ")"; p.kept = true; } }
std::string Emitter::makeText(const Text &t) {
	if (t.p.empty()) return "std::string()";
	const std::string s = "ys::text({" + pieceList(t) + "})";
	textOf[s] = t;
	return s;
}
std::string Emitter::pieceList(const Text &t) {
	std::string s;
	for (const Piece &p : t.p) s += (s.empty() ? "" : ", ") + (p.pad.empty() ? p.c : "ys::Tx(" + p.c + p.pad + ")");
	return s;
}
std::string Emitter::strAppend(const std::string &place, const std::string &text, bool own) {
	std::string q;
	size_t n;
	if (asStrLit(text, q, n)) return n <= 8 ? "ys::sapp(" + place + ", " + q + ", " + std::to_string(n) + ")" : place + ".append(" + q + ", " + std::to_string(n) + ")"; // sp16
	auto it = textOf.find(text);
	if (isOneStrAt(text)) return "ys::sapp(" + place + ", " + oneCh(text) + ")";
	if (it == textOf.end() || !(own || it->second.quiet)) return "ys::sapp(" + place + ", " + text + ")";
	return it->second.p.empty() ? "(void)0" : "ys::text_add(" + place + ", {" + pieceList(it->second) + "})";
}

// `w += text` for the writer ys::Wr of a join: a literal, the pieces of a made text, or any other text
std::string Emitter::wrAppend(const std::string &w, const std::string &text) {
	std::string q;
	size_t n;
	if (asStrLit(text, q, n)) return w + ".put(" + q + ", " + std::to_string(n) + ")";
	auto it = textOf.find(text);
	if (it == textOf.end()) return w + ".put(" + text + ")";
	return it->second.p.empty() ? "(void)0" : w + ".add({" + pieceList(it->second) + "})";
}

// the format specs that are a width, a fill, an alignment or the decimals of a float: the rules of applyFormatSpec (stdlib/builtins.cpp), read here instead of at run time
bool Emitter::formatted(CallExpr *c, const Em &v, Piece &p) {
	if (c->args[1]->type != ExprType::STRING || !(v.k == K::I || v.k == K::F || v.k == K::S || v.k == K::B)) return false;
	const std::string &s = static_cast<StringExpr *>(c->args[1])->val;
	const bool num = v.k == K::I || v.k == K::F;
	auto isAlign = [](char ch) { return ch == '<' || ch == '>' || ch == '^' || ch == '='; };
	char fill = ' ', align = 0;
	size_t i = 0;
	if (s.size() >= 2 && isAlign(s[1])) { fill = s[0]; align = s[1]; i = 2; }
	else if (!s.empty() && isAlign(s[0])) { align = s[0]; i = 1; }
	const bool zero = i < s.size() && s[i] == '0';
	if (zero) i++;
	int width = 0, prec = -1;
	for (; i < s.size() && isdigit((unsigned char)s[i]); i++) if ((width = width * 10 + (s[i] - '0')) > 10000) return false;
	if (i < s.size() && s[i] == '.') {
		prec = 0;
		if (++i >= s.size() || !isdigit((unsigned char)s[i])) return false;
		for (; i < s.size() && isdigit((unsigned char)s[i]); i++) if ((prec = prec * 10 + (s[i] - '0')) > 1000) return false;
	}
	const char type = i < s.size() ? s[i++] : 0;
	if (i < s.size() || (zero && !num)) return false;
	std::string x = v.c;
	if (v.big && (type == 'f' || v.k != K::I)) return false;
	if (v.k == K::I && type == 'f') x = "ys::fmt_fix((double)(" + v.c + "), " + std::to_string(prec < 0 ? 6 : prec) + ")";
	else if (v.k == K::I) { if (prec >= 0 || (type && type != 'd')) return false; if (v.big) x = "ys::fmt_i(" + v.c + ")"; }
	else if (v.k == K::F) {
		if (type == 'f') x = "ys::fmt_fix(" + v.c + ", " + std::to_string(prec < 0 ? 6 : prec) + ")";
		else if (!type && prec < 0) x = "ys::fmt_f(" + v.c + ")";
		else return false;
	} else if (prec >= 0 || (type && type != 's')) return false;
	else if (v.k == K::B) x = "ys::fmt_b(" + v.c + ")";
	if (!align) align = zero ? '0' : num ? '>' : '<';
	if (align == '0') fill = '0';
	if (align == '=' && !num) align = '>';
	p = {x, v.k != K::S};
	if (!width) return true;
	auto ch = [](char z) { return z == '\'' || z == '\\' ? std::string("'\\") + z + "'" : (unsigned char)z < 32 || (unsigned char)z >= 127 ? "(char)" + std::to_string((int)z) : std::string("'") + z + "'"; };
	p.pad = ", " + std::to_string(width) + ", " + ch(align) + ", " + ch(fill);
	return true;
}

	// native-int fast path (see FT)
std::shared_ptr<FT> Emitter::ftOf(const Em &e) {
		if (e.k == K::I && !e.big) { auto f = std::make_shared<FT>(); f->leaf = e.c; return f; }
		if (e.k == K::B) { auto f = std::make_shared<FT>(); f->leaf = "(long long)(" + e.c + ")"; return f; }
		if (e.k == K::I && e.big && e.ft && e.ftc == e.c) return e.ft;
		return nullptr;
	}

static bool isTemp(const std::string &w) { return w.size() > 2 && w[0] == '_' && w[1] == 't' && w.find_first_not_of("0123456789", 2) == std::string::npos; } // `_t17`

static bool ftCalls(const FT &f) { return f.op ? ftCalls(*f.a) || ftCalls(*f.b) : f.leaf.find('(') != std::string::npos; }

// every leaf into a temporary, left to right. divs: the divisions met so far; the native ones run after all leaves, so before a leaf that can raise their zero
// divisors are asked for (`(a % b) + v[n]`: the zero divide comes before the bad index)
std::shared_ptr<FT> Emitter::ftBind(const FT &f, std::string &pre, std::vector<std::shared_ptr<FT>> *divs, bool noCalls) {
		std::vector<std::shared_ptr<FT>> own;
		if (!divs) divs = &own;
		auto r = std::make_shared<FT>(f);
		if (!f.op) {
			if (litVal(f.leaf) || noCalls) return r; // a literal stays visible to ftFast (A5, A6); with no call among the leaves nothing runs between them, so a variable is read in place
			if (f.leaf.find('(') != std::string::npos) {
				for (auto &q : *divs) {
					std::string z = tmp();
					pre += "{ bool _ovf = false; long long " + z + " = " + ftFast(*q->b) + "; if (__builtin_expect(" + z + " == 0 && !_ovf, 0)) ys::raise_zero_" + (q->op == '%' ? "mod(" : "div(") + q->where + "); } ";
				}
				divs->clear();
			}
			std::string n = isTemp(f.leaf) ? tmp() : tmp("operand");
			if (auto it = ixFacts.find(f.leaf); it != ixFacts.end()) { const rng::W b = it->second; ixFacts[n] = b; } // (the temporary holds the value the fact is about)
			ftLastAt = pre.size();
			pre += "long long " + n + " = " + f.leaf + "; ";
			r->leaf = n;
			return r;
		}
		r->a = ftBind(*f.a, pre, divs, noCalls);
		r->b = ftBind(*f.b, pre, divs, noCalls);
		if ((f.op == '%' || f.op == '/') && !f.where.empty() && (r->b->op || !litVal(r->b->leaf))) divs->push_back(r);
		return r;
	}

// the expression is the last thing that reads the last leaf's temporary (`text` has it once): the leaf takes its place and the temporary goes. The other leaves are
// values already, so the order of evaluation does not change; the caller does not use `pre` or `text` for a second path that would run the leaf again.
void Emitter::ftInlineLast(std::string &pre, std::string &text) {
		if (ftLastAt == std::string::npos || ftLastAt >= pre.size()) return;
		const std::string decl = pre.substr(ftLastAt);
		if (decl.compare(0, 10, "long long ") != 0) return;
		size_t eq = decl.find(" = ");
		if (eq == std::string::npos || decl.compare(decl.size() - 2, 2, "; ") != 0) return;
		const std::string name = decl.substr(10, eq - 10), leaf = decl.substr(eq + 3, decl.size() - eq - 5);
		size_t at = std::string::npos;
		for (size_t i = text.find(name); i != std::string::npos; i = text.find(name, i + name.size())) {
			bool word = (i == 0 || !(isalnum((unsigned char)text[i - 1]) || text[i - 1] == '_')) && (i + name.size() >= text.size() || !(isalnum((unsigned char)text[i + name.size()]) || text[i + name.size()] == '_'));
			if (!word) continue;
			if (at != std::string::npos) return; // used twice
			at = i;
		}
		if (at == std::string::npos) return;
		text.replace(at, name.size(), leaf);
		pre.resize(ftLastAt);
	}

std::string Emitter::ftGen(const FT &f) {
		if (!f.op) return "ys::mk(" + f.leaf + ")";
		if (f.op == '>' || f.op == '<') return std::string("ys::Ext<") + (f.op == '>' ? "true" : "false") + ", ys::I, 2>{{" + ftGen(*f.a) + ", " + ftGen(*f.b) + "}}.get()"; // (braces: left first)
		const char *fn = f.op == '+' ? "ys::add" : f.op == '-' ? "ys::sub" : f.op == '*' ? "ys::mul" : f.op == '%' ? "ys::mod" : "ys::fdiv";
		std::string w = f.where.empty() ? "" : ", " + f.where;
		if (f.a->op && f.b->op) { // two operations that can each raise: left first
			std::string x = tmp(), y = tmp();
			return "\001 ys::IT " + x + " = " + ftGen(*f.a) + "; ys::IT " + y + " = " + ftGen(*f.b) + "; " + fn + "(" + x + ", " + y + w + "); })";
		}
		return std::string(fn) + "(" + ftGen(*f.a) + ", " + ftGen(*f.b) + w + ")";
	}

std::string Emitter::ftFast(const FT &f) {
		if (!f.op) return f.leaf;
		if (f.op == '>' || f.op == '<') return std::string("ys::Ext<") + (f.op == '>' ? "true" : "false") + ", int64_t, 2>{{" + ftFast(*f.a) + ", " + ftFast(*f.b) + "}}.get()";
		if (rng::W lo, hi; !ixFacts.empty() && (f.op == '+' || f.op == '-' || f.op == '*') && ftIv(f, lo, hi) && lo >= rng::MINI && hi <= rng::MAXI) // the facts keep it inside 64 bits
			return "(" + ftFast(*f.a) + " " + f.op + " " + ftFast(*f.b) + ")";
		if ((f.op == '%' || f.op == '/') && !f.b->op && litVal(f.b->leaf)) // floor % and // by a positive literal: no zero / -1 case, no overflow (A5)
			return std::string(f.op == '%' ? "ys::modc<" : "ys::fdivc<") + f.b->leaf + ">(" + ftFast(*f.a) + ")";
		if (f.op == '*') { // a literal factor in 2..2**31: one range compare instead of imul + jo (A6)
			const FT *x = nullptr; long long c = 0;
			if (!f.b->op && (c = litVal(f.b->leaf)) >= 2 && c <= (1LL << 31)) x = f.a.get();
			else if (!f.a->op && (c = litVal(f.a->leaf)) >= 2 && c <= (1LL << 31)) x = f.b.get();
			if (x) return "ys::mulc<" + std::to_string(c) + "LL>(" + ftFast(*x) + ", _ovf)";
		}
		const char *fn = f.op == '+' ? "ys::addo" : f.op == '-' ? "ys::subo" : f.op == '*' ? "ys::mulo" : f.op == '%' ? "ys::modo" : "ys::fdivo";
		return std::string(fn) + "(" + ftFast(*f.a) + ", " + ftFast(*f.b) + ", _ovf)";
	}

// the interval of an FT when its leaves are literals or leaves with a fact; false when some leaf is unknown or an operation is not + - *
bool Emitter::ftIv(const FT &f, rng::W &lo, rng::W &hi) {
		if (!f.op) {
			if (long long v = litVal(f.leaf)) { lo = hi = (rng::W)v; return true; }
			auto it = ixFacts.find(f.leaf);
			if (it == ixFacts.end()) return false;
			lo = -it->second; hi = it->second;
			return true;
		}
		rng::W al, ah, bl, bh;
		if ((f.op != '+' && f.op != '-' && f.op != '*') || !ftIv(*f.a, al, ah) || !ftIv(*f.b, bl, bh)) return false;
		if (f.op == '+') { lo = al + bl; hi = ah + bh; }
		else if (f.op == '-') { lo = al - bh; hi = ah - bl; }
		else {
			const rng::W c[4] = {al * bl, al * bh, ah * bl, ah * bh};
			lo = hi = c[0];
			for (int i = 1; i < 4; i++) { if (c[i] < lo) lo = c[i]; if (c[i] > hi) hi = c[i]; }
		}
		return true;
	}

// `leaf`, `leaf * k`, `leaf + c`, `c - leaf` ...: with |f| <= bound, the single plain leaf is bounded as well
void Emitter::ixNote(const FT &f, rng::W bound) {
		if (!f.op) {
			static const std::regex plain("\\(?[$A-Za-z_][$A-Za-z0-9_]*\\)?(->[$A-Za-z_][$A-Za-z0-9_]*)*");
			if (!litVal(f.leaf) && std::regex_match(f.leaf, plain)) ixPending.push_back({f.leaf, bound});
			return;
		}
		if (f.op == '-' && !f.a->op && litVal(f.a->leaf)) { ixNote(*f.b, bound + (rng::W)litVal(f.a->leaf)); return; } // `c - x`
		const FT *x = f.a.get(), *k = f.b.get();
		long long c = litVal(k->leaf);
		if (!c && (f.op == '+' || f.op == '*') && !x->op) { std::swap(x, k); c = litVal(k->leaf); } // (`2 * x`, `1 + x`)
		if (!c || k->op) return;
		if (f.op == '+' || f.op == '-') ixNote(*x, bound + (rng::W)c);
		else if (f.op == '*') ixNote(*x, bound / (rng::W)c);
	}

std::string Emitter::ftUse(const std::vector<const Em *> &es, const std::function<std::string(const std::vector<std::string> &)> &finFast, const std::function<std::string(const std::vector<std::string> &)> &finGen) {
		std::string pre, calc;
		ftLastAt = std::string::npos;
		std::vector<std::string> fv, gv;
		std::vector<std::shared_ptr<FT>> bound;
		std::vector<std::shared_ptr<FT>> divs;
		std::vector<std::shared_ptr<FT>> fts;
		bool calls = false;
		for (const Em *e : es) { fts.push_back(ftOf(*e)); calls |= ftCalls(*fts.back()); }
		bound.reserve(fts.size());
		for (auto &t : fts) bound.push_back(ftBind(*t, pre, &divs, !calls));
		bool flag = false; // some operation can set _ovf (`%` and `//` by a positive literal cannot)
		for (size_t i = 0; i < es.size(); i++) {
			std::string n = "_fr" + std::to_string(i), fast = ftFast(*bound[i]);
			flag |= fast.find("_ovf") != std::string::npos;
			calc += "long long " + n + " = " + fast + "; ";
			fv.push_back(fast);
			gv.push_back(ftGen(*bound[i]));
		}
		if (!flag) {
			std::string text = finFast(fv);
			ftInlineLast(pre, text);
			return pre.empty() ? text : "\001 " + pre + text + "; })";
		}
		for (size_t i = 0; i < es.size(); i++) fv[i] = "_fr" + std::to_string(i);
		std::string gen;
		if (es.size() > 1) { // the operands that can raise, left first
			std::vector<std::string> names;
			for (size_t i = 0; i < gv.size(); i++) { names.push_back(tmp()); gen += "ys::IT " + names[i] + " = " + gv[i] + "; "; }
			gen += finGen(names);
			gen = "\001 " + gen + "; })";
		} else gen = finGen(gv);
		return "\001 " + pre + "bool _ovf = false; " + calc + "__builtin_expect(_ovf, 0) ? " + cold(gen) + " : (" + finFast(fv) + "); })";
	}

	// an int expression stored into a typed int: an overflow of the last `+ - *` always gives a BigInt, which the typed place refuses (TypeError), so that path never
	// returns and is one call to a cold function. An overflow inside an operand (`a * b % 1000`) may come back into 64 bits: that keeps the generic recompute.
std::string Emitter::ftSink(const Em &e, const Sink &sk) {
		const std::string args = sk.args();
		std::string pre;
		ftLastAt = std::string::npos;
		std::shared_ptr<FT> f = ftBind(*e.ft, pre, nullptr, !ftCalls(*e.ft));
		auto gen = [&]() { return "ys::to_int(" + ftGen(*f) + ", " + args + ")"; };
		auto wrap = [&](std::string x) { ftInlineLast(pre, x); return pre.empty() ? x : "\001 " + pre + x + "; })"; };
		if (f->op != '+' && f->op != '-' && f->op != '*') {
			std::string fast = ftFast(*f);
			if (fast.find("_ovf") == std::string::npos) return wrap(fast);
			return "\001 " + pre + "bool _ovf = false; long long _fr0 = " + fast + "; __builtin_expect(_ovf, 0) ? " + cold(gen()) + " : (_fr0); })";
		}
		if (rng::W lo, hi; !ixFacts.empty() && ftIv(*f, lo, hi) && lo >= rng::MINI && hi <= rng::MAXI) return wrap(ftFast(*f)); // the facts keep it inside 64 bits: nothing to check
		std::string xa = ftFast(*f->a), xb = ftFast(*f->b);
		const bool lit = litVal(xb) != 0; // see ys::addk_c
		const char *ck = f->op == '+' ? (lit ? "ys::addk_c<" : "ys::addk<") : f->op == '-' ? (lit ? "ys::subk_c<" : "ys::subk<") : "ys::mulk<";
		// the sink, line and column are template arguments: a cold call with seven arguments would put one on the stack and cost every call of a small recursive function
		auto tail = [&](const std::string &a, const std::string &b) { return std::string(ck) + sk.kind + ", " + std::to_string(sk.line) + ", " + std::to_string(sk.col) + ">(" + a + ", " + b + ", " + sk.nameText() + ")"; };
		if (xa.find("_ovf") == std::string::npos && xb.find("_ovf") == std::string::npos) return wrap(tail(xa, xb));
		const bool la = xa.find("_ovf") != std::string::npos, lb = xb.find("_ovf") != std::string::npos; // an operand that sets the flag runs before the check; a plain one can stay in the call
		std::string fa = la ? tmp("lhs") : xa, fb = lb ? tmp("rhs") : xb;
		return "\001 " + pre + "bool _ovf = false; " + (la ? "long long " + fa + " = " + xa + "; " : "") + (lb ? "long long " + fb + " = " + xb + "; " : "") + "__builtin_expect(_ovf, 0) ? " + cold(gen()) + " : (" + tail(fa, fb) + "); })";
	}

// reading it runs no code of the program and changes nothing: numbers, variables, fields, list elements and + - * of ints and floats (no hook, no call, no short circuit)
bool Emitter::plainFactExpr(Expr *e) {
		if (!e) return false;
		auto scalar = [](Expr *x) { return x->sty && (x->sty->k == TK::Int || x->sty->k == TK::Float || x->sty->k == TK::Bool); };
		switch (e->type) {
		case ExprType::NUMBER: return true;
		case ExprType::VAR: return true;
		case ExprType::GET: return plainFactExpr(static_cast<GetExpr *>(e)->object);
		case ExprType::INDEX: { auto *ix = static_cast<IndexExpr *>(e); return ix->base->sty && ix->base->sty->k == TK::List && scalar(e) && plainFactExpr(ix->base) && plainFactExpr(ix->index); }
		case ExprType::BINARY: {
			auto *b = static_cast<BinExpr *>(e);
			return !e->res && (b->op == TokenType::PLUS || b->op == TokenType::MINUS || b->op == TokenType::STAR) && scalar(b->left) && scalar(b->right) && plainFactExpr(b->left) && plainFactExpr(b->right);
		}
		default: return false;
		}
	}

// a `let` of a scalar from such an expression keeps the facts; so does nothing else (the `a++` after it uses them and ends them)
bool Emitter::plainFactStmt(Stmt *s) {
		if (blkPos.empty() || s->type != StmtType::LET) return false;
		auto *l = static_cast<LetStmt *>(s);
		if (!l->value || !l->sty || !(l->sty->k == TK::Int || l->sty->k == TK::Float || l->sty->k == TK::Bool) || !plainFactExpr(l->value)) return false;
		return !guardBefore.count(s) && !refHookStmts.count(s) && !rebindHold.count(s) && !rebindList.count(s) && !bumpAfter.count(s);
	}

// `xs[i * n + j]`: the index worked out in 64 bits; only when an operation overflows the generic way runs, and a BigInt becomes a number no list has an element for
Em Emitter::ixNative(const Em &e) {
	if (!ftOk(e)) return e;
	return Em{ftUse({&e}, [](const std::vector<std::string> &f) { return f[0]; }, [](const std::vector<std::string> &g) { return "ys::ix_of(" + g[0] + ")"; }), K::I};
}

Em Emitter::withFT(Em r, const Em &L, const Em &R, char op, const std::string &where) {
		auto a = ftOf(L), b = ftOf(R);
		if (!a || !b) return r;
		auto f = std::make_shared<FT>();
		f->op = op; f->a = std::move(a); f->b = std::move(b); f->where = where;
		r.ft = std::move(f); r.ftc = r.c;
		return r;
	}

	// the class that declares field fname as seen from an object of type ty, when its presence is tracked (h_<name> flag + ys_ck_<name> check)
bool Emitter::trackedF(TypeP ty, const std::string &fname) {
		if (trackedOwners.empty() || !ty) return false;
		const SType *ct = classOfType(ty);
		if (!ct || !classes.count(ct->name)) return false;
		for (CInfo *x : classes[ct->name].mro)
			for (LetStmt *l : allFields(*x))
				if (l->name == "self." + fname) return trackedOwners.count(x->name) > 0;
		return false;
	}

bool Emitter::mayBeNull(Expr *x) {
		if (x->type != ExprType::VAR || static_cast<VarExpr *>(x)->name == "self") return false;
		VarInfo *vi = find(static_cast<VarExpr *>(x)->name);
		if (vi && vi->ty && vi->ty->k == TK::Class && copyNone.count(vi->ty->name)) return true;
		return vi && vi->ty && vi->ty->k == TK::Union && (vi->global || refNames.count(static_cast<VarExpr *>(x)->name));
	}

	// the receiver of a field access: a null handle raises the VM's AttributeError (kind: 'g' read, 's' store; the position the VM reports)
std::string Emitter::guardObj(Expr *x, char kind, const std::string &name, int line, int col) {
		auto chk = [&](const std::string &c) { // D190: a write through a reference with the const bit raises ConstError
			if (!constTags) return c;
			if (c == "this") { // a method that takes ys_cs tests it where it writes to self
				if (!selfCs() || !(kind == 's' || wctx.on)) return c;
				const std::string at = kind == 's' ? std::to_string(line) + ", " + std::to_string(col) : std::to_string(wctx.line) + ", " + std::to_string(wctx.col);
				return kind == 's' ? "ys::wo(ys_cs, this, " + quote(name) + ", " + at + ")" : wctx.index ? "ys::wcv(ys_cs, this, " + at + ")" : "ys::wm(ys_cs, this, " + quote(wctx.method) + ", " + at + ")";
			}
			if (kind == 's' || wctx.on) if (Expr *h = constHolder(x); h) return (kind == 's' ? "ys::wo(" + ctagHeld(x, c) + ", " + quote(name) + ", " + std::to_string(line) + ", " + std::to_string(col) + ")" : wctx.index ? "ys::wcv(" + ctagHeld(x, c) + ", " + std::to_string(wctx.line) + ", " + std::to_string(wctx.col) + ")" : "ys::wm(" + ctagHeld(x, c) + ", " + quote(wctx.method) + ", " + std::to_string(wctx.line) + ", " + std::to_string(wctx.col) + ")");
			if (kind == 's') return "ys::wo(" + c + ", " + quote(name) + ", " + std::to_string(line) + ", " + std::to_string(col) + ")";
			if (wctx.on) return wctx.index ? "ys::wcv(" + c + ", " + std::to_string(wctx.line) + ", " + std::to_string(wctx.col) + ")" : "ys::wm(" + c + ", " + quote(wctx.method) + ", " + std::to_string(wctx.line) + ", " + std::to_string(wctx.col) + ")";
			return c;
		};
		if (!mayBeNull(x)) return chk(objRef(x));
		std::string at = std::to_string(line) + ", " + std::to_string(col);
		if (kind == 's') return "ys::nn_set(" + chk(ex(x).c) + ", " + at + ")";
		return "ys::nn_get(" + chk(ex(x).c) + ", " + quote(name) + ", " + at + ")";
	}

bool Emitter::simpleObj(Expr *x) { // a variable, self or a chain of fields / elements of those: evaluating it has no effect
		if (x->type == ExprType::VAR) return true;
		if (x->type == ExprType::GET) return simpleObj(static_cast<GetExpr *>(x)->object);
		if (x->type == ExprType::INDEX) { auto *ix = static_cast<IndexExpr *>(x); return simpleObj(ix->base) && (ix->index->type == ExprType::NUMBER || (ix->index->type == ExprType::STRING && ix->base->sty && ix->base->sty->k == TK::Dict)); }
		return false;
	}

bool noVmForm(TypeP t) { // a function value (the VM tells two of them apart by identity, a bridged one is new each time), a bitset or an ordered map, alone or inside a container
	if (!t) return false;
	if (t->k == TK::Func || isBitset(t) || isOrdered(t)) return true;
	return std::any_of(t->args.begin(), t->args.end(), [](TypeP a) { return noVmForm(a); });
}

static bool fixedTuple(TypeP t, bool in = false) { // a tuple with a fixed-width type in it: its C++ type does not tell an int64 from an int
	if (!t || t->k == TK::Func) return false;
	in = in || t->k == TK::Tuple;
	return (in && kindOf(t) == K::FX) || std::any_of(t->args.begin(), t->args.end(), [&](TypeP a) { return fixedTuple(a, in); });
}
static bool setInside(TypeP t) { return t && t->k != TK::Func && std::any_of(t->args.begin(), t->args.end(), [](TypeP a) { return kindOf(a) == K::SE || setInside(a); }); }

static bool vmForm(TypeP t) { // ys::vof makes the VM's value of it (the parts of a dict, an optional or a union given to a library)
	switch (kindOf(t)) {
	case K::I: case K::LI: return !bigT(t) && !(t->k == TK::List && bigT(t->args[0]));
	case K::F: case K::B: case K::S: case K::N: case K::NM: case K::LF: case K::LB: case K::RG: return true;
	case K::D: case K::G: case K::T: case K::P: case K::U: return !isClassUnion(t) && !fixedTuple(t) && !setInside(t) && !noVmForm(t) && std::all_of(t->args.begin(), t->args.end(), vmForm);
	default: return false;
	}
}
static bool strCells(TypeP t) { return t && t->k != TK::Func && ((t->k == TK::List && t->args.size() == 1 && t->args[0]->k == TK::Str) || std::any_of(t->args.begin(), t->args.end(), strCells)); }
static bool fromVm(TypeP t, bool frozen) { // ys::read_back knows it (the values of a dict, the members of a union)
	switch (kindOf(t)) {
	case K::I: case K::LI: return !bigT(t) && !(t->k == TK::List && bigT(t->args[0]));
	case K::F: case K::B: case K::S: case K::N: case K::NM: case K::LF: case K::LB: case K::RG: return true;
	case K::D: case K::G: case K::T: case K::U: case K::P: return !isClassUnion(t) && !fixedTuple(t) && !setInside(t) && !noVmForm(t) && (frozen || !strCells(t)) && std::all_of(t->args.begin(), t->args.end(), [&](TypeP a) { return fromVm(a, frozen); });
	default: return false;
	}
}

std::string Emitter::vOf(const Em &v, int line, int col) {
		if (v.k == K::FN && v.ty ? noVmForm(v.ty->ret) || std::any_of(v.ty->args.begin(), v.ty->args.end(), [](TypeP a) { return noVmForm(a); }) : noVmForm(v.ty)) unsup("a function, bitset or ordered map that the VM's own code would work on", line, col);
		switch (v.k) {
		case K::I: case K::F: case K::B: case K::S: case K::LI: case K::LF: case K::LB: return "ys::V::of(" + v.c + ")";
		case K::FX: return "ys::fx::to_v<" + cppT(v.ty) + ">(" + v.c + ")";
		case K::LX: return "ys::vof(" + v.c + ")";
		case K::G: case K::T: {
			if (setInside(v.ty)) unsup("argument of this type for a library call", line, col);
			if (!fixedTuple(v.ty)) return "ys::vof(" + v.c + ")";
			const std::string x = tmp();
			auto part = [&](const std::string &c, TypeP t) { return kindOf(t) == K::FX || fixedTuple(t) || kindOf(t) == K::T ? vOf(Em{c, kindOf(t), false, t}, line, col) : "ys::vof(" + c + ")"; };
			if (v.k == K::G) return "ys::vlist(" + v.c + ", [&](const auto &" + x + ") { return " + part(x, v.ty->args[0]) + "; })";
			std::string parts;
			for (size_t i = 0; i < v.ty->args.size(); i++) parts += (i ? ", " : "") + part("std::get<" + std::to_string(i) + ">(" + x + ")", v.ty->args[i]);
			return "[&](const auto &" + x + ") { return ys::V::tup({" + parts + "}); }(" + v.c + ")";
		}
		case K::FN: {
			auto fixed = [](TypeP t) { return kindOf(t) == K::FX; };
			if (!v.ty || !(fixed(v.ty->ret) || fixedTuple(v.ty->ret) || std::any_of(v.ty->args.begin(), v.ty->args.end(), fixed))) return "ys::vfn(" + v.c + ")";
			std::string as; // an int64 is a plain int64_t in C++: only the type written here says that the VM's value is a fixed-width one
			for (size_t i = 0; i < v.ty->args.size(); i++) as += (i ? ", " : "") + std::string(fixed(v.ty->args[i]) ? "ys::fx::from_v<" : "ys::from<") + cppT(v.ty->args[i]) + ">(a[" + std::to_string(i) + "])";
			const std::string call = "f.f(" + as + ")";
			return "ys::V::native([f = " + v.c + "](const std::vector<ys::V> &a) -> ys::V { " + (kindOf(v.ty->ret) == K::N ? call + "; return ys::V::none();" : "return " + (fixed(v.ty->ret) || fixedTuple(v.ty->ret) ? vOf(Em{call, kindOf(v.ty->ret), false, v.ty->ret}, line, col) : "ys::vof(" + call + ")") + ";") + " }, " + std::to_string(v.ty->args.size()) + ", \"\")";
		}
		case K::D: if (!vmForm(v.ty)) unsup("argument of this type for a library call", line, col); return "ys::vof(" + v.c + ")";
		case K::NL: return "((void)(" + v.c + "), ys::V::none())";
		case K::SE: if (kindOf(v.ty->args[0]) != K::I) unsup("argument of this type for a library call", line, col); return "ys::vof(ys::ssnap(" + v.c + "))"; // a set[int] as a list, in the table's order
		case K::P: if (!vmForm(optInner(v.ty))) unsup("argument of this type for a library call", line, col); return "ys::vof(" + v.c + ")";
		case K::RG: return v.c;
		case K::VC: return "(" + v.c + ").v";
		case K::TL: return v.c;
		case K::NM: case K::U: if (isClassUnion(v.ty)) unsup("a union of objects as a library argument", line, col); if (fixedTuple(v.ty) || setInside(v.ty)) unsup("argument of this type for a library call", line, col); return "ys::vof(" + v.c + ")";
		default: unsup("argument of this type for a library call", line, col);
		}
	}

	// result of a boxed library call, by static type
Em Emitter::fromV(const std::string &v, TypeP t, int line, int col) {
		if (t && t->k == TK::Invalid) return Em{v, K::RG, false, nullptr}; // a library result declared `any`: the VM's value as it is (it can be shown or passed on; any other use is refused where it is used)
		K k = kindOf(t);
		Em r;
		r.k = k;
		switch (k) {
		case K::I: r.c = "ys::as_I(" + v + ")"; r.big = true; break;
		case K::F: r.c = "ys::as_f(" + v + ")"; break;
		case K::B: r.c = "ys::as_b(" + v + ")"; break;
		case K::FX: r.c = "ys::fx::from_v<" + cppT(t) + ">(" + v + ")"; r.ty = t; break;
		case K::LX: r.c = "ys::from<" + cppT(t) + ">(" + v + ")"; r.ty = t; break;
		case K::S: r.c = "ys::as_s(" + v + ")"; break;
		case K::LI: r.c = "ys::as_li(" + v + ")"; break;
		case K::LF: r.c = "ys::as_lf(" + v + ")"; break;
		case K::LB: r.c = "ys::as_lb(" + v + ")"; break;
		case K::G: r.c = "ys::from<" + cppT(t) + ">(" + v + ")"; break;
		case K::NM: r.c = "ys::from<ys::Num>(" + v + ")"; break;
		case K::U:
			for (TypeP a : t->args) if (kindOf(a) != K::I && !fromVm(a, strFrozen)) unsup("a union with a member of type " + a->str() + " from a library call", line, col);
			r.c = "ys::from<" + cppT(t) + ">(" + v + ")"; break;
		case K::T: r.c = "ys::from<" + cppT(t) + ">(" + v + ")"; break;
		case K::SE: r.c = "ys::from<" + cppT(t) + ">(" + v + ")"; break;
		case K::VC: r.c = "ys::Vec(ys::vec_dup(" + v + "))"; r.ty = t; break; // (a field of a library object: the VM copies it too, except where checkLibHeld refuses)
		case K::D: if (!fromVm(t, strFrozen)) unsup("library result of type " + t->str(), line, col); r.c = "ys::from<" + cppT(t) + ">(" + v + ")"; r.ty = t; break;
		case K::RG: r.c = v; r.ty = t; break;
		case K::P: r.c = "ys::from_opt<" + cppT(optInner(t)) + ">(" + v + ")"; break;
		case K::N: r.c = "((void)" + v + ")"; break;
		default: unsup("library result of type " + (t ? t->str() : std::string("?")), line, col);
		}
		return r;
	}

// ======================================================================================================= expressions
Em Emitter::ex0(Expr *e, bool /*discard*/) {
	if (!e->sty) unsup("expression without a type", e->line, e->col);
	if (e->type == ExprType::GET) { Em cr; if (concGetEmit(static_cast<GetExpr *>(e), cr)) return cr; }
	switch (e->type) {
	case ExprType::NUMBER: {
		auto *n = static_cast<NumberExpr *>(e);
		Em r;
		if (kindOf(e->sty) == K::FX) return Em{fxLit(n, e->sty), K::FX, false, e->sty};
		if (n->isFloat) {
			r.c = floatLit(n->val);
			r.k = K::F;
		} else {
			if (kindOf(e->sty) != K::I) unsup("integer literal of type " + e->sty->str(), e->line, e->col);
			std::string raw;
			for (char ch : n->raw) if (ch != '_') raw += ch;
			if (raw.empty()) raw = std::to_string((long long)n->val);
			errno = 0;
			char *end = nullptr;
			long long v = strtoll(raw.c_str(), &end, 0);
			if (errno == ERANGE && !raw.empty() && raw.find_first_not_of("0123456789") == std::string::npos && n->raw == raw) { // does not fit 64 bits: a BigInt constant (the VM's stoll throws and it builds one)
				Em big{"ys::big_lit(" + quote(raw) + ")", K::I, true, e->sty};
				return big;
			}
			if (errno != 0 || (end && *end)) unsup("integer literal " + raw, e->line, e->col);
			r.c = intLit(v);
			r.k = K::I;
		}
		return r;
	}
	case ExprType::BOOL: return Em{static_cast<BoolExpr *>(e)->value ? "true" : "false", K::B};
	case ExprType::STRING: return Em{strLit(static_cast<StringExpr *>(e)->val), K::S};
	case ExprType::BYTES_LIT: return Em{"ys::call_func(\"bytes\", {ys::V::s(" + strLit(static_cast<BytesExpr *>(e)->val) + ")}, " + std::to_string(e->line) + ", " + std::to_string(e->col) + ")", K::RG, false, e->sty}; // the VM's bytes(str): the string's bytes unchanged
	case ExprType::VAR: {
		auto *v = static_cast<VarExpr *>(e);
		if (v->name == "None" && e->sty && e->sty->k == TK::None) return Em{"nullptr", K::NL};
		if (v->name == "self" && cur && cur->cls) { const std::string me = objCpp(cur->cls->name) + "(this)"; return Em{selfCs() ? "ys::ctag_if(ys_cs, " + me + ")" : me, K::O, false, e->sty}; }
		VarInfo *vi = find(v->name);
		if (vi && vi->acc && accReads.count(e) && vi->k == K::I && !vi->boxed && !vi->dyn) return Em{"(double)(" + vi->cpp + ")", K::F};
		if (!vi && e->sty && e->sty->k == TK::Func) return namedFnValue(v->name, e);
		if (!vi && e->sty && e->sty->k == TK::Float && !classes.count(v->name) && (v->name == "PI" || v->name == "E" || v->name == "PHI" || v->name == "G" || v->name == "G_EARTH" || v->name == "EPSILON_0" || v->name == "PLANCK_H")) { // S25: a Math constant imported by name (`import * from Math`, `import PI from Math`)
			Em r = fromV("ys::get_mod(\"Math\", " + quote(v->name) + ")", e->sty, e->line, e->col);
			r.c = "([]() { static const double _c = " + r.c + "; return _c; })()";
			return r;
		}
		if (!vi && v->name == "obj" && cur && cur->cls && e->sty && e->sty->k == TK::ClassObj) return Em{"this->ys_clsid()", K::CL, false, e->sty}; // 8F
		if (!vi && e->sty && e->sty->k == TK::ClassObj && gUserClasses.count(v->name) && classes.count(v->name)) return Em{"(&ys_cid_" + v->name + ")", K::CL, false, e->sty}; // LT8A
		if (!vi) unsup("name '" + v->name + "'", e->line, e->col);
		if (vi->k == K::N && e->sty && e->sty->k == TK::None) return Em{"nullptr", K::NL}; // LT2
		if (vi->eref && isList(vi->k) && vi->gcnt.empty() && vi->ty) return Em{vi->cpp + ".ref()", vi->k, false, vi->ty}; // 8F: a reference to a dict entry that is a list: the list itself (a place), ReferenceError when dead
		if (vi->eref) return Em{vi->k == K::B ? "((bool)" + vi->cpp + ".val())" : vi->cpp + ".val()", vi->k}; // ReferenceError when dead; no statement that bumps the counter mentions q (erefCheck)
		if (vi->k == K::X && errVars.count(v->name)) return Em{vi->cpp, K::ER};
		if (vi->k == K::X) unsup("use of an error value", e->line, e->col);
		if (vi->dyn) return Em{"ys::clone(" + vi->cpp + ")", K::I, true};
		if (vi->boxed && vi->isAlias && constTags && wctx.on) { // `let r = @rows[i]` names the element's own cell: a write through r meets the const mark of the element
			const std::string at = std::to_string(wctx.line) + ", " + std::to_string(wctx.col);
			return Em{"(*ys::" + (wctx.index ? "wci(" + vi->cpp + ", " + at + ")" : "wcm(" + vi->cpp + ", " + quote(wctx.method) + ", " + at + ")") + ")", vi->k};
		}
		if (vi->boxed) return Em{"(*" + vi->cpp + ")", vi->k};
		if (vi->k == K::P) { // the checker narrowed the name: the node has the plain type
			K want = kindOf(e->sty);
			if (want == K::N || want == K::NL) return Em{"nullptr", K::NL};
			if (want != K::P) return Em{"ys::unopt(" + vi->cpp + ")", want, false, e->sty};
		}
		if (vi->k == K::U && vi->ty && e->sty && flatListT(e->sty) && (hasMember(vi->ty, TK::List) || hasMember(vi->ty, TK::Dict) || hasMember(vi->ty, TK::Set))) return Em{"(*std::get<" + altCpp(e->sty) + ">(" + vi->cpp + "))", kindOf(e->sty), false, e->sty}; // LT8B: narrowed to the list member
		if (vi->k == K::U && vi->ty && e->sty && genAlt(e->sty)) return Em{"std::get<" + altCpp(e->sty) + ">(" + vi->cpp + ")", kindOf(e->sty), false, e->sty}; // S2: narrowed to a fixed-width number, bytes or a function
		if (vi->k == K::U && vi->ty && e->sty && (kindOf(e->sty) == K::I || kindOf(e->sty) == K::F || kindOf(e->sty) == K::B || kindOf(e->sty) == K::S || (kindOf(e->sty) == K::O && e->sty->k == TK::Class) || (kindOf(e->sty) == K::T && tupleAlt(e->sty))) && !bigT(e->sty)) return Em{"std::get<" + altCpp(e->sty) + ">(" + vi->cpp + ")", kindOf(e->sty), false, kindOf(e->sty) == K::O || kindOf(e->sty) == K::T ? e->sty : nullptr}; // the checker narrowed the name to one member (S18)
		if (vi->k == K::U && vi->ty && e->sty && e->sty->k == TK::Union && kindOf(e->sty) == K::O && isClassUnion(vi->ty)) return Em{"ys::un_opt_obj<" + cppT(classOfType(e->sty)) + ">(" + vi->cpp + ")", K::O, false, e->sty}; // the union of objects narrowed to one class and None
		if (vi->k == K::U && vi->ty && e->sty && kindOf(e->sty) == K::U && cppT(e->sty) != cppT(vi->ty)) return Em{"ys::un_narrow<" + cppT(e->sty) + ">(" + vi->cpp + ")", K::U, false, e->sty}; // the checker narrowed the name (None removed)
		if (!vi->tlSyncs.empty()) { // 8H
			std::string c = "(";
			for (auto &sy : vi->tlSyncs) c += "ys::tl_sync(" + vi->cpp + ", " + std::to_string(sy.first) + ", ys::V::of(" + sy.second + ")), ";
			return Em{c + vi->cpp + ")", vi->k, false, nullptr};
		}
		return Em{vi->cpp, vi->k, false, vi->k == K::U || vi->k == K::VC ? e->sty : nullptr};
	}
	case ExprType::LAMBDA: return lambdaExpr(static_cast<LambdaExpr *>(e));
	case ExprType::BINARY: return binExpr(static_cast<BinExpr *>(e));
	case ExprType::CALL: return callExpr(static_cast<CallExpr *>(e));
	case ExprType::METHOD_CALL: return methodCall(static_cast<MethodCallExpr *>(e));
	case ExprType::INDEX: return indexExpr(static_cast<IndexExpr *>(e));
	case ExprType::COMPREHENSION: return compExpr(static_cast<CompExpr *>(e));
	case ExprType::OWNERSHIP: {
		auto *o = static_cast<OwnershipExpr *>(e);
		if (o->mode == CopyMode::REF && badRefIndex(e) && e->sty) {
			K rk = kindOf(e->sty);
			if (rk == K::I || rk == K::F || rk == K::B || rk == K::S || rk == K::LI || rk == K::LF || rk == K::LB) {
				std::string rz = refIndexRaise(e);
				return Em{"ys::raise_v<" + cppK(rk, e->sty) + ">" + rz.substr(9), rk, false, e->sty};
			}
		}
		if (o->mode == CopyMode::REF) unsup("reference expression", e->line, e->col);
			Em v = ex(o->expr);
			if (v.k == K::O || v.k == K::LO) v.c = "(ys::clone_at(" + loc(e) + "), ys::dp(" + v.c + "))";
			else if (v.k == K::G) { // `$` copies the elements too
				std::function<bool(TypeP)> holdsObj = [&](TypeP t) { return t && (classOfType(t) || (t->k == TK::List && t->args.size() == 1 && holdsObj(t->args[0]))); };
				if (frozenStrs(v.ty)) v.c = cppT(v.ty) + "(" + v.c + ")";
				else v.c = std::string(holdsObj(v.ty) ? "(ys::clone_at(" + loc(e) + "), " : "(") + "ys::deep(" + v.c + "))";
			}
			else if (isList(v.k) || v.k == K::S) v.c = std::string(v.ty && (isStackArray(v.ty) || isBitset(v.ty)) ? cppT(v.ty) : cppOf(v.k)) + "(" + v.c + ")"; // N7: `$` of a stack_array / bitset is its own C++ type
			else if (v.k == K::LX) v.c = cppT(v.ty) + "(" + v.c + ")";
			else if (v.k == K::TO) v.c = "(ys::clone_at(" + loc(e) + "), ys::dp(" + v.c + "))";
			else if (v.k == K::D && kindOf(v.ty->args[1]) == K::O) v.c = "(ys::clone_at(" + loc(e) + "), ys::dp(" + v.c + "))";
			else if (v.k == K::D) v.c = std::string(dictCell(v.ty->args[1]) ? "ys::ddeep(" : "ys::dcopy(") + v.c + ")";
			else if (v.k == K::SE) v.c = "ys::scopy(" + v.c + ")";
			else if (v.k == K::TL) v.c = "ys::tl_deep(" + v.c + ")";
			else if (v.k == K::VC) v.c = "ys::Vec(" + v.c + ")"; // a new VectorObject (a temporary is the copy already)
			else if (v.k == K::RG && v.ty && v.ty->k == TK::Bytes) v.c = "ys::bdup(" + v.c + ")";
			// a tuple is immutable: `$t` is the tuple
			return v;
	}
	case ExprType::TERNARY: {
		auto *t = static_cast<TernaryExpr *>(e);
		if ((isList(kindOf(e->sty)) || kindOf(e->sty) == K::G || kindOf(e->sty) == K::S) && cellShape(e, false)) return Em{"(*" + handle(e, e->sty) + ")", kindOf(e->sty), false, e->sty}; // generics v5.1: a copy of the branch taken
		Em a = ex(t->trueBranch), b = ex(t->falseBranch);
		K k = kindOf(e->sty);
		if (k == K::O) { a.c = ctagIf(t->trueBranch, a.c); b.c = ctagIf(t->falseBranch, b.c); } // D190: what is stored is the branch taken, with its mark
		if (k == K::X && e->sty && e->sty->k == TK::Union && e->sty->args.size() == 2 && ((e->sty->args[0]->k == TK::Int && e->sty->args[1]->k == TK::BigInt) || (e->sty->args[0]->k == TK::BigInt && e->sty->args[1]->k == TK::Int)) && a.k == K::I && b.k == K::I) {
			// `int | bigint`: the value of the branch taken, an int or a BigInt as it is
			Em u{"(" + condOf(t->condition) + " ? " + asI(a) + " : " + asI(b) + ")", K::I, true, nullptr};
			return u;
		}
		if (k == K::X || k == K::N) unsup("conditional of type " + e->sty->str(), e->line, e->col);
		if (k == K::O || k == K::U) a.c = ctagIf(t->trueBranch, a.c), b.c = ctagIf(t->falseBranch, b.c);
		Em r;
		r.k = k;
		if (k == K::P) {
				Sink sk{"ys::S_TYPED", "", e->line, e->col};
				std::string T = cppT(e->sty);
				return Em{"(" + condOf(t->condition) + " ? " + T + "(" + conv(a, K::P, sk, e->line, e->col, e->sty) + ") : " + T + "(" + conv(b, K::P, sk, e->line, e->col, e->sty) + "))", K::P, false, e->sty};
			}
		if (k == K::NM || ((k == K::I || k == K::F) && (a.k == K::NM || b.k == K::NM))) { // `a ** b if c else 0`: the type is int, the power may still be a float
			auto nm = [&](const Em &v) { return v.k == K::NM ? v.c : v.k == K::F ? "ys::Num(" + v.c + ")" : v.big ? "ys::Num(" + v.c + ")" : "ys::Num((long long)(" + v.c + "))"; };
			return Em{"(" + condOf(t->condition) + " ? " + nm(a) + " : " + nm(b) + ")", K::NM, false, k == K::NM ? e->sty : (a.k == K::NM ? t->trueBranch : t->falseBranch)->sty};
		}

		if (k == K::U) {
			Sink sk{"ys::S_TYPED", "", e->line, e->col};
			return Em{"(" + condOf(t->condition) + " ? " + conv(a, K::U, sk, e->line, e->col, e->sty) + " : " + conv(b, K::U, sk, e->line, e->col, e->sty) + ")", K::U, false, e->sty};
		}
		if (k == K::O) {
				std::string T = cppT(e->sty);
				Sink sk{"ys::S_TYPED", "", e->line, e->col};
				r.c = "(" + condOf(t->condition) + " ? " + T + "(" + conv(a, K::O, sk, e->line, e->col) + ") : " + T + "(" + conv(b, K::O, sk, e->line, e->col) + "))";
				return r;
			}
		if (k == K::I) {
			bool big = a.big || b.big;
			r.big = big;
			r.c = "(" + condOf(t->condition) + " ? " + (big ? asI(a) : a.c) + " : " + (big ? asI(b) : b.c) + ")";
		} else if (k == K::F) {
			r.c = "(" + condOf(t->condition) + " ? " + asDouble(a) + " : " + asDouble(b) + ")";
		} else {
			if (a.k != k || b.k != k) unsup("conditional with mixed types", e->line, e->col);
			if (k == K::G) { // D221: a list of strings, when no code of the program changes a string in place: the cells the VM shares cannot be seen
				if (!strFrozen || e->sty->args.size() != 1 || !(kindOf(e->sty->args[0]) == K::S || isScalarUnion(e->sty->args[0])) || a.ty == nullptr || b.ty == nullptr || cppT(a.ty) != cppT(e->sty) || cppT(b.ty) != cppT(e->sty)) unsup("conditional that yields a list of lists or strings", e->line, e->col);
				std::string T = cppT(e->sty);
				return Em{"(" + condOf(t->condition) + " ? " + T + "(" + a.c + ") : " + T + "(" + b.c + "))", K::G, false, e->sty};
			}
			if (k == K::LO && a.k == K::LO && b.k == K::LO && a.ty && b.ty && cppT(a.ty) == cppT(e->sty) && cppT(b.ty) == cppT(e->sty)) { // a list of objects: the list is copied, the handles are shared, as a binding does
				std::string T = cppT(e->sty);
				return Em{"(" + condOf(t->condition) + " ? " + T + "(" + a.c + ") : " + T + "(" + b.c + "))", K::LO, false, e->sty};
			}
			if (k == K::D || k == K::T || k == K::SE || k == K::LO) unsup("conditional that yields a dict, set, tuple or list of objects", e->line, e->col);
			if (k == K::FN) {
				if (!a.ty || !b.ty || cppT(a.ty) != cppT(e->sty) || cppT(b.ty) != cppT(e->sty)) unsup("conditional of function values of different types", e->line, e->col);
				std::string T = cppT(e->sty);
				return Em{"(" + condOf(t->condition) + " ? " + T + "(" + a.c + ") : " + T + "(" + b.c + "))", K::FN, false, e->sty};
			}
			if (k == K::FX || k == K::LX) {
				if (!a.ty || !b.ty || cppT(a.ty) != cppT(e->sty) || cppT(b.ty) != cppT(e->sty)) unsup("conditional of fixed-width values of different types", e->line, e->col);
				std::string T = cppT(e->sty);
				return Em{"(" + condOf(t->condition) + " ? " + T + "(" + a.c + ") : " + T + "(" + b.c + "))", k, false, e->sty};
			}
			r.c = "(" + condOf(t->condition) + " ? " + cppK(k, e->sty) + "(" + a.c + ") : " + cppK(k, e->sty) + "(" + b.c + "))";
			if (cppK(k, e->sty) != cppOf(k)) r.ty = e->sty;
		}
		return r;
	}
	case ExprType::FSTRING: {
		auto *f = static_cast<FStringExpr *>(e);
		Text all{{}, true};
		for (size_t i = 0; i < f->parts.size(); i++) {
			Expr *p = f->parts[i];
			if (p->type == ExprType::STRING) { const std::string &t = static_cast<StringExpr *>(p)->val; if (!t.empty()) all.p.push_back({quote(t), true}); continue; }
			if (!p->sty) unsup("f-string part without a type", p->line, p->col);
			Text t;
			if (p->type == ExprType::CALL && static_cast<CallExpr *>(p)->name == "__format__") {
				auto *c = static_cast<CallExpr *>(p);
				if (c->args.size() != 2) unsup("format spec", p->line, p->col);
				Em v = ex(c->args[0]), sp = ex(c->args[1]);
				if (sp.k != K::S) unsup("format spec", p->line, p->col);
				Piece one;
				t.quiet = quietText(p);
				if (!formatted(c, v, one)) {
					one.kept = true;
					if (v.k == K::O) { // 8J: an object formats as its text (valueToString) under a text spec; a type letter makes the VM name the class in its error: refused
						std::string q;
						size_t qn = 0;
						if (!asStrLit(sp.c, q, qn)) unsup("format spec of an object that is not a literal", p->line, p->col);
						char last = q.size() > 2 ? q[q.size() - 2] : 0;
						if (isalpha((unsigned char)last) && last != 's') unsup("format spec of an object with a type letter", p->line, p->col);
						one.c = "ys::as_s(ys::call_func(\"__format__\", {ys::V::of(" + fmtAny(v, p->line, p->col) + "), ys::V::of(" + sp.c + ")}, " + loc(p) + "))";
					} else if (!getenv("YMM_NO_BI") && ((v.k == K::I && !v.big) || v.k == K::F || v.k == K::S || v.k == K::B)) // N9: the VM's applyFormatSpec, no bridge
						one.c = std::string("ys::bi_fmt_") + (v.k == K::I ? "i((ys::i64)(" : v.k == K::F ? "f((double)(" : v.k == K::S ? "s(std::string(" : "b((bool)(") + v.c + "), " + sp.c + ", " + loc(p) + ")";
					else one.c = "ys::as_s(ys::call_func(\"__format__\", {" + vOf(v, p->line, p->col) + ", ys::V::of(" + sp.c + ")}, " + loc(p) + "))";
				}
				if (!t.quiet && !dtorClasses.empty() && one.c[0] != '\001') { one.c = "\001 " + one.c + "; })"; one.kept = true; } // (see textPieces)
				t.p.push_back(one);
			} else t = textPieces(ex(p), p, p->line, p->col);
			bool later = false; // a part behind it runs code of the program, which may change the string this one names
			for (size_t j = i + 1; j < f->parts.size(); j++) later = later || !quietText(f->parts[j]);
			if (later) keepPieces(t);
			all.quiet = all.quiet && t.quiet;
			all.p.insert(all.p.end(), t.p.begin(), t.p.end());
		}
		return Em{makeText(all), K::S};
	}
	case ExprType::LIST: {
		auto *l = static_cast<ListExpr *>(e);
		if (isStackArray(e->sty)) return stackLit(l);
		for (auto &el : l->elements) // LT8A: `[@l[0]]` holds a copy of the value (probed: the VM does not keep the reference)
			if (el->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(el)->mode == CopyMode::REF && el->sty && (el->sty->k == TK::Int || el->sty->k == TK::Float || el->sty->k == TK::Bool || el->sty->k == TK::Str) && static_cast<OwnershipExpr *>(el)->expr->sty && static_cast<OwnershipExpr *>(el)->expr->sty->k == el->sty->k) el = static_cast<OwnershipExpr *>(el)->expr;
		K k = kindOf(e->sty);
		if (jsonT(e->sty) || (e->sty && e->sty->k == TK::List && e->sty->args.size() == 1 && e->sty->args[0]->k == TK::Any)) { // a list literal of json values, or one for a library's `any`: the VM's list, filled in order
			std::string s2 = "([&]() { ys::V _l = ys::V::newlist();";
			for (auto *x : l->elements) s2 += " ys::V::push(_l, " + vOf(ex(x), e->line, e->col) + ");";
			return Em{s2 + " return _l; })()", K::RG, false, e->sty};
		}
		if (libList(e->sty)) { // a list of library objects: the VM's list, filled in order
			std::string s2 = "([&]() { ys::V _l = ys::V::newlist();";
			for (auto *x : l->elements) s2 += " ys::V::push(_l, " + vOf(ex(x), e->line, e->col) + ");";
			return Em{s2 + " return _l; })()", K::RG, false, e->sty};
		}
		if (k == K::LO) {
			Sink sk{"ys::S_ELEM", "", e->line, e->col};
			std::string s2 = cppT(e->sty) + "{";
			for (size_t i = 0; i < l->elements.size(); i++) s2 += (i ? ", " : "") + convO(l->elements[i], sk);
			return Em{gcT(s2 + "}"), k, false, e->sty};
		}
		// int expressions that can outgrow 64 bits: the VM builds an untyped list with the BigInt in it and says what it holds where the list is stored (a typed `let`, `return`, argument, element, field)
		const bool letSink = e == compSinkExpr && !compSinkPrint, sunk = letSink || e == tupSinkExpr;
		auto sink = [&] { return letSink ? quote(compSinkPre) + ", \"\", " + std::to_string(compSinkLine) + ", " + std::to_string(compSinkCol) : quote(tupSinkPre) + ", " + quote(tupSinkInto) + ", " + std::to_string(tupSinkLine) + ", " + std::to_string(tupSinkCol); };
		auto canGrow = [&](const std::vector<Expr *> &xs) { for (Expr *x : xs) if (ex(x).big && !safeInt(x)) return true; return false; };
		auto grown = [&](const std::vector<Expr *> &xs) { // every element as a ys::I
			std::string s;
			for (size_t i = 0; i < xs.size(); i++) {
				Em v = ex(xs[i]);
				s += (i ? ", " : "") + (v.big && !safeInt(xs[i]) ? v.c : "ys::mk(" + conv(v, K::I, Sink{"ys::S_ELEM", "", e->line, e->col}, xs[i]->line, xs[i]->col) + ")");
			}
			return s;
		};
		if (k == K::G && sunk && !l->elements.empty() && kindOf(e->sty->args[0]) == K::LI && !bigT(e->sty->args[0]->args[0])) { // `[[x + 1, y], [x, y + 1]]`
			bool rows = true, any = false;
			for (Expr *x : l->elements) rows = rows && x->type == ExprType::LIST && !static_cast<ListExpr *>(x)->elements.empty();
			if (rows) for (Expr *x : l->elements) any = any || canGrow(static_cast<ListExpr *>(x)->elements);
			if (any) {
				std::string s, n;
				for (Expr *x : l->elements) {
					auto &xs = static_cast<ListExpr *>(x)->elements;
					s += (s.empty() ? "" : ", ") + grown(xs);
					n += (n.empty() ? "" : ", ") + std::to_string(xs.size()) + "u";
				}
				return Em{"ys::lit_rows({" + s + "}, {" + n + "}, " + sink() + ")", k, false, e->sty};
			}
		}
		if (k == K::G) {
			TypeP et = e->sty->args[0];
			std::string s2 = cppT(e->sty) + "{";
			for (size_t i = 0; i < l->elements.size(); i++) s2 += (i ? ", " : "") + handle(l->elements[i], et);
			return Em{s2 + "}", k};
		}
		if (k == K::LX) {
			TypeP et = e->sty->args[0];
			Sink sk{"ys::S_ELEM", "", e->line, e->col};
			std::string s2 = cppT(e->sty) + "{";
			for (size_t i = 0; i < l->elements.size(); i++) s2 += (i ? ", " : "") + convE(l->elements[i], K::FX, sk, et);
			return Em{s2 + "}", k, false, e->sty};
		}
		if (k == K::RG && l->elements.empty() && e->sty->args.size() == 1 && e->sty->args[0]->k == TK::None) return Em{"ys::V::newlist()", K::RG, false, e->sty}; // N6: `[]` typed list[None]
		if (!isList(k)) unsup("list literal of type " + e->sty->str(), e->line, e->col);
		K ek = elemOf(k);
		Sink sk{"ys::S_ELEM", "", e->line, e->col};
		if (ek == K::I && !bigT(e->sty->args[0]) && sunk && canGrow(l->elements)) return Em{"ys::lit_li({" + grown(l->elements) + "}, " + sink() + ")", k};
		std::string s = std::string(cppOf(k)) + "{";
		for (size_t i = 0; i < l->elements.size(); i++) {
			if (i) s += ", ";
			Expr *x = l->elements[i];
			Em el = ex(x); // once: literals nest, and a second look at each level doubles the work of the level below
			if (ek == K::I && el.big && !safeInt(x))
				unsup("list literal with an int expression that can overflow (the VM keeps the BigInt in an untyped list)", x->line, x->col);
			std::string v = conv(el, ek, sk, x->line, x->col);
			s += ek == K::B ? "(ys::B8)(" + v + ")" : v;
		}
		return Em{gcT(s + "}"), k};
	}
	case ExprType::SET: { // OP_BUILD_SET adds the elements in source order (insertion-ordered table)
		auto *sl = static_cast<SetExpr *>(e);
		for (size_t i = 0; i < sl->elements.size(); i++) keyKeepsText(sl->elements[i], std::vector<Expr *>(sl->elements.begin() + i + 1, sl->elements.end()));
		if (e == printArg && !sl->elements.empty() && e->sty->args.size() == 1 && e->sty->args[0]->k == TK::Class && classOfType(e->sty->args[0]) && kindOf(e->sty->args[0]) == K::O) { // 8H: `println({a, b})` of objects of one class
			std::string parts, T;
			for (size_t i = 0; i < sl->elements.size(); i++) {
				Em v = ex(sl->elements[i]);
				if (v.k != K::O || !v.ty || (i && cppT(v.ty) != T)) unsup("set literal of objects of different classes", e->line, e->col);
				T = cppT(v.ty);
				if (dunderOn(v.ty, "__equal__") || dunderOn(v.ty, "__hash__")) unsup("set literal of objects whose class has its own equality or hash", e->line, e->col);
				parts += (i ? ", " : "") + v.c;
			}
			const std::string text = (nonStrHook() ? "(ys::disp_at(" + std::to_string(e->line) + ", " + std::to_string(e->col) + "), " : std::string("(")) + "ys::fmt_oset(", objs = "std::vector<" + T + ">{" + parts + "}";
			if (!lastInLine(e)) { lateText = text; return Em{objs, K::X}; } // (println makes the text once every argument is evaluated)
			return Em{text + objs + "))", K::S};
		}
		if (kindOf(e->sty) == K::RG && sl->elements.empty() && e->sty->args.size() == 1 && e->sty->args[0]->k == TK::None) return Em{"ys::call_func(\"set\", {}, " + std::to_string(e->line) + ", " + std::to_string(e->col) + ")", K::RG, false, e->sty}; // N6: `{,}` typed set[None]
		if (kindOf(e->sty) == K::SE && sl->elements.empty() && !e->sty->args.empty()) return Em{cppT(e->sty) + "()", K::SE, false, e->sty}; // LT7: `{,}`
		if (kindOf(e->sty) != K::SE || sl->elements.empty()) unsup("set literal of type " + e->sty->str(), e->line, e->col);
		K ek = kindOf(e->sty->args[0]);
		Sink sk{"ys::S_TYPED", "", e->line, e->col};
		std::string r = tmp(), s = "\001 " + cppT(e->sty) + " " + r + ";", rev;
		size_t n = 0;
		for (Expr *x : sl->elements) {
			Em v = ex(x);
			if (v.big && !safeInt(x)) unsup("set element that can overflow", e->line, e->col);
			std::string t = r + "e" + std::to_string(n++);
			if (objKey(e->sty->args[0])) { if (!v.ty || cppT(v.ty) != cppT(e->sty->args[0])) unsup("set of objects built from another class", x->line, x->col); s += " " + cppKey(e->sty->args[0]) + " " + t + " = " + conv(v, ek, sk, x->line, x->col, e->sty->args[0]) + ";"; rev += " " + r + ".insert(std::move(" + t + "));"; continue; } // 2026-12-19 (rulings 6): a set holds the objects themselves, like a list
			s += " " + cppT(e->sty->args[0]) + " " + t + " = " + conv(v, ek, sk, x->line, x->col, e->sty->args[0]) + ";";
			rev += " " + r + ".insert(std::move(" + t + "));";
		}
		return Em{s + rev + " " + r + "; })", K::SE, false, e->sty};
	}
	case ExprType::TUPLE: {
		auto *tl = static_cast<TupleExpr *>(e);
		const bool tr = trWant.count(e); // (tupReturn)
		if (kindOf(e->sty) == K::TL && !tr) return tlLit(tl);
		if (e == printArg && lastInLine(e) && !tl->elements.empty() && e->sty->args.size() == tl->elements.size()) { // 8H: `println((a, b))` of objects: only the printed text is made
			bool all = true;
			for (Expr *x : tl->elements) all = all && x->sty && x->sty->k == TK::Class && classOfType(x->sty) && kindOf(x->sty) == K::O && (x == tl->elements[0] || !runsCode(x)); // (every element is evaluated before a hook runs)
			if (all) {
				std::string parts;
				for (size_t i = 0; i < tl->elements.size(); i++) parts += (i ? ", " : "") + std::string("ys::lstr_o(") + ex(tl->elements[i]).c + ")";
				return Em{(nonStrHook() ? "(ys::disp_at(" + std::to_string(e->line) + ", " + std::to_string(e->col) + "), " : std::string("(")) + "ys::fmt_otup({" + parts + "}))", K::S};
			}
		}
		if (kindOf(e->sty) == K::TO && tl->elements.size() == e->sty->args.size()) { // 8J: a tuple of objects and scalars
			Sink sk{"ys::S_TYPED", "", e->line, e->col};
			std::string s = cppT(e->sty) + "{", first;
			const bool turn = bindInTurn(tl->elements);
			for (size_t i = 0; i < tl->elements.size(); i++) {
				Em v = ex(tl->elements[i]);
				{ Expr *el = tl->elements[i]; const bool fromTuple = el->type == ExprType::INDEX && static_cast<IndexExpr *>(el)->base->sty && static_cast<IndexExpr *>(el)->base->sty->k == TK::Tuple && el->sty && el->sty->k == TK::Int; // an int out of a typed tuple already fits
				if (v.big && !fromTuple && !safeInt(el)) unsup("tuple element that can overflow", e->line, e->col); }
				TypeP et = e->sty->args[i];
				std::string cv = conv(v, kindOf(et), sk, tl->elements[i]->line, tl->elements[i]->col, et);
				if (kindOf(et) == K::O || kindOf(et) == K::U) cv = ctagIf(tl->elements[i], cv);
				if (turn) { const std::string t = tmp(); first += cppT(et) + " " + t + " = " + cv + "; "; cv = "std::move(" + t + ")"; }
				s += (i ? ", " : "") + cv;
			}
			return Em{turn ? "\001 " + first + s + "}; })" : s + "}", K::TO, false, e->sty};
		}
		if ((kindOf(e->sty) != K::T && !tr) || tl->elements.size() != e->sty->args.size()) unsup("tuple literal of type " + e->sty->str(), e->line, e->col);
		Sink sk{"ys::S_TYPED", "", e->line, e->col};
		const std::string T = tr ? tupResCpp(e->sty) : cppT(e->sty);
		bool anyBig = false;
		std::vector<size_t> bigAt;
		for (size_t i = 0; i < tl->elements.size(); i++) { // does an element's value outgrow 64 bits? (the static type does not say)
			Em v0 = ex(tl->elements[i]);
			{ Expr *el = tl->elements[i]; const bool fromTuple = el->type == ExprType::INDEX && static_cast<IndexExpr *>(el)->base->sty && static_cast<IndexExpr *>(el)->base->sty->k == TK::Tuple && el->sty && el->sty->k == TK::Int; // an int out of a typed tuple already fits
			if (v0.big && !fromTuple && !safeInt(el)) { anyBig = true; bigAt.push_back(i); } }
		}
		if (anyBig) {
			if (e != tupSinkExpr) unsup("tuple element that can overflow (the VM words the error as a tuple type mismatch)", e->line, e->col);
			for (auto *a : e->sty->args) if (a->k == TK::Enum || (a->k == TK::Tuple && !tr)) unsup("overflowing tuple with enum or nested tuple elements", e->line, e->col);
			// every element is evaluated in order into a temporary; a boxed int among them raises the VM's error, which names the statement
			std::string r = tmp(), s2 = "\001 ", names, flags, built;
			for (size_t i = 0; i < tl->elements.size(); i++) {
				Em v = ex(tl->elements[i]);
				std::string t = r + "e" + std::to_string(i);
				bool isBig = std::find(bigAt.begin(), bigAt.end(), i) != bigAt.end();
				TypeP et = e->sty->args[i];
				bool var = false;
				if (tr && !isBig && !tupOwned(tl->elements[i], var)) unsup("a list, dict or set in a returned tuple that something else may hold too (the VM shares it)", tl->elements[i]->line, tl->elements[i]->col);
				if (isBig) {
					s2 += "ys::I " + t + " = " + v.c + "; ";
					flags += (i ? ", " : "") + t;
					built += (i ? ", " : "") + t + ".v";
				} else {
					const std::string cv = conv(v, kindOf(et), sk, tl->elements[i]->line, tl->elements[i]->col, et);
					s2 += cppT(et) + " " + t + " = " + ((kindOf(et) == K::O || kindOf(et) == K::U) ? ctagIf(tl->elements[i], cv) : cv) + "; ";
					flags += (i ? ", " : "") + std::string("ys::mk(0)");
					built += (i ? ", " : "") + std::string("std::move(") + t + ")";
				}
				names += (i ? ", " : "") + quote(vmTypeWord(et));
			}
			s2 += "ys::raise_tuple_big(" + quote(tupSinkPre) + ", " + quote(tupSinkInto.empty() ? vmTypeWord(e->sty) : tupSinkInto) + ", {" + names + "}, {" + flags + "}, " + std::to_string(tupSinkLine) + ", " + std::to_string(tupSinkCol) + "); ";
			return Em{s2 + T + "{" + built + "}; })", tr ? K::TR : K::T, false, e->sty};
		}
		std::string s = T + "{", first;
		const bool turn = bindInTurn(tl->elements);
		for (size_t i = 0; i < tl->elements.size(); i++) {
			Em v = ex(tl->elements[i]);
			if (v.big && !safeInt(tl->elements[i])) bigAt.push_back(i);
			TypeP et = e->sty->args[i];
			std::string cv = conv(v, kindOf(et), sk, tl->elements[i]->line, tl->elements[i]->col, et); // braced list: left to right
			if (kindOf(et) == K::O || kindOf(et) == K::U) cv = ctagIf(tl->elements[i], cv);
			bool early = false; // the tuple constructor binds a variable by reference: a call in a later element must not change what it reads
			for (size_t j = i + 1; j < tl->elements.size() && !early; j++) early = laterWrites(tl->elements[i], tl->elements[j]) == 1 || turnSeen(tl->elements[i], tl->elements[j]);
			bool var = false;
			if (tr && !tupOwned(tl->elements[i], var)) unsup("a list, dict or set in a returned tuple that something else may hold too (the VM shares it)", tl->elements[i]->line, tl->elements[i]->col);
			if (var) { s += (i ? ", " : "") + std::string("std::move(") + cv + ")"; continue; } // moved once every element is evaluated: what a later element does to the list shows, as in the VM
			if (turn) { const std::string t = tmp(); first += cppT(et) + " " + t + " = " + cv + "; "; cv = "std::move(" + t + ")"; }
			s += (i ? ", " : "") + (early && !turn ? cppT(et) + "(" + cv + ")" : cv);
		}
		return Em{turn ? "\001 " + first + s + "}; })" : s + "}", tr ? K::TR : K::T, false, e->sty};
	}
	case ExprType::DICT: {
		auto *dl = static_cast<DictExpr *>(e);
		if (jsonT(e->sty) || (e->sty && e->sty->k == TK::Dict && e->sty->args.size() == 2 && e->sty->args[1]->k == TK::Any)) { // a dict literal of json values, or one for a library's bare `dict` (functions too): the VM's dict, filled in order
			std::string s2 = "([&]() { ys::V _d = ys::V::newdict();";
			for (auto &kv : dl->items) s2 += " ys::V::dict_put(_d, " + vOf(ex(kv.first), e->line, e->col) + ", " + vOf(ex(kv.second), e->line, e->col) + ");";
			return Em{s2 + " return _d; })()", K::RG, false, e->sty};
		}
		if (kindOf(e->sty) == K::RG && dl->items.empty() && e->sty->args.size() == 2 && e->sty->args[0]->k == TK::None) return Em{"ys::V::newdict()", K::RG, false, e->sty}; // N6: `{}` typed dict[None, None]
		if (kindOf(e->sty) != K::D) unsup("dict literal of type " + e->sty->str(), e->line, e->col);
		if (bigT(e->sty->args[1]) && !dl->items.empty()) unsup("dict literal with bigint values", e->line, e->col);
		K kk = kindOf(e->sty->args[0]), vk = kindOf(e->sty->args[1]);
		Sink sk{"ys::S_TYPED", "", e->line, e->col};
		std::string r = tmp(), s = "\001 " + cppT(e->sty) + " " + r + ";";
		// the pairs are evaluated in source order and written in source order (OP_BUILD_DICT): a repeated key keeps its first position
		// and takes the last value
		std::string rev;
		size_t n = 0;
		for (auto &kv : dl->items) {
			bool cellV = dictCell(e->sty->args[1]) && !objKey(e->sty->args[0]) && cellShape(kv.second, false); // generics v5.1: the value is taken as a cell below
			Em k = ex(kv.first), v = cellV ? Em() : ex(kv.second);
			if (vk == K::O || vk == K::U) v.c = ctagIf(kv.second, v.c); // D190
			if ((k.big && !safeInt(kv.first)) || (v.big && !safeInt(kv.second))) unsup("dict literal with an int expression that can overflow (the VM words the error as a dict type mismatch)", e->line, e->col);
			std::string tk = r + "k" + std::to_string(n), tv = r + "v" + std::to_string(n);
			if (objKey(e->sty->args[0])) { if (!k.ty || cppT(k.ty) != cppT(e->sty->args[0])) unsup("dict keyed by objects built from another class", e->line, e->col); s += " " + cppKey(e->sty->args[0]) + " " + tk + " = " + conv(k, kk, sk, kv.first->line, kv.first->col, e->sty->args[0]) + "; " + cppT(e->sty->args[1]) + " " + tv + " = " + conv(v, vk, sk, kv.second->line, kv.second->col, e->sty->args[1]) + ";"; rev += " " + r + ".insert_or_assign(std::move(" + tk + "), std::move(" + tv + "));"; n++; continue; }
			if (dictCell(e->sty->args[1])) {
				if (cellShape(kv.second, false)) { // generics v5.1: a generic call whose result the VM shares is the dict's very list
					s += " " + cppT(e->sty->args[0]) + " " + tk + " = " + conv(k, kk, sk, kv.first->line, kv.first->col, e->sty->args[0]) + "; ys::Cp<" + cppT(e->sty->args[1]) + "> " + tv + " = " + handle(kv.second, e->sty->args[1]) + ";";
				} else if (kv.second->type == ExprType::VAR && e->sty->args[1]->k == TK::List) { // 8H: the variable's own cell (it is boxed: computeBoxed)
					s += " " + cppT(e->sty->args[0]) + " " + tk + " = " + conv(k, kk, sk, kv.first->line, kv.first->col, e->sty->args[0]) + "; ys::Cp<" + cppT(e->sty->args[1]) + "> " + tv + " = " + handle(kv.second, e->sty->args[1]) + ";";
				} else {
				if (kv.second->type == ExprType::METHOD_CALL) unsup("a dict value that is a list or dict handed out by a method (the VM shares the field; only list fields are cells)", e->line, e->col); // N1 (D196)
				if (!(kv.second->type == ExprType::LIST || kv.second->type == ExprType::DICT || kv.second->type == ExprType::COMPREHENSION)) unsup("dict literal whose list or dict value is not a fresh list or dict (the VM shares it)", e->line, e->col);
				s += " " + cppT(e->sty->args[0]) + " " + tk + " = " + conv(k, kk, sk, kv.first->line, kv.first->col, e->sty->args[0]) + "; ys::Cp<" + cppT(e->sty->args[1]) + "> " + tv + " = ys::mkc<" + cppT(e->sty->args[1]) + ">(" + conv(v, vk, sk, kv.second->line, kv.second->col, e->sty->args[1]) + ");";
				}
			} else
				s += " " + cppT(e->sty->args[0]) + " " + tk + " = " + conv(k, kk, sk, kv.first->line, kv.first->col, e->sty->args[0]) + "; " + cppT(e->sty->args[1]) + " " + tv + " = " + ((vk == K::O || vk == K::U) ? ctagIf(kv.second, conv(v, vk, sk, kv.second->line, kv.second->col, e->sty->args[1])) : conv(v, vk, sk, kv.second->line, kv.second->col, e->sty->args[1])) + ";";
			rev += " " + r + ".insert_or_assign(std::move(" + tk + "), std::move(" + tv + "));";
			n++;
		}
		s += rev;
		return Em{s + " " + r + "; })", K::D, false, e->sty};
	}
	case ExprType::INC_DEC: { // `x++` / `++xs[i]` as a value (S13): the old / the new value of an int variable or list element; the target is read twice, so it must be pure
		auto *inc = static_cast<IncDecExpr *>(e);
		Expr *t = inc->expr;
		if (t->sty && kindOf(t->sty) == K::O) return incObj(inc, true);
		if (!t->sty || kindOf(t->sty) != K::I || bigT(t->sty) || !(t->type == ExprType::VAR || t->type == ExprType::INDEX)) unsup("++/-- as a value on this target", e->line, e->col);
		bool pure = true;
		visit(t, [&](Expr *x) {
			if (x->type == ExprType::BINARY) { auto op = static_cast<BinExpr *>(x)->op; if (op != TokenType::PLUS && op != TokenType::MINUS) pure = false; }
			else if (!(x->type == ExprType::VAR || x->type == ExprType::NUMBER || x->type == ExprType::INDEX)) pure = false;
		});
		if (!pure) unsup("++/-- as a value on a target with side effects", e->line, e->col);
		Em rd = ex(t);
		if (rd.k != K::I || rd.big) unsup("++/-- as a value on this target", e->line, e->col);
		std::string st, o = tmp();
		st += incCheck(inc, "");
		assign(incToAssign(inc), st, 0);
		if (inc->isPrefix) return Em{"\001 " + st + " long long " + o + " = " + rd.c + "; " + o + "; })", K::I, false, t->sty};
		// the store runs first so a bad index raises the store's error text (the VM's ++ says "out of bounds", a plain read "out of range"); the old value is the new one -/+ 1
		return Em{"\001 " + st + " long long " + o + " = " + rd.c + (inc->isIncrement ? " - 1" : " + 1") + "; " + o + "; })", K::I, false, t->sty};
	}
	case ExprType::GET: {
		auto *g = static_cast<GetExpr *>(e);
		if (e->res && e->res->kind == Resolved::ModuleFunction && e->sty && e->sty->k == TK::Func) return namedFnValueRaw(g->name, e); // `Math.Sqrt` as a value
		if (e->res && (e->res->kind == Resolved::BoundMethod || e->res->kind == Resolved::UnboundMethod)) return methodValue(g); // `t.get` / `T.get` as a value
		if (g->name == "__function_names__" && g->object->sty && g->object->sty->k == TK::Module && g->object->sty->name == "Math" && kindOf(e->sty) == K::D) { // `Math.__function_names__`: the VM lists no function of a library (probed): three empty lists
			std::string body = "\001 static " + cppT(e->sty) + " _d = [&]() { " + cppT(e->sty) + " _d; ";
			for (const char *lv : {"public", "private", "protected"}) body += "_d[std::string(\"" + std::string(lv) + "\")] = ys::mkc<std::vector<ys::Cp<std::string>>>(std::vector<ys::Cp<std::string>>{}); ";
			return Em{body + "return _d; }(); _d; })", K::D, false, e->sty};
		}
		if (g->object->sty && g->object->sty->k == TK::Module && g->object->sty->name.compare(0, 5, "file:") == 0) { // `f.NAME`: a variable of the module
			auto mit = modId.find(g->object->sty->name.substr(5));
			if (mit == modId.end() || mit->second < 0) unsup("namespace member of a module that is not loaded", e->line, e->col);
			std::string vn;
			for (Stmt *st : mods[mit->second].program)
				if (st->type == StmtType::LET) { const std::string &n = static_cast<LetStmt *>(st)->name; if (n == g->name || n == g->name + "__ymod" + std::to_string(mit->second)) vn = n; }
			if (vn.empty() && e->sty && e->sty->k == TK::Func && kindOf(e->sty) == K::FN) { // LT8I: `ns.f` as a value: the module's function
				for (Stmt *st : mods[mit->second].program)
					if (st->type == StmtType::FUNC) { const std::string &n = static_cast<FuncStmt *>(st)->name; if (n == g->name || n == g->name + "__ymod" + std::to_string(mit->second)) return namedFnValue(n, e); }
			}
			if (vn.empty()) unsup("namespace member that is not a variable of the module", e->line, e->col);
			VarExpr v(vn);
			v.line = e->line; v.col = e->col; v.sty = e->sty;
			return ex(&v);
		}
		if ((g->object->type == ExprType::VAR && errVars.count(static_cast<VarExpr *>(g->object)->name)) || (g->object->sty && g->object->sty->k == TK::Class && kindOf(g->object->sty) == K::ER && (g->object->type == ExprType::VAR || g->object->type == ExprType::GET))) {
			std::string base = g->object->type == ExprType::VAR && errVars.count(static_cast<VarExpr *>(g->object)->name) ? VN(static_cast<VarExpr *>(g->object)->name) : "(" + ex(g->object).c + ")";
			if (g->name == "message") return Em{base + ".message()", K::S};
			if (g->name == "code") return Em{"ys::mk(" + base + ".code())", K::I, true};
			if (g->name == "line") return Em{"(long long)" + base + ".line()", K::I};
			if (g->name == "col") return Em{"(long long)" + base + ".col()", K::I};
			if (g->name == "__class_name__") return Em{base + ".type()", K::S};
			if (g->name == "errors" && kindOf(e->sty) == K::G) return Em{"ys::err_kids(" + base + ")", K::G, false, e->sty}; // AggregateError: the failed tasks' errors in spawn order
			unsup("error attribute ." + g->name, e->line, e->col);
		}
		if (g->object->type == ExprType::VAR && g->object->sty && g->object->sty->k == TK::ClassObj && g->name == "code" && !classes.count(static_cast<VarExpr *>(g->object)->name) && !enumMembers.count(static_cast<VarExpr *>(g->object)->name) && findErrorType(static_cast<VarExpr *>(g->object)->name))
			return Em{"ys::err_code(" + quote(static_cast<VarExpr *>(g->object)->name) + ")", K::I}; // `ValueError.code`
		if (g->object->sty && g->object->sty->k == TK::Module) {
			K k = kindOf(e->sty);
			std::string v = "ys::get_mod(" + quote(g->object->sty->name) + ", " + quote(g->name) + ")";
			Em r = fromV(v, e->sty, e->line, e->col);
			// a constant: read it once
			r.c = "([]() { static const " + (k == K::FX ? cppT(e->sty) : k == K::RG ? std::string("ys::V") : std::string(cppOf(k))) + " _c = " + (k == K::I ? "ys::to_int(" + r.c + ", ys::S_TYPED, \"\", 0, 0)" : r.c) + "; return _c; })()";
			r.big = false;
			return r;
		}
			if (g->name != "__mro__" && g->name != "__parents__" && g->object->type == ExprType::VAR && g->object->sty && g->object->sty->k == TK::ClassObj && enumMembers.count(static_cast<VarExpr *>(g->object)->name)) {
				for (auto &m : enumMembers[static_cast<VarExpr *>(g->object)->name])
					if (m.first == g->name && kindOf(g->sty) == K::X) unsup("member of a float or mixed enum", e->line, e->col);
					else if (m.first == g->name) return m.second.isStr ? Em{strLit(m.second.s), K::S} : Em{intLit(m.second.i), K::I};
				unsup("enum member " + g->name, e->line, e->col);
			}
			if (g->name == "__class_name__" && g->object->type == ExprType::VAR && static_cast<VarExpr *>(g->object)->name == "obj" && cur && cur->cls && g->object->sty && g->object->sty->k == TK::ClassObj) return Em{"std::string(this->ys_cname())", K::S}; // LT2
			if (g->name == "__class_name__" && g->object->sty && classOfType(g->object->sty)) return Em{"std::string(" + guardObj(g->object, 'g', g->name, g->line, g->col) + "->ys_cname())", K::S};
			if (g->name == "__class_name__" && g->object->type == ExprType::VAR && g->object->sty && g->object->sty->k == TK::ClassObj && classes.count(static_cast<VarExpr *>(g->object)->name)) return Em{strLit(dn(static_cast<VarExpr *>(g->object)->name)), K::S}; // S25: `Cls.__class_name__` (an instance of a generic: the name the program wrote)
			if (g->name == "__mro__" && g->object->type == ExprType::VAR && g->object->sty && g->object->sty->k == TK::ClassObj && classes.count(static_cast<VarExpr *>(g->object)->name)) {
				std::string r;
				for (CInfo *x : classes[static_cast<VarExpr *>(g->object)->name].mro) {
					if (!x->errRoot.empty()) unsup("__mro__ of a class inheriting a built-in error", e->line, e->col);
					r += (r.empty() ? "" : ", ") + std::string("ys::mkc<std::string>(") + strLit(x->name) + ")";
				}
				return Em{"std::vector<ys::Cp<std::string>>{" + r + "}", K::G, false, e->sty};
			}
			if (g->name == "__class_name__" && g->object->sty && g->object->sty->k == TK::ClassObj && kindOf(g->object->sty) == K::CL && !(g->object->type == ExprType::VAR && static_cast<VarExpr *>(g->object)->name == "obj")) // LT8A: the name of a class held in a value
				return Em{"std::string(" + ex(g->object).c + "->name)", K::S};
			if (g->name == "__super__") { // LT8A: the first parent class, as a class value
				if (g->object->type == ExprType::VAR && static_cast<VarExpr *>(g->object)->name == "obj" && !find("obj") && cur && cur->cls && g->object->sty && g->object->sty->k == TK::ClassObj) { // D229: `obj.__super__`: the parent of the run-time class of the receiver (not lexical)
					std::string body = "[&]() -> const ys::ClassId * { const ys::ClassId *k_ = this->ys_clsid(); ";
					for (CInfo *ci : classOrder) {
						if (!isAncestor(cur->cls, ci)) continue;
						if (!ci->decl || ci->decl->parents.empty() || !classes.count(ci->decl->parents[0])) unsup(".__super__ of this class", e->line, e->col);
						body += "if (k_ == &ys_cid_" + ci->name + ") return &ys_cid_" + ci->decl->parents[0] + "; ";
					}
					return Em{body + "return nullptr; }()", K::CL, false, e->sty};
				}
				std::string cn, recvC;
				if (g->object->type == ExprType::VAR && g->object->sty && g->object->sty->k == TK::ClassObj && !find(static_cast<VarExpr *>(g->object)->name)) cn = static_cast<VarExpr *>(g->object)->name;
				else if (g->object->sty && classOfType(g->object->sty)) {
					cn = classOfType(g->object->sty)->name;
					if (!classes.count(cn)) unsup("attribute ." + g->name, e->line, e->col);
					const bool exactCls = (g->object->type == ExprType::VAR && static_cast<VarExpr *>(g->object)->name == "self" && cur && cur->cls) // 8L: inside a method `self.__super__` is lexical (the VM: the parent of the class that wrote the method)
						|| (g->object->type == ExprType::CALL && !static_cast<CallExpr *>(g->object)->callee && static_cast<CallExpr *>(g->object)->res && static_cast<CallExpr *>(g->object)->res->kind == Resolved::Constructor); // a fresh instance: its class is the one written
					if (!exactCls) for (CInfo *o : classOrder) if (o != &classes[cn] && isAncestor(&classes[cn], o)) unsup(".__super__ of an instance of a class that has derived classes", e->line, e->col);
					recvC = guardObj(g->object, 'g', g->name, g->line, g->col);
				}
				if (!classes.count(cn) || !classes[cn].decl || classes[cn].decl->parents.empty() || !classes.count(classes[cn].decl->parents[0])) unsup(".__super__ of this class", e->line, e->col);
				std::string t = "(&ys_cid_" + classes[cn].decl->parents[0] + ")";
				return Em{recvC.empty() ? t : "((void)" + recvC + ", " + t + ")", K::CL, false, e->sty};
			}
			if (g->name == "__function_count__" || g->name == "__ordered_var_names__") { // generics 4: the names the VM lists, counted
				if (g->name != "__function_count__" || !g->object->sty) unsup("attribute ." + g->name, e->line, e->col);
				std::string cn, recvC;
				bool onClass = g->object->type == ExprType::VAR && g->object->sty->k == TK::ClassObj && !find(static_cast<VarExpr *>(g->object)->name);
				if (onClass) cn = static_cast<VarExpr *>(g->object)->name;
				else if (classOfType(g->object->sty)) {
					cn = classOfType(g->object->sty)->name;
					if (!classes.count(cn)) unsup("attribute ." + g->name, e->line, e->col);
					for (CInfo *o : classOrder) if (o != &classes[cn] && isAncestor(&classes[cn], o)) unsup("." + g->name + " of an instance of a class that has derived classes", e->line, e->col);
					recvC = guardObj(g->object, 'g', g->name, g->line, g->col);
				}
				if (!classes.count(cn) || !classes[cn].errRoot.empty()) unsup("attribute ." + g->name, e->line, e->col);
				std::set<std::string> names;
				for (CInfo *x : classes[cn].mro) {
					if (!x->decl || !x->errRoot.empty()) unsup(g->name + " of a class chain with a built-in error", e->line, e->col);
					for (Stmt *st : x->decl->publicBody) // D229: the VM counts the public methods only (the private and protected ones were counted before)
						if (st->type == StmtType::FUNC) names.insert(static_cast<FuncStmt *>(st)->genericOrigin.empty() ? static_cast<FuncStmt *>(st)->name : static_cast<FuncStmt *>(st)->genericOrigin);
					for (auto &em : x->decl->erasedMethods) if (em.second == 0) names.insert(em.first);
				}
				std::string n = "(long long)" + std::to_string(names.size());
				return Em{recvC.empty() ? n : "((void)" + recvC + ", " + n + ")", K::I, false, e->sty};
			}
			const bool cntRefl = g->name == "__var_count__" || g->name == "__var_names__" || g->name == "__all_count__" || g->name == "__all_names__"; // D229: the public variable (and method) names the VM lists
			const bool valRefl = g->name == "__var_values__" || g->name == "__var_pairs__" || g->name == "__var_reverse_pairs__" || g->name == "__variable_pairs__";
			if ((g->name == "__function_names__" || g->name == "__variable_names__" || valRefl || cntRefl) && g->object->sty) { // 8L: the names by access level, sorted, merged over the MRO (probed); a class nothing derives from, or a fresh instance
				std::string cn, recvC;
				bool fresh = g->object->type == ExprType::CALL && !static_cast<CallExpr *>(g->object)->callee && static_cast<CallExpr *>(g->object)->res && static_cast<CallExpr *>(g->object)->res->kind == Resolved::Constructor;
				bool onClass = g->object->type == ExprType::VAR && g->object->sty->k == TK::ClassObj && !find(static_cast<VarExpr *>(g->object)->name);
				if (onClass) cn = static_cast<VarExpr *>(g->object)->name;
				else if (classOfType(g->object->sty)) {
					cn = classOfType(g->object->sty)->name;
					if (!classes.count(cn)) unsup("attribute ." + g->name, e->line, e->col);
					if (!fresh) for (CInfo *o : classOrder) if (o != &classes[cn] && isAncestor(&classes[cn], o)) unsup("." + g->name + " of an instance of a class that has derived classes", e->line, e->col);
					recvC = guardObj(g->object, 'g', g->name, g->line, g->col);
				}
				if (!classes.count(cn) || !classes[cn].errRoot.empty() || kindOf(e->sty) != (valRefl ? K::RG : cntRefl ? (g->name.find("_count__") != std::string::npos ? K::I : K::SE) : K::D)) unsup("attribute ." + g->name, e->line, e->col);
				CInfo &ci = classes[cn];
				std::set<std::string> fn[3], cv[3], iv[3]; // public, private, protected
				std::map<CInfo *, std::map<std::string, int>> stAcc; // the section each class-body variable was written in
				for (CInfo *x : ci.mro) {
					if (!x->decl || !x->errRoot.empty()) unsup(g->name + " of a class chain with a built-in error", e->line, e->col);
					std::vector<Stmt *> *bodies[3] = {&x->decl->publicBody, &x->decl->privateBody, &x->decl->protectedBody};
					for (int a = 0; a < 3; a++)
						for (Stmt *st : *bodies[a]) {
							if (st->type == StmtType::FUNC) fn[a].insert(static_cast<FuncStmt *>(st)->genericOrigin.empty() ? static_cast<FuncStmt *>(st)->name : static_cast<FuncStmt *>(st)->genericOrigin); // a generic method instance (`map_str`) is the method the program wrote (`map`)
							else if (st->type == StmtType::LET) { std::string ln = static_cast<LetStmt *>(st)->name; if ((valRefl || cntRefl) && ln.compare(0, 5, "self.") == 0) unsup(g->name + " of a class that declares an instance field in its body", e->line, e->col); std::string sn = ln.compare(0, 4, "obj.") == 0 ? ln.substr(4) : ln; auto *sl = static_cast<LetStmt *>(st); const int ea = sl->accessExplicit ? (int)sl->access : a; /* D229: `let private X` in the public section is private */ cv[ea].insert(sn); stAcc[x][sn] = ea; }
							else unsup(g->name + " of this class", e->line, e->col);
						}
					for (auto &em : x->decl->erasedMethods) fn[em.second].insert(em.first); // the generic methods of the class: the VM lists them whether or not an instance exists
					for (FuncStmt *f : x->methods) if (f->name == "__construct__") { // every `let self.x` must be a direct statement of the constructor (a field made in a branch exists only sometimes)
						size_t top = 0, all = 0;
						for (Stmt *b : f->body) if (b->type == StmtType::LET && static_cast<LetStmt *>(b)->name.compare(0, 5, "self.") == 0) top++;
						visitStmts(f->body, [&](Stmt *b) { if (b->type == StmtType::LET && static_cast<LetStmt *>(b)->name.compare(0, 5, "self.") == 0) all++; }, [](Expr *) {});
						if (top != all) unsup(g->name + " of a class whose constructor makes fields conditionally", e->line, e->col);
					}
					for (LetStmt *l : x->cfields) iv[(int)l->access].insert(l->name.substr(5));
				}
				const bool inst = !onClass;
				if (valRefl || cntRefl) { // the VM's order (src/reflection.cpp orderedFields, vm.cpp): base classes first, each in the order its constructor declares; values read now
					if (!trackedOwners.empty()) unsup(g->name + " of a class whose fields may be missing", e->line, e->col);
					struct It { std::string name, ce; TypeP t; int accVar, accNear; bool isInst; };
					std::vector<It> items;
					auto accOfInst = [&](CInfo *x, const std::string &n, int &acc) { for (LetStmt *l : x->cfields) if (l->name == "self." + n) { acc = (int)l->access; return true; } return false; };
					for (CInfo *x : ci.mro) {
						if (x->ctors.size() > 1) unsup(g->name + " of a class with several constructors (the field order is the order they first run)", e->line, e->col);
						for (FuncStmt *f : x->methods) if (f->name != "__construct__") visitStmts(f->body, [&](Stmt *b) { if (b->type == StmtType::LET && static_cast<LetStmt *>(b)->name.compare(0, 5, "self.") == 0) unsup(g->name + " of a class whose method declares a field", e->line, e->col); }, [](Expr *) {});
					}
					std::set<std::string> rs;
					if (inst) for (auto it = ci.mro.rbegin(); it != ci.mro.rend(); ++it)
						for (LetStmt *l : (*it)->cfields) {
							std::string n = l->name.substr(5);
							if (!rs.insert(n).second) continue;
							int nearAcc = 0;
							for (CInfo *x : ci.mro) if (accOfInst(x, n, nearAcc) || (stAcc.count(x) && stAcc[x].count(n) && (nearAcc = stAcc[x][n], true))) break;
							items.push_back(It{n, "o_->" + FLD(n) + fsfx(n, l->sty) + (l->isWeak ? ".lock()" : ""), l->sty, nearAcc, nearAcc, true});
						}
					for (CInfo *x : ci.mro) {
						int perSection[3] = {0, 0, 0}; // the VM walks a class's variables in hash order: one per section is safe
						for (LetStmt *l : x->statics) if (++perSection[stAcc.count(x) && stAcc[x].count(l->name.substr(4)) ? stAcc[x][l->name.substr(4)] : 0] > 1) unsup(g->name + " of a class with several class variables of one access level (the VM lists them in hash order)", e->line, e->col);
						for (LetStmt *l : x->statics) {
							std::string n = l->name.substr(4);
							int own = stAcc.count(x) && stAcc[x].count(n) ? stAcc[x][n] : 0, nearAcc = 0;
							for (CInfo *y : ci.mro) if (accOfInst(y, n, nearAcc) || (stAcc.count(y) && stAcc[y].count(n) && (nearAcc = stAcc[y][n], true))) break;
							items.push_back(It{n, "sget_" + x->name + "_" + n + "()", l->sty, own, nearAcc, false});
						}
					}
					if (cntRefl) { // `__var_count__` / `__var_names__` (public variables) and `__all_*` (plus the public methods): distinct names in the VM's order, the methods in the iteration order of its `unordered_map`
						std::vector<std::string> nm;
						std::set<std::string> sn;
						for (const It &it : items) if (it.accVar == 0 && sn.insert(it.name).second) nm.push_back(it.name);
						if (g->name.compare(0, 6, "__all_") == 0)
							for (CInfo *x : ci.mro) { // the methods of each class of the MRO, in the order the VM defines them (public, private, protected section), listed in its hash map's order
								if (!x->decl->erasedMethods.empty()) unsup(g->name + " of a class with generic methods", e->line, e->col);
								std::unordered_map<std::string, int> mm;
								std::map<std::string, int> sec;
								std::vector<Stmt *> *bodies[3] = {&x->decl->publicBody, &x->decl->privateBody, &x->decl->protectedBody};
								for (int a = 0; a < 3; a++)
									for (Stmt *st : *bodies[a])
										if (st->type == StmtType::FUNC) {
											auto *fd = static_cast<FuncStmt *>(st);
											if (!fd->genericOrigin.empty() || (sec.count(fd->name) && sec[fd->name] != a)) unsup(g->name + " of a class with generic or re-sectioned methods", e->line, e->col);
											sec[fd->name] = a;
											mm[fd->name] = a;
										}
								for (auto &kv : mm) if (kv.second == 0 && sn.insert(kv.first).second) nm.push_back(kv.first);
							}
						if (g->name.find("_count__") != std::string::npos) {
							std::string n = "(long long)" + std::to_string(nm.size());
							return Em{recvC.empty() ? n : "((void)" + recvC + ", " + n + ")", K::I, false, e->sty};
						}
						std::string lst;
						for (auto &n : nm) lst += (lst.empty() ? "" : ", ") + strLit(n);
						return Em{"[&]() { " + (recvC.empty() ? std::string() : "(void)" + recvC + "; ") + cppT(e->sty) + " r_; for (const std::string &n_ : std::vector<std::string>{" + lst + "}) r_.insert(n_); return r_; }()", K::SE, false, e->sty};
					}
					auto vexp = [&](const It &it) {
						if (it.t && it.t->k == TK::None) return std::string("ys::V::none()");
						K k = kindOf(it.t);
						if (!it.t || bigT(it.t) || !(k == K::I || k == K::F || k == K::B || k == K::S)) unsup(g->name + " of a class with a field of type " + (it.t ? it.t->str() : std::string("?")), e->line, e->col);
						return "ys::V::of(" + it.ce + ")";
					};
					std::string pre = std::string("[&]() { ") + (inst ? "auto o_ = " + recvC + "; (void)o_; " : "");
					if (g->name == "__variable_pairs__") {
						static const char *lv[3] = {"public", "private", "protected"};
std::string body = pre + "ys::V d_ = ys::V::newdict(); ";
						for (int a = 0; a < 3; a++) {
							body += "{ ys::V e_ = ys::V::newdict(); ";
							for (int w = 0; w < 2; w++) {
								std::set<std::string> seen;
								body += "{ ys::V m_ = ys::V::newdict(); ";
								for (const It &it : items) {
									if (it.isInst == (w == 1) || it.accNear != a) continue;
									if (!it.isInst && !seen.insert(it.name).second) continue;
									body += "ys::V::dict_put(m_, ys::V::s(" + strLit(it.name) + "), ys::reflect_ref(" + vexp(it) + ")); ";
								}
								body += "ys::V::dict_put(e_, ys::V::s(" + strLit(w ? "class" : "instance") + "), m_); } ";
							}
							body += "ys::V::dict_put(d_, ys::V::s(" + strLit(lv[a]) + "), e_); } ";
						}
						return Em{body + "return d_; }()", K::RG, false, e->sty};
					}
					const bool vals = g->name == "__var_values__", rev = g->name == "__var_reverse_pairs__";
					std::string body = pre + "ys::V r_ = " + (vals ? "ys::V::newlist(); " : "ys::V::newdict(); ");
					std::set<std::string> seen;
					for (const It &it : items) {
						if (it.accVar != 0) continue;
						if (!vals && !seen.insert(it.name).second) continue;
						body += vals ? "ys::V::push(r_, " + vexp(it) + "); " : rev ? "ys::V::dict_put(r_, " + vexp(it) + ", ys::V::s(" + strLit(it.name) + ")); " : "ys::V::dict_put(r_, ys::V::s(" + strLit(it.name) + "), " + vexp(it) + "); ";
					}
					return Em{body + "return r_; }()", K::RG, false, e->sty};
				}
				auto lit = [&](const std::set<std::string> &v) {
					std::string r;
					for (auto &n : v) r += (r.empty() ? "" : ", ") + std::string("ys::mkc<std::string>(") + strLit(n) + ")";
					return "ys::mkc<std::vector<ys::Cp<std::string>>>(std::vector<ys::Cp<std::string>>{" + r + "})";
				};
				static const char *lv[3] = {"public", "private", "protected"};
				// a static table: an index chain on the result (`C.__variable_names__["public"]["instance"]`) reads cells of a temporary that would be gone at the end of the statement (shortcut: a list taken out of the
				// table and changed shows the change in the next read; no row does that)
				std::string body = "\001 static " + cppT(e->sty) + " _d = [&]() { " + cppT(e->sty) + " _d; ";
				if (g->name == "__function_names__") {
					for (int a = 0; a < 3; a++) body += "_d[std::string(" + strLit(lv[a]) + ")] = " + lit(fn[a]) + "; ";
				} else {
					for (int a = 0; a < 3; a++) {
						std::string inner = cppT(e->sty->args[1]);
						body += "{ " + inner + " _e; _e[std::string(\"instance\")] = " + lit(inst ? iv[a] : std::set<std::string>()) + "; _e[std::string(\"class\")] = " + lit(cv[a]) + "; _d[std::string(" + strLit(lv[a]) + ")] = ys::mkc<" + inner + ">(std::move(_e)); } ";
					}
				}
				body += "return _d; }(); " + (recvC.empty() ? std::string() : "(void)(" + recvC + "); ") + "_d; })";
				return Em{body, K::D, false, e->sty};
			}
			if (g->name == "__parents__" || g->name == "__mro__") { // reflection on a class named in the file or a built-in error, or an instance of a class nothing derives from
				std::vector<std::string> names;
				bool known = false;
				std::string recvC; // an instance receiver: evaluated for its effects
				std::string cn;
				if (g->object->type == ExprType::VAR && g->object->sty && g->object->sty->k == TK::ClassObj) cn = static_cast<VarExpr *>(g->object)->name;
				else if (g->object->sty && classOfType(g->object->sty)) {
					cn = classOfType(g->object->sty)->name;
					if (!classes.count(cn)) unsup("attribute ." + g->name, e->line, e->col);
					for (CInfo *o : classOrder) if (o != &classes[cn] && isAncestor(&classes[cn], o)) unsup("." + g->name + " of an instance of a class that has derived classes", e->line, e->col);
					recvC = guardObj(g->object, 'g', g->name, g->line, g->col);
				}
				if (classes.count(cn)) {
					CInfo &ci = classes[cn];
					if (g->name == "__parents__") { if (ci.decl) { names = ci.decl->parents; known = true; } }
					else { known = true; for (CInfo *x : ci.mro) { if (!x->errRoot.empty()) known = false; names.push_back(x->name); } }
				} else if (!cn.empty() && enumDecls.count(cn)) { // an enum class: its chain of enums, then Enum
					known = true;
					if (g->name == "__parents__") names = enumDecls[cn]->parents;
					else {
						for (std::string x = cn; enumDecls.count(x); x = enumDecls[x]->parents[0]) names.push_back(x);
						names.push_back("Enum");
					}
				} else if (!cn.empty() && !enumMembers.count(cn) && findErrorType(cn)) {
					known = true;
					if (g->name == "__parents__") { if (*findErrorType(cn)->parent) names.push_back(findErrorType(cn)->parent); }
					else for (const ErrorTypeInfo *x = findErrorType(cn); x; x = *x->parent ? findErrorType(x->parent) : nullptr) names.push_back(x->name);
				}
				if (known) {
					std::string r;
					if (g->name == "__parents__") {
						for (auto &n : names) r += (r.empty() ? "" : ", ") + std::string("ys::V::s(") + strLit(n) + ")";
						std::string t = "ys::V::tup({" + r + "})";
						return Em{recvC.empty() ? t : "((void)" + recvC + ", " + t + ")", K::RG, false, e->sty};
					}
					for (auto &n : names) r += (r.empty() ? "" : ", ") + std::string("ys::mkc<std::string>(") + strLit(n) + ")";
					std::string t = "std::vector<ys::Cp<std::string>>{" + r + "}";
					return Em{recvC.empty() ? t : "((void)" + recvC + ", " + t + ")", K::G, false, e->sty};
				}
			}
			{
				StaticRef sr;
				if (staticRefOf(g, sr)) {
					K fk = kindOf(e->sty);
					if (fk != kindOf(sr.decl->sty)) unsup("static field read at another type", e->line, e->col);
					if (sr.mode == 0) {
						if (!cur || !cur->cls) unsup("obj.field outside a method", e->line, e->col);
						return Em{"this->ys_sget_" + g->name + "()", fk, false, e->sty};
					}
					if (sr.mode == 1) return Em{"sget_" + sr.cls->name + "_" + g->name + "()", fk, false, e->sty};
					return Em{guardObj(g->object, 'g', g->name, g->line, g->col) + "->ys_sget_" + g->name + "()", fk, false, e->sty};
				}
			}
			if (g->object->sty && classOfType(g->object->sty)) {
				K fk = kindOf(e->sty);
				if (!(fk == K::N && e->sty && e->sty->k == TK::None) && !(fk == K::I || fk == K::M || fk == K::F || fk == K::FX || fk == K::B || fk == K::S || fk == K::LI || fk == K::LF || fk == K::LB || fk == K::O || fk == K::LO || fk == K::G || fk == K::P || fk == K::U || fk == K::NM || fk == K::T || fk == K::ER || fk == K::CL || fk == K::FN || fk == K::HD || fk == K::D || fk == K::SE || (fk == K::RG && e->sty && (e->sty->k == TK::Bytes || e->sty->k == TK::Tuple || libValT(e->sty) || libClassType(e->sty) || fileUnionT(e->sty) || isFxUnion(e->sty) || isWideUnion(e->sty) || libList(e->sty))))) unsup("field of type " + (e->sty ? e->sty->str() : std::string("?")), e->line, e->col);
				const std::string ck = trackedF(g->object->sty, g->name) ? "->ys_ck_" + FLD(g->name) + "(" + std::to_string(g->line) + ", " + std::to_string(g->col) + ")" : std::string();
				if (bigT(e->sty)) return Em{"ys::num_I(" + guardObj(g->object, 'g', g->name, g->line, g->col) + ck + "->" + FLD(g->name) + ")", K::I, true, e->sty}; // a bigint field is a ys::Num: the read is a copy
				if (constTags && wctx.on && fieldConst(g->object->sty, g->name) && (isCellKind(fk) || fk == K::D || fk == K::SE || fk == K::LO || fk == K::U || fk == K::P)) { // a write through a field that may hold a const value: the VM raises ConstError at the write
					if (!cellField(g->name, e->sty) || weakF(g->object->sty, g->name) || narrowedOpt(g) || fk == K::S) unsup("a field that may hold a const value (stored from a const source) changed in place, and that is no list cell", g->line, g->col);
					const std::string at = std::to_string(wctx.line) + ", " + std::to_string(wctx.col);
					const std::string cell = guardObj(g->object, 'g', g->name, g->line, g->col) + ck + "->" + FLD(g->name) + ".cell()";
					return Em{"(*ys::" + (wctx.index ? "wci(" + cell + ", " + at + ")" : "wcm(" + cell + ", " + quote(wctx.method) + ", " + at + ")") + ")", fk, false, e->sty};
				}
				if (narrowedOpt(g)) return Em{guardObj(g->object, 'g', g->name, g->line, g->col) + ck + "->" + FLD(g->name) + fsfx(g->name, e->sty) + ".value()", fk, false, e->sty};
				return Em{guardObj(g->object, 'g', g->name, g->line, g->col) + ck + "->" + FLD(g->name) + fsfx(g->name, e->sty) + (weakF(g->object->sty, g->name) ? ".lock()" : ""), fk, false, e->sty};
			}
		if (libClassType(g->object->sty) && strictLibField(g->object->sty->name, g->name, nullptr)) { // a property of a library object: the field of the VM's instance
			Em recv = ex(g->object);
			std::string rv = tmp();
			return fromV("\001 ys::V " + rv + " = " + recv.c + "; ys::get_field(" + rv + ", " + quote(g->name) + ", " + std::to_string(g->line) + ", " + std::to_string(g->col) + "); })", e->sty, e->line, e->col);
		}
		if (libClassType(g->object->sty) && e->sty && e->sty->k == TK::Invalid) { // a property the library's signature file does not list (the checker types it `<error>`): the VM's own value, read by name
			Em recv = ex(g->object);
			std::string rv = tmp();
			return Em{"\001 ys::V " + rv + " = " + recv.c + "; ys::get_field(" + rv + ", " + quote(g->name) + ", " + std::to_string(g->line) + ", " + std::to_string(g->col) + "); })", K::RG, false, nullptr};
		}
		if (g->object->sty && g->object->sty->k == TK::Union && kindOf(g->object->sty) == K::U && isClassUnion(g->object->sty) && e->sty) { // a field every class of the union has, with one type (checked): read through the variant
			K fk = kindOf(e->sty);
			bool simple = fk == K::I || fk == K::F || fk == K::B || fk == K::S;
			for (TypeP a : g->object->sty->args) if (a->k != TK::Class || !classOfType(a) || trackedF(a, g->name)) simple = false;
			if (simple && !bigT(e->sty)) {
				Em o = ex(g->object);
				return Em{"std::visit([&](const auto &o_) -> " + cppT(e->sty) + " { return o_->" + FLD(g->name) + "; }, " + o.c + ")", fk, false, e->sty};
			}
		}
		if (g->object->sty && g->object->sty->k == TK::Class && g->object->sty->name == "object") unsup("member ." + g->name + " of an `object()` read without narrowing (needs `if o is C as v:`)", e->line, e->col);
		unsup("attribute ." + g->name + " of " + (g->object->sty ? g->object->sty->str() : std::string("?")) + " : " + (e->sty ? e->sty->str() : std::string("?")), e->line, e->col);
	}
	case ExprType::SLICE: { // `x[a:b:c]` handed to a class's `__at__(s: slice)`: the VM's slice object
		auto *sl = static_cast<SliceExpr *>(e);
		Expr *parts[3] = {sl->start, sl->end, sl->step};
		std::string args;
		for (int i = 0; i < 3; i++) {
			if (!parts[i]) { args += std::string(i ? ", " : "") + "ys::V::none()"; continue; }
			Em v = ex(parts[i]);
			if (v.k != K::I) unsup("slice bound of this type", e->line, e->col);
			args += std::string(i ? ", " : "") + vOf(v, e->line, e->col);
		}
		return Em{"ys::V::slice(" + args + ")", K::RG, false, e->sty};
	}
	case ExprType::RANGE: { // S21: `a..b`, `a...b`, `a..b..s` as a value (a for-loop header is handled by the loop)
		auto *r = static_cast<RangeExpr *>(e);
		if (kindOf(e->sty) != K::RG) unsup("range of this type", e->line, e->col);
		auto part = [&](Expr *x, const char *dflt) {
			if (!x) return std::string(dflt);
			Em v = ex(x);
			if ((v.k != K::I || v.big) && v.k != K::F) unsup("range bound of this type", x->line, x->col);
			return vOf(v, x->line, x->col);
		};
		std::string parts = part(r->start, "ys::V::of((long long)0)") + ", " + part(r->end, "ys::V::of((long long)0)") + ", " + part(r->step, "ys::V::of((long long)1)");
		return Em{"ys::range_v({" + parts + "}, " + (r->startInclusive ? "true" : "false") + ", " + (r->endInclusive ? "true" : "false") + ", " + loc(e) + ")", K::RG, false, e->sty};
	}
	case ExprType::VECTOR: return vecLit(static_cast<VectorExpr *>(e));
	default: unsup("expression kind", e->line, e->col);
	}
}

// a variable or an element chain: something an in-place method changes for good
bool Emitter::isPlace(Expr *x) {
	if (x->type == ExprType::VAR) return true;
	if (x->type == ExprType::GET) {
		StaticRef sr; // 8G: a list static field is the slot itself (sget returns it by reference)
		if (x->sty && (isList(kindOf(x->sty)) || kindOf(x->sty) == K::G) && staticRefOf(static_cast<GetExpr *>(x), sr)) return true;
		return x->sty && kindOf(x->sty) != K::S && classOfType(static_cast<GetExpr *>(x)->object->sty);
	}
	if (x->type == ExprType::INDEX) {
		auto *ix = static_cast<IndexExpr *>(x);
		if (ix->index->type == ExprType::RANGE || ix->index->type == ExprType::SLICE) return false;
		if (ix->base->sty && kindOf(ix->base->sty) == K::D && dictCell(ix->base->sty->args[1])) return isPlace(ix->base);
		if (ix->base->sty && kindOf(ix->base->sty) == K::M) return isPlace(ix->base); // a row of a matrix is a C++ reference into it (D191)
		return ix->base->sty && kindOf(ix->base->sty) == K::G && isPlace(ix->base);
	}
	return false;
}

// a function with a `return` of a value the checker marked const-shared (an element or field of a const value, a const field) or of a const list parameter itself: the VM's result keeps the const mark
bool Emitter::returnsConstParam(const FuncStmt *f) {
	bool any = false;
	visitStmts(f->body, [&](Stmt *st) {
		if (st->type != StmtType::RETURN || !static_cast<ReturnStmt *>(st)->value) return;
		Expr *v = static_cast<ReturnStmt *>(st)->value;
		if (gConstShared.count(v)) any = true;
		else if (v->type == ExprType::VAR && v->sty && (v->sty->k == TK::List || v->sty->k == TK::Dict || v->sty->k == TK::Set) && f->typeParams.empty()) // `return xs` of a const parameter: the VM's result keeps the mark
			for (auto &p : f->params)
				if (p.isConst && p.mode != CopyMode::REF && p.name == static_cast<VarExpr *>(v)->name) any = true;
	}, [](Expr *) {});
	return any;
}

// the std::shared_ptr a list element takes for the expression x (element type et): the VM puts the very object into the list when x is a
// variable or an element, and a fresh object otherwise (probed in docs/strict-mode-log-s4.md)
std::string Emitter::handle(Expr *x, TypeP et) {
	std::string r = handleRaw(x, et), marked = ctagIf(x, r); // D190: a const source put in a collection keeps its const bit
	return marked == r ? cellFor(x, et, r) : marked;
}
std::string Emitter::handleRaw(Expr *x, TypeP et) {
	std::string T = cppT(et);
	if (!constTags && gConstShared.count(x)) unsup("a list, dict or set reached through a const value, put where the VM shares it and keeps it const (ConstError on a later change)", x->line, x->col);
	if ((x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL) && x->res && x->res->decl && returnsConstParam(x->res->decl)) unsup("a call that returns a const value (a const parameter, field or an element of one), put where the VM shares it and keeps it const", x->line, x->col);
	if (sharedResult(x)) unsup("the result of a method that hands out a list, dict or set something else holds, stored where the VM shares it", x->line, x->col);
	if (kindOf(et) == K::T) {
		Em v = ex(x);
		if (v.k != K::T || !v.ty || cppT(v.ty) != T) unsup("list element tuple of another type", x->line, x->col);
		return "ys::mkc<" + T + ">(" + v.c + ")";
	}
	if (kindOf(et) == K::NM) {
		Sink sk{"ys::S_ELEM", "", x->line, x->col};
		return "ys::mkc<ys::Num>(" + conv(ex(x), K::NM, sk, x->line, x->col, et) + ")";
	}
	if (kindOf(et) == K::U) {
		Sink sk{"ys::S_ELEM", "", x->line, x->col};
		if (x->sty && flatListT(x->sty)) return "ys::mkc<" + cppT(et) + ">(" + unList(x, et, true) + ")";
		return "ys::mkc<" + cppT(et) + ">(" + conv(ex(x), K::U, sk, x->line, x->col, et) + ")";
	}
	if (kindOf(et) == K::P) { // 8L: an element of a `T | None` list: an optional in a cell (immutable, never observed as shared)
		Sink sk{"ys::S_TYPED", "", x->line, x->col};
		return "ys::mkc<" + T + ">(" + conv(ex(x), K::P, sk, x->line, x->col, et) + ")";
	}
	if (kindOf(et) == K::CL) { // 8D: a class value (an immutable pointer to the class id)
		Em v = ex(x);
		if (v.k != K::CL) unsup("list element of another type", x->line, x->col);
		return "ys::mkc<ys::Cls>(" + v.c + ")";
	}
	if (bigT(et)) { // an element of a list[bigint]: an int or a BigInt, stored as it is
		Sink sk{"ys::S_ELEM", "", x->line, x->col};
		return "ys::mkc<ys::Num>(ys::Num(" + conv(ex(x), K::I, sk, x->line, x->col, et) + "))";
	}
	switch (x->type) {
	case ExprType::VAR: {
		VarInfo *vi = find(static_cast<VarExpr *>(x)->name);
		if (kindOf(et) == K::HD && (!vi || !vi->boxed)) break; // a task / channel / lock handle is a counted reference: the list's cell holds the same one
		if (kindOf(et) == K::FN && (!vi || !vi->boxed)) break; // a function value is a shared std::function (its captures are shared boxes): the list takes a copy in a cell of its own
		if (!vi) unsup("name in a list", x->line, x->col);
		if (!vi->boxed && kindOf(et) == K::D && retLit && fins.empty() && !vi->global && !vi->viaRef && !vi->capBoxed && !vi->eref && !vi->isAlias && !vi->dyn && !vi->borrowed) { // 8M: shortcut: only `return [.., d]` of a local or by-value dict: nothing can reach d after the return
			for (Expr *el : static_cast<ListExpr *>(retLit)->elements) if (el == x) return "ys::mkc<" + cppT(et) + ">(" + vi->cpp + ")";
		}
		if (!vi->boxed && strFrozen && kindOf(et) == K::S && et->k == TK::Str && x->sty && x->sty->k == TK::Str) { // D221: no string is changed in place anywhere: the cell the VM shares with the variable cannot be told from a copy
			Em v = ex(x);
			if (v.k == K::S) return "ys::mkc<" + T + ">(" + v.c + ")";
		}
		if (!vi->boxed && deadArg(x) && (kindOf(et) == K::G || kindOf(et) == K::LI || kindOf(et) == K::LF || kindOf(et) == K::LB || kindOf(et) == K::LO)) { Em v = ex(x); if (v.k == kindOf(et)) return "ys::mkc<" + T + ">(" + v.c + ")"; } // the last use of a local: the cell takes the list
		if (!vi->boxed) unsup("sharing a variable that is not held in a cell", x->line, x->col);
		return vi->cpp;
	}
	case ExprType::INDEX: {
		auto *ix = static_cast<IndexExpr *>(x);
		if (ix->base->sty && kindOf(ix->base->sty) == K::D && dictCell(ix->base->sty->args[1])) unsup("a list held by a dict put in a list (the VM shares it)", x->line, x->col);
		if (ix->index->type != ExprType::RANGE && ix->index->type != ExprType::SLICE && ix->base->sty && kindOf(ix->base->sty) == K::G) {
			std::string bind, r;
			if (withHeld(ix->base, {ix->index}, {&ix->index}, bind, [&] { r = handleRaw(x, et); })) return "\001 " + bind + r + "; })";
			Em base = ex(ix->base), idx = ex(ix->index);
			if (idx.k != K::I) unsup("index of this type", x->line, x->col);
			const std::string at = "ys::at(" + base.c + ", " + idx.c + ", " + loc(ix) + ")";
			return plainBase(ix->base) ? "ys::mkc<" + T + ">(" + at + ")" : at;
		}
		break;
	}
	case ExprType::OWNERSHIP: {
		auto *o = static_cast<OwnershipExpr *>(x);
		if (o->mode == CopyMode::REF) unsup("reference expression", x->line, x->col);
		return "ys::mkc<" + T + ">(" + ex(x).c + ")";
	}
	case ExprType::TERNARY: {
		if (!shapeAny && !cellShape(x, false)) {
			// D221: a conditional of strings put in a list: with no in-place string change in the program, the element is a new cell holding the string of the branch taken
			auto *tt = static_cast<TernaryExpr *>(x);
			if (strFrozen && kindOf(et) == K::S && et->k == TK::Str && x->sty && x->sty->k == TK::Str && tt->trueBranch->sty && tt->falseBranch->sty && tt->trueBranch->sty->k == TK::Str && tt->falseBranch->sty->k == TK::Str) return "ys::mkc<" + T + ">(" + ex(x).c + ")";
			// a conditional of lists: the VM puts the very list of the branch taken (a variable, an element) or the fresh list of a call; each branch is made as it would be alone
			if (isList(kindOf(et)) && kindOf(x->sty) == kindOf(et) && tt->trueBranch->sty && tt->falseBranch->sty && cppT(tt->trueBranch->sty) == cppT(et) && cppT(tt->falseBranch->sty) == cppT(et)) {
				std::string c = condOf(tt->condition), a = handle(tt->trueBranch, et), b = handle(tt->falseBranch, et);
				return "(" + c + " ? " + a + " : " + b + ")";
			}
			unsup("conditional in a list element", x->line, x->col);
		}
		auto *t = static_cast<TernaryExpr *>(x); // generics v5.1: `[a if c else b]` with a generic call whose result the VM shares: the element is the cell of the branch taken
		return "(" + condOf(t->condition) + " ? " + handle(t->trueBranch, et) + " : " + handle(t->falseBranch, et) + ")";
	}
	case ExprType::GET: if (x->res && (x->res->kind == Resolved::BoundMethod || x->res->kind == Resolved::UnboundMethod || x->res->kind == Resolved::ModuleFunction)) break; // a function value: the list takes a copy
		{
			auto *g = static_cast<GetExpr *>(x); // N5 (D202): a field that is an FCell is shared by its cell
			if (g->object->sty && classOfType(g->object->sty) && cellField(g->name, x->sty) && !trackedF(g->object->sty, g->name) && cppT(x->sty) == T && simpleObj(g->object))
				return guardObj(g->object, 'g', g->name, g->line, g->col) + "->" + FLD(g->name) + ".cell()";
		}
		// D221: a string field put in a list is a copy of the string when nothing changes a string in place (probed: the VM keeps the field and the element apart)
		if (strFrozen && kindOf(et) == K::S && et->k == TK::Str && x->sty && x->sty->k == TK::Str) return "ys::mkc<" + T + ">(" + ex(x).c + ")";
		unsup("attribute in a list element", x->line, x->col);
	default: break;
	}
	if (x->type == ExprType::BINARY && (static_cast<BinExpr *>(x)->op == TokenType::AND || static_cast<BinExpr *>(x)->op == TokenType::OR) && (shapeAny || cellShape(x, false)) && !static_cast<BinExpr *>(x)->bar) {
		// generics v5.1: `a and b` / `a or b` yield one of the operands itself: the cell of the one taken (the left operand is evaluated once)
		auto *b = static_cast<BinExpr *>(x);
		std::string t = tmp();
		Em lt{"(*" + t + ")", kindOf(et), false, et};
		bool isAnd = b->op == TokenType::AND;
		std::string rc = handle(b->right, et);
		return "[&]() -> ys::Cp<" + T + "> { ys::Cp<" + T + "> " + t + " = " + handle(b->left, et) + "; if (" + truthy(lt) + ") return " + (isAnd ? rc : t) + "; return " + (isAnd ? t : rc) + "; }()";
	}
	if (Expr *tc = twinCallOf(x, false)) { // generics v5 (5a): the instance hands back the very cell the VM would share
		if (fns[tc->res->decl].refTwin) unsup("a field of an object (not a shared cell) returned by a method, put where the VM shares it", x->line, x->col);
		if (cppT(fns[tc->res->decl].retTy) != T) unsup("a generic call whose result the VM shares, put in a list of another type", x->line, x->col);
		return twinCell(tc);
	}
	if ((kindOf(et) == K::D || kindOf(et) == K::SE) && (x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL || x->type == ExprType::GET || x->type == ExprType::INDEX) && !freshContExpr(x)) unsup("a dict or set that may be held elsewhere, put in a list (the VM shares it)", x->line, x->col); // D224: a list of dicts / sets
	if (x->type == ExprType::METHOD_CALL && (isList(kindOf(et)) || kindOf(et) == K::G || kindOf(et) == K::LX) && !freshListExpr(x)) unsup("a list handed out by a method (virtual, inherited or of a family: the VM shares the field) put in a list", x->line, x->col); // N1 (D196)
	if ((isList(kindOf(et)) || kindOf(et) == K::G || kindOf(et) == K::LX) && (x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL) && !freshListExpr(x)) // LT8I: a call can return a list that is held elsewhere (`return self.items`); the VM puts that very list into this one
		unsup("a call that may return a list held elsewhere, put in a list (the VM shares it)", x->line, x->col);
	Em v = ex(x);
	if (v.k != kindOf(et)) unsup("list element of another type", x->line, x->col);
	return "ys::mkc<" + T + ">(" + v.c + ")";
}

// `s.split(",")[2]`: that piece alone; the list is only built for the IndexError
bool Emitter::splitPiece(Expr *x, double *at) {
	auto *ix = x->type == ExprType::INDEX ? static_cast<IndexExpr *>(x) : nullptr;
	auto *m = ix && ix->base->type == ExprType::METHOD_CALL ? static_cast<MethodCallExpr *>(ix->base) : nullptr;
	double k = 0;
	if (!m || m->method != "split" || m->args.size() != 1 || !m->res || m->res->kind != Resolved::BuiltinMethod || !m->object->sty || kindOf(m->object->sty) != K::S || !simpleObj(m->object)) return false;
	if (m->args[0]->type != ExprType::STRING || static_cast<StringExpr *>(m->args[0])->val.empty() || !litNum(ix->index, k) || k != std::floor(k) || k < -1 || k > 1000 || getenv("YMM_NO_METHODS")) return false;
	if (at) *at = k;
	return true;
}

Em Emitter::indexExpr(IndexExpr *ix) {
	if (ix->base->type == ExprType::VAR && ix->index->type == ExprType::NUMBER) // a group of an in-place regex match (rxLet proved every use has this form)
		if (VarInfo *mv = find(static_cast<VarExpr *>(ix->base)->name); mv && mv->rx) return Em{mv->cpp + ".at(" + std::to_string((long long)static_cast<NumberExpr *>(ix->index)->val) + ", " + loc(ix) + ")", K::S};
	if (double k = 0; splitPiece(ix, &k) && !rawEm.count(ix->base)) {
		auto *m = static_cast<MethodCallExpr *>(ix->base);
		gUsesMeth = true;
		const std::string s = ex(m->object).c, sep = ex(m->args[0]).c;
		return Em{"ys::sm::s_piece(" + s + ", " + sep + ", " + std::to_string((long long)k) + ", " + loc(ix) + ")", K::S};
	}
	if ((twinCallOf(ix->base, false) || cellShape(ix->base)) && ix->index->type != ExprType::RANGE && ix->index->type != ExprType::SLICE) return withTwinRecv(ix->base, [&] { return indexExpr(ix); });
	{
		Em held;
		std::string bind;
		if (withHeld(ix->base, {ix->index}, {&ix->index}, bind, [&] { held = indexExpr(ix); })) { held.c = "\001 " + bind + held.c + "; })"; return held; }
	}
	std::string where = loc(ix);
	if (ix->base->sty && ix->base->sty->k == TK::Module && ix->base->sty->name.compare(0, 5, "file:") == 0 && ix->index->type == ExprType::STRING) { // LT8I: `ns["name"]` reads the module's variable / function like `ns.name`
		GetExpr g(ix->base, static_cast<StringExpr *>(ix->index)->val);
		g.line = ix->line; g.col = ix->col; g.sty = ix->sty;
		return ex(&g);
	}
	if (ix->res && ix->res->kind == Resolved::Magic) {
		auto it = fns.find(ix->res->decl);
		if (it == fns.end() || !it->second.cls || !classOfType(ix->base->sty)) unsup("index method outside the file", ix->line, ix->col);
		return bindCall(it->second, {ix->index}, ix->line, ix->col, objRef(ix->base), it->second.cpp, it->second.ret);
	}
	if (ix->base->sty && ((ix->base->sty->k == TK::Bytes && (ix->index->type == ExprType::SLICE || ix->index->type == ExprType::RANGE)) || libList(ix->base->sty) || (jsonT(ix->base->sty) && ix->base->sty->k != TK::Json) || (ix->base->sty->k == TK::Tuple && kindOf(ix->base->sty) == K::RG))) { // (a tuple of any length too) bytes: the VM's own indexing on the BytesObject (reads only; a store is refused where it is emitted)
		Em base = ex(ix->base);
		if (ix->index->type == ExprType::SLICE) {
			auto *sl = static_cast<SliceExpr *>(ix->index);
			Expr *parts[3] = {sl->start, sl->end, sl->step};
			bool calm = ix->base->sty->k == TK::Bytes && base.k == K::RG && !runsCode(ix->base);
			int have = 0, busy = 0;
			for (Expr *p : parts) if (p) {
				have++;
				if (p->type != ExprType::NUMBER && p->type != ExprType::VAR) busy++;
				if (runsCode(p)) calm = false;
				if (laterWrites(ix->base, p) == 1) unsup("a slice bound whose evaluation replaces the sliced value", ix->line, ix->col);
			}
			// calm (bytes, nothing that runs code): C++ on the vector with the VM's slice indices. Several bounds are worked out in order: the first that fails is the error
			std::string args, lets;
			for (Expr *p : parts) {
				if (!p) { args += calm ? ", false, ys::mk(0)" : ", ys::V::none()"; continue; }
				Em v = ex(p);
				if (v.k != K::I) unsup("slice bound of this type", ix->line, ix->col);
				std::string c = calm ? asI(v) : vOf(v, ix->line, ix->col);
				if (have > 1 && busy) { const std::string t = tmp(); lets += "auto " + t + " = " + c + "; "; c = t; }
				args += (calm ? ", true, " : ", ") + c;
			}
			const std::string call = std::string(calm ? "ys::bytes_pslice(" : "ys::vm_slice(") + base.c + args + ", " + where + ")";
			return Em{lets.empty() ? call : "[&]() { " + lets + "return " + call + "; }()", K::RG, false, ix->sty};
		}
		if (ix->index->type == ExprType::RANGE) unsup("a range as the index of bytes", ix->line, ix->col);
		Em idx = ex(ix->index);
		if (idx.k != K::I && !(idx.k == K::S && ix->base->sty->k == TK::Dict && jsonT(ix->base->sty))) unsup("index of this type", ix->line, ix->col);
		return fromV("ys::vm_index(" + base.c + ", " + vOf(idx, ix->line, ix->col) + ", " + where + ")", ix->sty, ix->line, ix->col);
	}
	if (std::string held; ix->index->type != ExprType::SLICE && ix->index->type != ExprType::RANGE && libHeld(ix->base, held)) { // `req.headers["host"]`: the one element, out of the dict the library object holds
		Em idx = ex(ix->index);
		if (idx.k != K::I && idx.k != K::S) unsup("index of this type", ix->line, ix->col);
		return fromV("ys::vm_index(" + held + ", " + vOf(idx, ix->line, ix->col) + ", " + where + ")", ix->sty, ix->line, ix->col);
	}
	if (ix->base->sty && ix->base->sty->k == TK::Range && ix->index->type != ExprType::SLICE && ix->index->type != ExprType::RANGE) { // LT-B1: r[i] on a range value: the VM's own indexing
		if (!intRangeExpr(ix->base) && !(ix->base->sty->args.size() == 1 && (ix->base->sty->args[0]->k == TK::Int || ix->base->sty->args[0]->k == TK::Float) && ix->sty && ix->sty->k == ix->base->sty->args[0]->k)) unsup("indexing a range of unknown element type", ix->line, ix->col);
		Em base = ex(ix->base);
		Em idx = ex(ix->index);
		if (idx.k != K::I) unsup("index of this type", ix->line, ix->col);
		if (kindOf(ix->sty) != K::I && kindOf(ix->sty) != K::F) unsup("indexing this type", ix->line, ix->col);
		return fromV("ys::vm_index(" + base.c + ", " + vOf(idx, ix->line, ix->col) + ", " + where + ")", ix->sty, ix->line, ix->col);
	}
	if (ix->index->type == ExprType::SLICE) { // x[a:b:c]
		auto *sl = static_cast<SliceExpr *>(ix->index);
		Em base = ex(ix->base);
		if (base.k != K::S && !isList(base.k) && base.k != K::G && base.k != K::LO && base.k != K::LX) unsup("slice of this type", ix->line, ix->col);
		std::string pre, args, plain; // plain: the bounds as native ints, while none of them can be a BigInt and there is no step
		Expr *parts[3] = {sl->start, sl->end, sl->step};
		bool ints = !sl->step;
		for (int i = 0; i < 3; i++) {
			std::string t = tmp();
			if (!parts[i]) {
				pre += "ys::IT " + t + " = ys::mk(0); ";
				args += "false, " + t + ", ";
				if (i < 2) plain += ", false, 0";
				continue;
			}
			Em v = ex(parts[i]);
			if (v.k != K::I) unsup("slice bound of this type", ix->line, ix->col);
			pre += "ys::IT " + t + " = " + asI(v) + "; ";
			args += "true, " + t + ", ";
			ints = ints && !v.big;
			if (i < 2) plain += ", true, " + v.c;
		}
		if (ints && !(parts[0] && parts[1] && (effectful(parts[0]) || effectful(parts[1])))) pre.clear(); // (the order of two arguments of a call is open)
		else ints = false;
		std::string b = tmp();
		std::string fn = base.k == K::S ? "ys::str_pslice" : "ys::list_pslice";
		// a variable, or a field / element reached from one, outlives this expression: read in place. Anything else, and a base that a bound replaces, is held in a copy
		std::function<bool(Expr *)> stays = [&](Expr *x) {
			if (x->type == ExprType::VAR) return true;
			if (x->type == ExprType::GET) return !x->res && stays(static_cast<GetExpr *>(x)->object);
			return x->type == ExprType::INDEX && !x->res && (base.k != K::S || kindOf(static_cast<IndexExpr *>(x)->base->sty) != K::S) && static_cast<IndexExpr *>(x)->index->type != ExprType::SLICE && static_cast<IndexExpr *>(x)->index->type != ExprType::RANGE && stays(static_cast<IndexExpr *>(x)->base);
		};
		bool inPlace = stays(ix->base);
		for (Expr *p : parts) if (p && laterWrites(ix->base, p) == 1) inPlace = false;
		if (ints) {
			const std::string cut = base.k == K::S ? "ys::str_cut(" : "ys::list_cut(";
			if (inPlace && base.c[0] != '\001' && !(parts[0] && effectful(parts[0])) && !(parts[1] && effectful(parts[1]))) return Em{cut + base.c + plain + ")", base.k, false, base.ty};
			return Em{"\001 " + std::string(inPlace ? "const auto &" : "auto ") + b + " = " + base.c + "; " + cut + b + plain + "); })", base.k, false, base.ty};
		}
		return Em{"\001 " + std::string(inPlace ? "const auto &" : "auto ") + b + " = " + base.c + "; " + pre + fn + "(" + b + ", " + args + where + "); })", base.k, false, base.ty};
	}
	if (ix->index->type == ExprType::RANGE) {
		auto *r = static_cast<RangeExpr *>(ix->index);
		Em base = ex(ix->base);
			if (base.k != K::S && !isList(base.k) && base.k != K::G && base.k != K::LO && base.k != K::LX) unsup("slice of this type", ix->line, ix->col);
		if (!r->startInclusive || !r->end) unsup("slice with an open bound", ix->line, ix->col);
		Em a = r->start ? ex(r->start) : Em{"0LL", K::I}, b = ex(r->end);
		if (a.k != K::I || b.k != K::I) unsup("slice bound", ix->line, ix->col);
		std::string st = "ys::mk(1)", hc = "false";
		if (r->step) {
			Em c = ex(r->step);
			if (c.k != K::I) unsup("slice step", ix->line, ix->col);
			st = asI(c);
			hc = "true";
		}
		std::string sa = tmp(), sb = tmp(), sc = tmp(), pre;
		if (raises(ix->base) && ((r->start && raises(r->start)) || raises(r->end) || (r->step && raises(r->step)))) { // the base first
			std::string t = tmp();
			pre = "auto &&" + t + " = " + base.c + "; ";
			base.c = t;
		}
		std::string code = "\001 " + pre + "ys::IT " + sa + " = " + asI(a) + "; ys::IT " + sb + " = " + asI(b) + "; ys::IT " + sc + " = " + st + "; ys::" + std::string(base.k == K::S ? "str_slice" : "list_slice") + "(" + base.c + ", " + sa + ", " + sb + ", " + (r->endInclusive ? "true" : "false") + ", " + sc + ", " + where + "); })";
		return Em{code, base.k, false, base.ty};
	}
	Em base = trVal(ix->base);
	if (base.k == K::TL) { // LT3: a literal index (the checker has checked it) of a tuple that holds lists
		Expr *ie = ix->index;
		if (ie->type != ExprType::NUMBER || static_cast<NumberExpr *>(ie)->isFloat || static_cast<NumberExpr *>(ie)->val < 0 || static_cast<NumberExpr *>(ie)->val >= (double)base.ty->args.size()) unsup("index of a tuple that holds lists that is not a literal in range", ix->line, ix->col);
		size_t at = (size_t)static_cast<NumberExpr *>(ie)->val;
		return fromV("ys::tl_at(" + base.c + ", " + std::to_string(at) + ", " + where + ")", base.ty->args[at], ix->line, ix->col);
	}
	if (base.k == K::VC) { // LT3
		noMixed(ix->base);
		Em idx = ex(ix->index);
		if (idx.k != K::I) unsup("vector index of this type", ix->line, ix->col);
		K ek = kindOf(ix->sty);
		if (ek != K::I && ek != K::F) unsup("vector element of this type", ix->line, ix->col);
		std::string i = idx.big ? "ys::vec_small(" + idx.c + ", " + where + ")" : idx.c, pre;
		if (orderSeen({ix->base, ix->index})) { const std::string t = tmp(); pre = "\001 const auto &" + t + " = " + base.c + "; "; base.c = t; }
		return Em{pre + "ys::vec_get" + (ek == K::I ? "i" : "f") + "(" + base.c + ", " + i + ", " + where + ")" + (pre.empty() ? "" : "; })"), ek, false, ix->sty};
	}
	if (base.k == K::T || base.k == K::TO || base.k == K::TR) { // a literal index only (the checker types the element from it)
		Expr *ie = ix->index;
		long long v = 0;
		bool neg = false;
		if (ie->type == ExprType::NUMBER && !static_cast<NumberExpr *>(ie)->isFloat) v = (long long)static_cast<NumberExpr *>(ie)->val;
		else if (ie->type == ExprType::BINARY && static_cast<BinExpr *>(ie)->unary && static_cast<BinExpr *>(ie)->right->type == ExprType::NUMBER && static_cast<BinExpr *>(ie)->op == TokenType::MINUS) {
			v = (long long)static_cast<NumberExpr *>(static_cast<BinExpr *>(ie)->right)->val;
			neg = true;
		} else unsup("tuple index that is not a literal", ix->line, ix->col);
		long long n = (long long)base.ty->args.size(), at = neg ? n - v : v;
		if (at < 0 || at >= n) unsup("tuple index out of range", ix->line, ix->col);
		TypeP et = base.ty->args[(size_t)at];
		if (base.k != K::T && kindOf(et) == K::O && !toIdxOk.count(ix)) {
			if (!constTags || base.k != K::TO) unsup("an object element of a tuple used other than to read a field or compare identity (the VM's tuple makes it const)", ix->line, ix->col);
			return Em{"ys::ctag(ys::tget<" + std::to_string(at) + ">(" + base.c + "))", kindOf(et), false, et}; // the VM's tuple makes the element const
		}
		return Em{"ys::tget<" + std::to_string(at) + ">(" + base.c + ")", kindOf(et), false, et};
	}
	Em idx;
	{ WCtx wsv = wctx; wctx.on = false; idx = ex(ix->index); wctx = std::move(wsv); }
	auto wcell = [&](const std::string &cell) { // D190: a cell that is part of a write target
		if (!constTags || !wctx.on) return cell;
		return wctx.index ? "ys::wci(" + cell + ", " + std::to_string(wctx.line) + ", " + std::to_string(wctx.col) + ")" : "ys::wcm(" + cell + ", " + quote(wctx.method) + ", " + std::to_string(wctx.line) + ", " + std::to_string(wctx.col) + ")";
	};
	if (base.k == K::M) { // a matrix (D191): `m[i]` is the row, a C++ reference to it (a read of the element of a row goes on through `[j]`)
		if (idx.k != K::I) unsup("index of this type", ix->line, ix->col);
		TypeP rt = base.ty->args[0];
		return Em{"ys::at(" + base.c + ", " + idx.c + ", " + where + ")", kindOf(rt), false, rt};
	}
	if (base.k == K::D) {
		TypeP vt = base.ty->args[1];
		if (keyUnion(base.ty->args[0]) && idx.k != K::U && !idx.big) { Sink uk{"ys::S_TYPED", "", ix->line, ix->col}; idx = Em{conv(idx, K::U, uk, ix->line, ix->col, base.ty->args[0]), K::U, false, base.ty->args[0]}; } // 8L: a key into a dict keyed by a union
		if (idx.k != kindOf(base.ty->args[0]) || (idx.big && !safeInt(ix->index))) unsup("dict key of this kind", ix->line, ix->col);
		if (effectful(ix->base) && effectful(ix->index) && (ix->base->type != ExprType::VAR || runsCode(ix->index))) // (a global read first, then an index that only raises: no order to see)
			 unsup("dict index with effects on both sides", ix->line, ix->col);
		Sink ksk{"ys::S_TYPED", "", ix->line, ix->col};
		if (objKey(base.ty->args[0])) { if (dictCell(vt) || bigT(vt)) unsup("dict keyed by objects with this value type", ix->line, ix->col); return Em{"ys::dat(" + base.c + ", " + cppKey(base.ty->args[0]) + "(" + conv(idx, idx.k, ksk, ix->line, ix->col, base.ty->args[0]) + "), " + where + ")", kindOf(vt), false, vt}; }
		if (dictCell(vt)) return Em{"(*" + wcell("ys::dat(" + base.c + ", " + conv(idx, idx.k, ksk, ix->line, ix->col, base.ty->args[0]) + ", " + where + ")") + ")", kindOf(vt), false, vt};
		if (bigT(vt)) return Em{"ys::num_I(ys::dat(" + base.c + ", " + conv(idx, idx.k, ksk, ix->line, ix->col, base.ty->args[0]) + ", " + where + "))", K::I, true, vt};
		return Em{"ys::dat(" + base.c + ", " + conv(idx, idx.k, ksk, ix->line, ix->col, base.ty->args[0]) + ", " + where + ")", kindOf(vt), false, vt};
	}
	if (idx.k == K::B) unsup("bool index", ix->line, ix->col);
	if (idx.k != K::I) unsup("index of this type", ix->line, ix->col);
	const bool bytesBase = base.k == K::RG && ix->base->sty && ix->base->sty->k == TK::Bytes; // the element of a bytes: plain C++ on the object's vector (ys::at, the VM's own errors)
	if (base.k != K::S) {
		if (ftOk(idx)) ixNote(*idx.ft, rng::MAXLEN); // (the statement decides whether the index counts as proven)
		else if (idx.k == K::I && !idx.big) { FT leaf; leaf.leaf = idx.c; ixNote(leaf, rng::MAXLEN); }
		idx = ixNative(idx);
	}
	if (bytesBase && idx.big) return fromV("ys::vm_index(" + base.c + ", " + vOf(idx, ix->line, ix->col) + ", " + where + ")", ix->sty, ix->line, ix->col);
	std::string iv = idx.c;
	// `q[i][p[j]]`: the VM checks q[i] before it reads p[j]; the arguments of a C++ call have no order, so an index that only reads is handed over unevaluated
	const bool inTurn = !verFast.count(ix) && orderSeen({ix->base, ix->index}), late = inTurn && quiet(ix->index) && (base.k != K::S || !verFlags.count(ix));
	if ((inTurn && !late) || (runsCode(ix->base) && (runsCode(ix->index) || laterWrites(ix->index, ix->base))) || (runsCode(ix->index) && laterWrites(ix->base, ix->index) == 1)) { // C++ leaves the order of two arguments open, a braced list does not
		if (base.k == K::S) {
			std::string t = tmp(), i = tmp();
			return Em{"\001 auto " + t + " = " + base.c + "; ys::IT " + i + " = " + asI(idx) + "; ys::str_at1(" + t + ", " + i + ", " + where + "); })", K::S};
		}
		if (bytesBase) {
			if (laterWrites(ix->base, ix->index) == 1) unsup("an index whose evaluation replaces the bytes", ix->line, ix->col);
			const std::string b = tmp(), i = tmp();
			return Em{"\001 auto &&" + b + " = " + base.c + "; auto " + i + " = " + iv + "; ys::at(" + b + ", " + i + ", " + where + "); })", K::FX, false, ix->sty};
		}
		if (base.k == K::G || base.k == K::LO || base.k == K::LX || isList(base.k)) {
			if (laterWrites(ix->base, ix->index) == 1) unsup("an index whose evaluation replaces the list", ix->line, ix->col);
			std::string at = "ys::AtSeq{" + base.c + ", " + iv + "}.at(" + where + ")";
			if (base.k == K::LO) return Em{at, K::O, false, base.ty->args[0]};
			if (base.k == K::LX) { if (idx.big) unsup("list index that can be a BigInt", ix->line, ix->col); return Em{"((" + cppT(base.ty->args[0]) + ")(" + at + "))", K::FX, false, base.ty->args[0]}; }
			if (base.k != K::G) return Em{(base.k == K::LB ? "(bool)" : "") + at, elemOf(base.k)};
			TypeP et = base.ty->args[0];
			if (plainBase(ix->base)) return Em{at, K::S, false, et};
			if (bigT(et)) return Em{"ys::num_I(ys::cp(" + at + "))", K::I, true, et};
			if (kindOf(et) == K::T || kindOf(et) == K::NM || kindOf(et) == K::U) return Em{"ys::cp(" + at + ")", kindOf(et), false, et};
			return Em{"ys::dr(" + wcell(at) + ")", kindOf(et), false, et};
		}
	}
	if (late) iv = "ys::later([&] { return " + iv + "; })";
	if (bytesBase) return Em{atR(base.c, iv, where, ix, idx.big), K::FX, false, ix->sty};
	if (base.k == K::G) {
		TypeP et = base.ty->args[0];
		if (plainBase(ix->base)) return Em{"ys::at(" + base.c + ", " + iv + ", " + where + ")", K::S, false, et};
		if (bigT(et)) return Em{"ys::num_I(ys::cp(ys::at(" + base.c + ", " + iv + ", " + where + ")))", K::I, true, et};
		if (kindOf(et) == K::T || kindOf(et) == K::NM || kindOf(et) == K::U) return Em{"ys::cp(ys::at(" + base.c + ", " + iv + ", " + where + "))", kindOf(et), false, et}; // an immutable element is read as a value: the cell may go before the value is used
		{ auto vr = verRow.find(ix); if (vr != verRow.end() && !(constTags && wctx.on)) return Em{vr->second, kindOf(et), false, et}; } // D226: the row was fetched in front of the loop (not as a write target: wci / wcm check its const view)
		return Em{"ys::dr(" + wcell(atR(base.c, iv, where, ix, idx.big)) + ")", kindOf(et), false, et};
	}
	if (base.k == K::LO) return Em{"ys::at(" + base.c + ", " + iv + ", " + where + ")", K::O, false, base.ty->args[0]};
	if (base.k == K::LX) { if (idx.big) unsup("list index that can be a BigInt", ix->line, ix->col); return Em{"((" + cppT(base.ty->args[0]) + ")(" + atR(base.c, iv, where, ix, idx.big) + "))", K::FX, false, base.ty->args[0]}; }
	if (base.k == K::S) {
		auto vf = verFlags.find(ix); // a counted loop proved the text long enough once, in front of the loop
		return Em{"ys::str_at1(" + (proofsOn && !idx.big && vf != verFlags.end() ? "ys::Fit{" + vf->second + "}, " : std::string()) + base.c + ", " + (late ? "ys::later([&] { return " + asI(idx) + "; })" : asI(idx)) + ", " + where + ")", K::S};
	}
	if (!isList(base.k)) unsup("indexing this type", ix->line, ix->col);
	if (const std::string &t = tableOf(base, ix->base); !t.empty()) base.c = t;
	std::string v = atR(base.c, iv, where, ix, idx.big);
	K ek = elemOf(base.k);
	Em r{ek == K::B ? "(bool)" + v : v, ek};
	return r;
}

Em Emitter::binExpr(BinExpr *b) {
	if (b->op == TokenType::COLON && b->argForm == '%') // `%name = value` that stays named: an option of a library function
		return Em{"ys::named_arg(" + quote(static_cast<StringExpr *>(b->left)->val) + ", " + vOf(libLit(b->right), b->line, b->col) + ")", K::RG};
	if (b->res && b->res->kind == Resolved::BuiltinMethod) { // an operator of a library object: `v + w` is `v.__plus__(w)`
		MethodCallExpr *&call = libOps[b];
		if (!call) {
			const bool one = !b->left || b->unary;
			call = new MethodCallExpr(one ? b->right : b->left, b->res->name, one ? std::vector<Expr *>{} : std::vector<Expr *>{b->right});
			call->line = b->line, call->col = b->col, call->sty = b->sty, call->res = b->res;
		}
		return ex(call);
	}
	{ Em nb; if (nativeBinEmit(b, nb)) return nb; } // D187
	{ Em nb; if (libHeldIn(b, nb)) return nb; }
	if (b->sty && isStackArray(b->sty) && b->op == TokenType::STAR && b->left && b->left->type == ExprType::LIST) return stackRep(b); // `[v] * N` (D187)
	// S23: an operand written `@a` is the value of a (scalar variable): `@a + 1`, `-@a`, `@a === 1`
	for (Expr **opd : {&b->left, &b->right})
		if (*opd && (*opd)->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(*opd)->mode == CopyMode::REF) {
			Expr *in = static_cast<OwnershipExpr *>(*opd)->expr;
			K ik = in->sty ? kindOf(in->sty) : K::X;
			if (in->type == ExprType::VAR && (ik == K::I || ik == K::F || ik == K::B) && !bigT(in->sty)) *opd = in;
		}
	if ((!b->left || b->unary) && b->res && b->res->kind == Resolved::Magic) {
		auto it = fns.find(b->res->decl);
		if (it == fns.end() || !it->second.cls || !classOfType(b->right->sty)) unsup("operator method outside the file", b->line, b->col);
		return bindCall(it->second, {}, b->line, b->col, objRef(b->right), it->second.cpp, it->second.ret);
	}
	if ((!b->left || b->unary) && b->op == TokenType::MINUS && b->res && b->res->kind == Resolved::MagicReverse) { // N1 (D196): no __negative__: the VM runs `0 - x`, that is __r_minus__(0)
		auto it = fns.find(b->res->decl);
		if (it == fns.end() || !it->second.cls || !classOfType(b->right->sty)) unsup("operator method outside the file", b->line, b->col);
		NumberExpr zero(0, false, "0");
		zero.sty = tInt(); zero.line = b->line; zero.col = b->col;
		return bindCall(it->second, {&zero}, b->line, b->col, objRef(b->right), it->second.cpp, it->second.ret);
	}
	if (b->left && !b->unary && b->res && (b->res->kind == Resolved::Magic || b->res->kind == Resolved::MagicReverse)) {
		auto it = fns.find(b->res->decl);
		bool useLacks = false, lacksIn = false;
		if (it == fns.end() && !b->res->decl && (b->op == TokenType::IS_IN || b->op == TokenType::IS_NOT_IN) && classOfType(b->right->sty)) {
			FnInfo *h = dunderOn(b->right->sty, "__has__");
			if (h) it = fns.find(h->f);
			if (b->op == TokenType::IS_NOT_IN) { // `x is not in obj` calls __lacks__ when the class has one (probed: it is not `!__has__`)
				FnInfo *lk = dunderOn(b->right->sty, "__lacks__");
				if (lk) { it = fns.find(lk->f); useLacks = true; }
			} else if (!h) { // `x is in obj` of a class with only __lacks__ is `!__lacks__(x)`
				FnInfo *lk = dunderOn(b->right->sty, "__lacks__");
				if (lk) { it = fns.find(lk->f); lacksIn = true; }
			}
		}
		if (it == fns.end() && !b->res->decl && (b->op == TokenType::IS_IN || b->op == TokenType::IS_NOT_IN) && classOfType(b->right->sty) && b->right->sty->k == TK::Class) { // no __has__ / __lacks__: nothing is in it
			Em l = ex(b->left), r = ex(b->right);
			return Em{"((void)(" + l.c + "), (void)(" + r.c + "), " + (b->op == TokenType::IS_IN ? "false" : "true") + ")", K::B};
		}
		if (it == fns.end() || !it->second.cls) unsup("operator method outside the file", b->line, b->col);
		const std::string &mn = b->res->name;
		bool direct = true;
		switch (b->op) {
		case TokenType::LT: direct = mn == "__less__"; break;
		case TokenType::GT: direct = mn == "__greater__"; break;
		case TokenType::LTE: direct = mn == "__less_eq__"; break;
		case TokenType::GTE: direct = mn == "__greater_eq__"; break;
		default: break;
		}
		// LT7: a class with only __less__: `a > b` is `b < a`, `a <= b` is `!(b < a)`, `a >= b` is `!(a < b)` (probed)
		const bool derived = !direct && ((mn == "__less__" && (b->op == TokenType::GT || b->op == TokenType::LTE || b->op == TokenType::GTE)) || (mn == "__greater__" && b->op == TokenType::LT)); // with only __greater__ `a < b` is `b > a`; `<=` and `>=` are a TypeError (not derived)
		if (!direct && !derived) unsup("comparison derived from another method (" + mn + ")", b->line, b->col);
		bool neg = false;
		if (b->op == TokenType::IS_NOT_IN && !useLacks) neg = true;
		if (lacksIn) neg = true;
		if (derived && (b->op == TokenType::LTE || b->op == TokenType::GTE)) neg = true;
		if (derived ? b->op != TokenType::GTE : (b->res->kind == Resolved::MagicReverse || mn.compare(0, 4, "__r_") == 0 || b->op == TokenType::IS_IN || b->op == TokenType::IS_NOT_IN)) {
			// the receiver is the right operand; the left one is evaluated first in the VM
			if (effectful(b->left) && effectful(b->right)) unsup("operator method on the right operand with effects on both sides", b->line, b->col);
			if (!classOfType(b->right->sty)) unsup("operator receiver", b->line, b->col);
			Em r = bindCall(it->second, {b->left}, b->line, b->col, objRef(b->right), it->second.cpp, it->second.ret);
			if ((b->op == TokenType::IS_IN || b->op == TokenType::IS_NOT_IN) && r.k != K::B) r = Em{truthy(r), K::B}; // the answer of __has__ / __lacks__ is read as a truth value
			if (neg) { r.c = "(!" + r.c + ")"; }
			return r;
		}
		if (!classOfType(b->left->sty)) unsup("operator receiver", b->line, b->col);
		{ Em r = bindCall(it->second, {b->right}, b->line, b->col, objRef(b->left), it->second.cpp, it->second.ret);
		  if (neg) r.c = "(!" + r.c + ")";
		  return r; }
	}
	if (b->left && !b->unary && (b->op == TokenType::EQ || b->op == TokenType::NEQ || b->op == TokenType::STRICT_EQ || b->op == TokenType::STRICT_NEQ) &&
		((b->left->sty && (classOfType(b->left->sty) || b->left->sty->k == TK::Class)) || (b->right->sty && (classOfType(b->right->sty) || b->right->sty->k == TK::Class)))) {
		// the VM tries the left operand's method of that name, then the right operand's, then the default comparison (probed in docs/strict-mode-log-s5.md)
		const char *nm = b->op == TokenType::EQ ? "__equals__" : b->op == TokenType::NEQ ? "__differs__" : b->op == TokenType::STRICT_EQ ? "__identical__" : "__distinct__";
		bool anyDefines = false;
		for (auto &kv : classes) for (FuncStmt *f : kv.second.methods) if (f->name == nm) anyDefines = true;
		if (anyDefines) {
			auto ok = [&](Expr *x) { return x->sty && x->sty->k == TK::Class && classOfType(x->sty); }; // a plain class type (never None)
			auto fits = [&](Expr *arg, FnInfo *fi) {
				if (!arg->sty || !classOfType(arg->sty) || arg->sty->k != TK::Class || fi->f->params.size() != 1) return false;
				const SType *pc = classOfType(fi->f->params[0].sty);
				return pc && isAncestor(&classes[pc->name], &classes[arg->sty->name]);
			};
			FnInfo *lm = ok(b->left) ? dunderOn(b->left->sty, nm) : nullptr;
			if (!lm && b->left->sty && classOfType(b->left->sty) && !ok(b->left)) unsup("operator method on a value that may be None", b->line, b->col);
			if (lm) {
				if (!fits(b->right, lm)) unsup("operand of " + std::string(nm) + " of another class", b->line, b->col);
				return bindCall(*lm, {b->right}, b->line, b->col, objRef(b->left), lm->cpp, lm->ret);
			}
			FnInfo *rm = ok(b->right) ? dunderOn(b->right->sty, nm) : nullptr;
			if (!rm && b->right->sty && classOfType(b->right->sty) && !ok(b->right)) unsup("operator method on a value that may be None", b->line, b->col);
			if (rm) {
				if (effectful(b->left) && effectful(b->right)) unsup("operator method on the right operand with effects on both sides", b->line, b->col);
				if (!fits(b->left, rm)) unsup("operand of " + std::string(nm) + " of another class", b->line, b->col);
				return bindCall(*rm, {b->left}, b->line, b->col, objRef(b->right), rm->cpp, rm->ret);
			}
		}
	}
	if (b->left && !b->unary && ((b->left->sty && kindOf(b->left->sty) == K::TL) || (b->right->sty && kindOf(b->right->sty) == K::TL))) return tlBinary(b);
	if (b->left && !b->unary && ((b->left->sty && b->left->sty->k == TK::Vector) || (b->right->sty && b->right->sty->k == TK::Vector) || b->left->type == ExprType::VECTOR || b->right->type == ExprType::VECTOR)) return vecBinary(b);
	if (!b->left) { // unary ! and !!
		Em v = ex(b->right);
		if (b->op == TokenType::NOT) return Em{"(!" + truthy(v) + ")", K::B};
		if (b->op == TokenType::BITWISE_NOT) {
			if (v.k == K::FX && !fwIsFloat(fxK(v.ty))) return Em{"ys::fx::bnot<" + cppT(v.ty) + ">(" + v.c + ")", K::FX, false, v.ty};
			if (v.k != K::I && v.k != K::B) unsup("!! on this type", b->line, b->col);
			if (v.k == K::I && !v.big) return Em{"(~(" + v.c + "))", K::I};
			return Em{"ys::bit_not(" + asIntLike(v) + ")", K::I, true};
		}
		unsup("unary operator", b->line, b->col);
	}
		if (b->op == TokenType::COLON) unsup("named argument outside a call", b->line, b->col);
		if ((b->op == TokenType::STRICT_EQ || b->op == TokenType::STRICT_NEQ) && (b->left->type == ExprType::CALL || b->right->type == ExprType::CALL)) {
			StrictTest st;
			if (strictTestParse(b, st) && st.src->sty && (tagKind(kindOf(st.src->sty)) || st.src->sty->k == TK::Json || fileUnionT(st.src->sty) || isFxUnion(st.src->sty) || isWideUnion(st.src->sty) || fxOrNone(st.src->sty))) return tagTest(st, b->line, b->col);
		}
		if (b->op == TokenType::STRICT_EQ || b->op == TokenType::STRICT_NEQ) { // `v === None` on json
			StrictTest st;
			if (strictTestParse(b, st) && st.src && st.src->sty && st.src->sty->k == TK::Json) return tagTest(st, b->line, b->col);
		}
		if (b->op == TokenType::IS || b->op == TokenType::IS_NOT) {
			bool neg = b->op == TokenType::IS_NOT;
			Expr *r = b->right;
			if (r->type == ExprType::VAR && static_cast<VarExpr *>(r)->isSpec) return elemTest(b); // generics 6: `x is list[int]`
			if (r->type == ExprType::VAR && b->left->sty && bigT(b->left->sty) && (static_cast<VarExpr *>(r)->name == "int" || static_cast<VarExpr *>(r)->name == "bigint")) { // a value that may be a BigInt: always an `int`, and a `bigint` when it is one at run time (the VM)
				Em v = ex(b->left);
				if (StrictTest st; v.k == K::U && strictTestParse(b, st)) return tagTest(st, b->line, b->col); // `int | bigint | None` after a test for None: the variable still holds all three
				if (v.k != K::I && v.k != K::NM) unsup("`is` on this type", b->line, b->col);
				const bool any = static_cast<VarExpr *>(r)->name == "int";
				const std::string big = v.k == K::NM ? "ys::is_big(ys::num_I(" + v.c + "))" : v.big ? "ys::is_big(" + v.c + ")" : "((void)(" + v.c + "), false)";
				return Em{any ? std::string("((void)") + big + (neg ? ", false)" : ", true)") : std::string(neg ? "(!" : "(") + big + ")", K::B};
			}
			if (r->type == ExprType::VAR && enumDecls.count(static_cast<VarExpr *>(r)->name) && r->sty && r->sty->k == TK::ClassObj && b->left->sty && b->left->sty->k != TK::ClassObj) // no value is an instance of an enum: its members are ints or strings
				return Em{"((void)(" + ex(b->left).c + "), " + (neg ? "true" : "false") + ")", K::B};
			{ StrictTest st; if (strictTestParse(b, st) && st.src->sty && (tagKind(kindOf(st.src->sty)) || st.src->sty->k == TK::Json || fileUnionT(st.src->sty) || isFxUnion(st.src->sty) || isWideUnion(st.src->sty) || fxOrNone(st.src->sty))) return tagTest(st, b->line, b->col); }
			if (TypeP lt = b->left->sty; lt && fileUnionT(lt) && r->sty && r->sty->k == TK::ClassObj) { // `p is Raylib.Image` of an `Image | None`: the one library object among the members
				int objs = 0;
				bool same = false;
				for (TypeP a : lt->args) if (libValT(a) || libClassType(a)) { objs++; same = same || a->name == r->sty->name; }
				if (objs == 1 && same) return tagTest(StrictTest{b->left, neg, [n = r->sty->name](TypeP a) { return a->k == TK::Class && a->name == n; }}, b->line, b->col);
			}
			if (r->type == ExprType::VAR && gUserClasses.count(static_cast<VarExpr *>(r)->name) && b->left->sty && (isClassUnion(b->left->sty) || isGenUnion(b->left->sty) || [&] { VarInfo *lv = b->left->type == ExprType::VAR ? find(static_cast<VarExpr *>(b->left)->name) : nullptr; return lv && lv->k == K::U && b->left->sty->k == TK::Union; }())) { // (also a union narrowed to `A | None` that the variable still holds as its variant)
				std::string cn = static_cast<VarExpr *>(r)->name;
				bool exact = false, related = false;
				for (auto *m : b->left->sty->args) if (m->k == TK::Class) { if (m->name == cn) exact = true; else if (classRelated(m->name, cn)) related = true; }
				if (related) {
					// the member of the union holds an object of a class that may be the named one (a subclass of the member) or is it for sure (the member is a subclass of the named class)
					auto below = [&](const std::string &d, const std::string &a) { auto ci = classes.find(d); if (ci == classes.end()) return false; for (const CInfo *x : ci->second.mro) if (x->name == a) return true; return false; }; // d descends from a
					if (b->left->sty->k != TK::Union || kindOf(b->left->sty) != K::U || (effectful(b->left) && !plainUnionIdx(b->left))) unsup("`is` against a class related to a member of the union", b->line, b->col);
					Em L = ex(b->left);
					std::string orr;
					for (auto *m : b->left->sty->args) {
						if (m->k != TK::Class) continue;
						const std::string alt = "std::holds_alternative<" + altCpp(m) + ">(" + L.c + ")";
						if (m->name == cn || below(m->name, cn)) orr += (orr.empty() ? "" : " || ") + alt;
						else if (below(cn, m->name)) orr += (orr.empty() ? "" : " || ") + std::string("(") + alt + " && ys::obj_is<" + CN(cn) + ">(std::get<" + altCpp(m) + ">(" + L.c + ")))";
					}
					return Em{std::string("(") + (neg ? "!(" : "(") + (orr.empty() ? "false" : orr) + "))", K::B};
				}
				StrictTest st;
				st.src = b->left;
				st.neg = neg;
				st.pick = [cn](TypeP a) { return a->k == TK::Class && a->name == cn; };
				(void)exact;
				return tagTest(st, b->line, b->col);
			}
			if (r->type == ExprType::VAR && ylang_tt::isTypeName(static_cast<VarExpr *>(r)->name)) {
				// S25: a value of a known, exact static type is of the named type or it is not (probed: `int` is not `bool`, `int` is not `bigint`, a class is none of them)
				const std::string &tn = static_cast<VarExpr *>(r)->name;
				const SType *lt = b->left->sty;
				if (lt && lt->k == TK::Fixed && fwFromName(tn) != FW_NONE) { // a fixed-width value is exactly its kind (the expression is still evaluated: it can raise)
					Em fv = ex(b->left);
					bool is = fwFromName(tn) == fxK(lt);
					return Em{"((void)(" + fv.c + "), " + ((is != neg) ? "true" : "false") + ")", K::B};
				}
				VarInfo *lv = b->left->type == ExprType::VAR ? find(static_cast<VarExpr *>(b->left)->name) : nullptr;
				bool lit = b->left->type == ExprType::NUMBER || b->left->type == ExprType::STRING || b->left->type == ExprType::LIST;
				bool exactInt = lt && (lt->k == TK::Int || lt->k == TK::BigInt) && !(lit && b->left->type == ExprType::NUMBER && static_cast<NumberExpr *>(b->left)->isFloat) && (lit || (lv && lv->locked));
				bool plain = lt && (lt->k == TK::Float || lt->k == TK::Fixed || lt->k == TK::Bool || lt->k == TK::Str || lt->k == TK::List || lt->k == TK::Set || lt->k == TK::Dict || lt->k == TK::Tuple || lt->k == TK::Class || lt->k == TK::None) && (lit || lv);
				bool known = lt && (exactInt || plain) && (fwFromName(tn) != FW_NONE || tn == "int" || tn == "float" || tn == "str" || tn == "string" || tn == "bool" || tn == "bigint" || tn == "list" || tn == "dict" || tn == "set" || tn == "tuple");
				if (!known || effectful(b->left)) unsup("`is " + tn + "` on this type", b->line, b->col);
				bool is = (lt->k == TK::Fixed && fwFromName(tn) == fxK(lt)) || (lt->k == TK::Int && tn == "int") || (lt->k == TK::BigInt && tn == "bigint") || (lt->k == TK::Float && tn == "float") || (lt->k == TK::Bool && tn == "bool") || (lt->k == TK::Str && (tn == "str" || tn == "string")) ||
					(lt->k == TK::List && tn == "list") || (lt->k == TK::Set && tn == "set") || (lt->k == TK::Dict && tn == "dict") || (lt->k == TK::Tuple && tn == "tuple");
				return Em{(is != neg) ? "true" : "false", K::B};
			}
			Em L = ex(b->left);
			{ // LT8A: a class is another class only by identity; an instance is a `kind` by its class or an ancestor
				bool rCls = r->sty && r->sty->k == TK::ClassObj && kindOf(r->sty) == K::CL;
				bool rName = r->type == ExprType::VAR && !find(static_cast<VarExpr *>(r)->name) && gUserClasses.count(static_cast<VarExpr *>(r)->name);
				if (rCls && L.k == K::CL) { Em R = ex(r); return Em{std::string("((") + L.c + (neg ? ") != (" : ") == (") + R.c + "))", K::B}; }
				if (rCls && !rName && L.k == K::O) { Em R = ex(r); return Em{std::string(neg ? "(!" : "(") + "ys::cls_is(" + R.c + ", " + L.c + "))", K::B}; }
				if (L.k == K::CL) unsup("`is` of a class against this operand", b->line, b->col);
			}
			if (L.k == K::ER && r->type == ExprType::VAR && r->sty && r->sty->k == TK::ClassObj && (findErrorType(static_cast<VarExpr *>(r)->name) || classes.count(static_cast<VarExpr *>(r)->name))) // S25: a caught error against an error class
				return Em{std::string(neg ? "(!" : "(") + L.c + ".is(" + quote(static_cast<VarExpr *>(r)->name) + "))", K::B};
			if (L.k == K::P && r->type == ExprType::VAR && static_cast<VarExpr *>(r)->name == "None" && r->sty && r->sty->k == TK::None)
				return Em{std::string(neg ? "(" : "(!") + "(" + L.c + ").has_value())", K::B};
			if (L.k == K::O && r->sty && r->sty->k != TK::ClassObj && !(r->type == ExprType::VAR && static_cast<VarExpr *>(r)->name == "None")) { // S25: identity of two objects
				if (effectful(b->left) && effectful(b->right)) unsup("`is` of two objects with effects on both sides", b->line, b->col);
				Em R = ex(r);
				if (R.k == K::O) return Em{std::string(neg ? "(!" : "(") + "ys::same_obj(" + L.c + ", " + R.c + "))", K::B};
				unsup("`is` against this operand", b->line, b->col);
			}
			if (L.k != K::O && r->type == ExprType::VAR && gUserClasses.count(static_cast<VarExpr *>(r)->name) && r->sty && r->sty->k == TK::ClassObj &&
				(L.k == K::I || L.k == K::F || L.k == K::B || L.k == K::S || L.k == K::NL || L.k == K::LI || L.k == K::LF || L.k == K::LB || L.k == K::G || L.k == K::LO || L.k == K::D || L.k == K::SE || L.k == K::T || L.k == K::NM) && !L.big && !(b->left->sty && b->left->sty->k == TK::Class))
				return Em{std::string("((void)(") + L.c + "), " + (neg ? "true" : "false") + ")", K::B}; // LT1: a value that is no object is never an instance of a class
			if (L.k != K::O && b->left->sty && r->sty) { // the VM's `is`: the same type and, for a heap value, the same object; for a scalar the same value (probed: `1 is 1.0` false, `true is 1` false)
				auto scal = [](TK k) { return k == TK::Int || k == TK::Float || k == TK::Bool || k == TK::Str || k == TK::None; };
				TK lk = b->left->sty->k, rk = r->sty->k;
				auto listVar = [&](Expr *x) { VarInfo *v = x->type == ExprType::VAR ? find(static_cast<VarExpr *>(x)->name) : nullptr; return v && !v->dyn && !v->eref && (v->k == K::LI || v->k == K::LF || v->k == K::LB || v->k == K::G || v->k == K::LO) && x->sty && x->sty->k == TK::List; };
				auto listField = [&](Expr *x) { return x->type == ExprType::GET && x->sty && x->sty->k == TK::List && kindOf(x->sty) == K::LO && isPlace(x); }; // 8H: a list-of-objects field of an object (one C++ vector in the object)
				if ((listVar(b->left) || listField(b->left)) && (listVar(r) || listField(r)) && L.k == kindOf(r->sty) && (L.k != K::LO || cppT(b->left->sty) == cppT(r->sty))) { // a list is one C++ object: a `@` alias is a C++ reference to it, a copy (`let b = a`, `$a`) is another vector
					Em R = ex(r);
					return Em{std::string(neg ? "(!" : "(") + "ys::same_addr(" + L.c + ", " + R.c + "))", K::B};
				}
				if (lk == TK::List && rk == TK::List && (b->left->type == ExprType::LIST || r->type == ExprType::LIST) && (listVar(b->left) || b->left->type == ExprType::LIST) && (listVar(r) || r->type == ExprType::LIST)) { // a list literal is a new object: never identical to anything
					Em R = ex(r);
					return Em{"((void)(" + L.c + "), (void)(" + R.c + "), " + (neg ? "true" : "false") + ")", K::B};
				}
				if (scal(lk) && scal(rk) && !L.big) {
					Em R = ex(r);
					if (R.big) unsup("`is` on this type", b->line, b->col);
					if (lk != rk) return Em{"((void)(" + L.c + "), (void)(" + R.c + "), " + (neg ? "true" : "false") + ")", K::B};
					if (lk == TK::None) return Em{"((void)(" + L.c + "), (void)(" + R.c + "), " + (neg ? "false" : "true") + ")", K::B};
					return Em{std::string("((") + L.c + (neg ? ") != (" : ") == (") + R.c + "))", K::B};
				}
			}
			if (L.k == K::RG && libClassType(b->left->sty) && r->type == ExprType::VAR && static_cast<VarExpr *>(r)->name == "None") return Em{"((void)(" + L.c + "), " + (neg ? "true" : "false") + ")", K::B}; // an optional narrowed to its library object
			if (L.k != K::O) unsup("`is` on this type", b->line, b->col);
			if (r->type == ExprType::VAR && static_cast<VarExpr *>(r)->name == "None" && r->sty && r->sty->k == TK::None)
				return Em{"((" + L.c + ")" + (neg ? " != " : " == ") + "nullptr)", K::B};
			if (r->type == ExprType::VAR && gUserClasses.count(static_cast<VarExpr *>(r)->name) && r->sty && r->sty->k == TK::ClassObj)
				return Em{std::string(neg ? "(!" : "(") + "ys::is_a<" + CN(static_cast<VarExpr *>(r)->name) + ">(" + L.c + "))", K::B};
			unsup("`is` against this operand", b->line, b->col);
		}
	if (b->unary && b->op == TokenType::MINUS && b->sty && kindOf(b->sty) == K::FX && b->right->type == ExprType::NUMBER && !static_cast<NumberExpr *>(b->right)->fw) { // `-300` for an int16: the sign belongs to the literal
		auto *n = static_cast<NumberExpr *>(b->right);
		uint8_t fk = fxK(b->sty);
		if (fwIsFloat(fk)) return Em{"((" + fxCpp(fk) + ")(-(" + floatLit(n->isFloat ? n->val : (double)strtoll(n->raw.c_str(), nullptr, 0)) + ")))", K::FX, false, b->sty};
		NumberExpr tmpn(*n);
		tmpn.raw = "-" + n->raw;
		return Em{fxLit(&tmpn, b->sty), K::FX, false, b->sty};
	}
	if (b->sty && kindOf(b->sty) == K::FX && b->right->type == ExprType::NUMBER && !static_cast<NumberExpr *>(b->right)->fw && !b->unary && b->left && b->left->type == ExprType::NUMBER) unsup("an operator between two plain literals of a fixed-width type", b->line, b->col);
	{
		Value folded;
		if (!(b->sty && kindOf(b->sty) == K::FX) && foldConst(b, folded) && (folded.type == ValueType::FLOAT || folded.type == ValueType::INT)) {
			if (folded.type == ValueType::INT) return Em{intLit(folded.iVal), K::I};
			return Em{floatLit(folded.fVal), K::F};
		}
	}
	if (b->unary && b->op == TokenType::MINUS) {
		Em v = ex(b->right);
		if (v.k == K::VC && vecPure(b->right) && kindOf(b->sty) == K::VC && v.ty && vecChar(v.ty) == vecChar(b->sty)) { // `-v`: the VM negates every element, as `v * -1` does
			noMixed(b->right);
			return Em{"ys::Vec(ys::vec_vcall(" + std::to_string((int)TokenType::STAR) + ", (" + v.c + ").v, ys::V::of(-1LL), " + loc(b) + "))", K::VC, false, b->sty};
		}
		if (v.k == K::FX) {
			uint8_t fk = fxK(v.ty);
			if (!fwIsSigned(fk) && !fwIsFloat(fk)) unsup("unary minus on an unsigned number", b->line, b->col);
			return Em{"ys::fx::neg<" + cppT(v.ty) + ">(" + v.c + ", " + std::to_string(b->line) + ", " + std::to_string(b->col) + ")", K::FX, false, v.ty};
		}
		if (v.k == K::NM) {
			Em r{"ys::nneg(" + v.c + ")", K::NM, false, b->sty};
			if (kindOf(b->sty) == K::F) return Em{"ys::num_f(" + r.c + ")", K::F};
			if (kindOf(b->sty) == K::I) return Em{"ys::num_I(" + r.c + ")", K::I, true};
			return r;
		}
		if (gIntOverflow && v.k == K::I && !v.big && b->sty && b->sty->k == TK::Int) return Em{std::string(gIntOverflow == 1 ? "ys::rneg(" : "ys::wneg(") + v.c + (gIntOverflow == 1 ? ", " + std::to_string(b->line) + ", " + std::to_string(b->col) : std::string()) + ")", K::I};
		if (v.k == K::I || v.k == K::B) return Em{"ys::neg(" + asIntLike(v) + ")", K::I, true};
		if (v.k == K::F) return Em{"ys::fneg(" + v.c + ")", K::F};
		if (v.k == K::U && b->right->sty && b->right->sty->k == TK::Union && b->sty && kindOf(b->sty) != K::RG) { // `-x` of `int | bigint | float`: x times -1 in the VM's own arithmetic (-0.0 stays -0.0, a BigInt stays exact)
			for (TypeP a : b->right->sty->args) if (!(a->k == TK::Int || a->k == TK::BigInt || a->k == TK::Float)) unsup("unary minus on this type", b->line, b->col);
			return fromV("ys::binop((int)" + std::to_string((int)TokenType::STAR) + ", ys::vof(" + v.c + "), ys::V::of(-1LL), " + loc(b) + ")", b->sty, b->line, b->col);
		}
		unsup("unary minus on this type", b->line, b->col);
	}
	if (b->op == TokenType::AND || b->op == TokenType::OR) {
		K rk = kindOf(b->sty);
		if (rk != K::B && !b->bar && (isList(rk) || rk == K::G || rk == K::S) && cellShape(b, false)) return Em{"(*" + handle(b, b->sty) + ")", rk, false, b->sty}; // generics v5.1: a copy of the operand taken (a `let` or an argument copies it as on the VM)
		if (rk != K::B) {
			// `x and y` is y when x is truthy, else x; `x or y` the other way round (probed): the result is one of the operands, not a bool
			auto scalar = [](K k) { return k == K::I || k == K::F || k == K::B || k == K::S || k == K::O; };
			Em l = ex(b->left), r = ex(b->right);
			auto coll = [](K k) { return isList(k) || k == K::G || k == K::D || k == K::SE; };
			if (rk == K::U && (coll(l.k) || coll(r.k)) && !(b == printArg || andOrCopy.count(b))) unsup("`and`/`or` that yields a collection, used where the VM shares the operand (only `let`, `return` and `println` copy it)", b->line, b->col);
			if (rk == K::U) {
				if (l.big || r.big || !(scalar(l.k) || l.k == K::U || coll(l.k)) || !(scalar(r.k) || r.k == K::U || coll(r.k)) || ((l.k == K::O || r.k == K::O) && !isClassUnion(b->sty))) unsup("`and`/`or` that yields an operand of this type", b->line, b->col);
				Sink sk{"ys::S_TYPED", "", b->line, b->col};
				std::string t = tmp();
				Em lt{t, K::U, false, b->sty};
				bool isAnd = b->op == TokenType::AND;
				std::string rc = conv(r, K::U, sk, b->line, b->col, b->sty);
				return Em{"\001 " + cppT(b->sty) + " " + t + " = " + conv(l, K::U, sk, b->line, b->col, b->sty) + "; " + truthy(lt) + " ? " + (isAnd ? rc : t) + " : " + (isAnd ? t : rc) + "; })", K::U, false, b->sty};
			}
			if (rk == K::P && l.k == K::B && r.k == K::N && cppT(b->sty) == "std::optional<bool>") { // 8L: `cond & exit(n)` / `cond & println(..)`: the right side yields None
				std::string t = tmp();
				bool isAnd = b->op == TokenType::AND;
				return Em{"\001 bool " + t + " = " + l.c + "; " + t + (isAnd ? " ? (void)(" + r.c + "), std::optional<bool>() : std::optional<bool>(" + t + "); })" : " ? std::optional<bool>(" + t + ") : ((void)(" + r.c + "), std::optional<bool>()); })"), K::P, false, b->sty};
			}
			if (rk == K::SE && b->bar && l.k == K::SE && r.k == K::SE && l.ty && r.ty && cppT(l.ty) == cppT(r.ty) && cppT(l.ty) == cppT(b->sty)) { // `|` / `&` on two sets: union / intersection (both sides are evaluated, as in the VM)
				std::string held;
				const bool h = laterWrites(b->right, b->left) == 0 && holdFor(b->left, {b->right}, held, l.c); // as below for the other operators
				Em res = binary(b->op == TokenType::OR ? TokenType::BITWISE_OR : TokenType::BITWISE_AND, l, r, effectful(b->left), effectful(b->right), b->right, b->left, b->line, b->col, b->left->sty, b->right->sty);
				if (h) res.c = "\001 " + held + res.c + "; })";
				return res;
			}
			if (rk == K::SE && l.k == K::SE && r.k == K::SE && l.ty && r.ty && cppT(l.ty) == cppT(r.ty) && cppT(l.ty) == cppT(b->sty)) { // the words `and` / `or` on sets: one of the operands (a copy), probed
				std::string t = tmp();
				Em lt{t, K::SE, false, l.ty};
				bool isAnd = b->op == TokenType::AND;
				return Em{"\001 " + cppT(l.ty) + " " + t + " = " + l.c + "; " + truthy(lt) + " ? " + (isAnd ? r.c : t) + " : " + (isAnd ? t : r.c) + "; })", K::SE, false, b->sty};
			}
			if (coll(rk) && !b->bar && l.k == rk && r.k == rk && b->sty && (kindOf(b->sty) == rk)) { // N6: the VM yields one of the operands; the `let`, `return` or `println` that takes it copies it
				if (!(b == printArg || andOrCopy.count(b))) unsup("`and`/`or` that yields a collection, used where the VM shares the operand (only `let`, `return` and `println` copy it)", b->line, b->col);
				if (cppK(l.k, l.ty ? l.ty : b->sty) != cppK(rk, b->sty) || cppK(r.k, r.ty ? r.ty : b->sty) != cppK(rk, b->sty)) unsup("`and`/`or` of collections of different types", b->line, b->col);
				std::string t = tmp(), T = cppK(rk, b->sty);
				Em lt{t, rk, false, b->sty};
				bool isAnd = b->op == TokenType::AND;
				return Em{"\001 " + T + " " + t + " = " + l.c + "; " + truthy(lt) + " ? " + (isAnd ? T + "(" + r.c + ")" : t) + " : " + (isAnd ? t : T + "(" + r.c + ")") + "; })", rk, false, b->sty};
			}
			bool nm = rk == K::NM && (l.k == K::I || l.k == K::F) && (r.k == K::I || r.k == K::F);
			if (l.big || r.big || !scalar(l.k) || !scalar(r.k) || !(nm || (l.k == rk && r.k == rk))) unsup("`and`/`or` that yields an operand of this type", b->line, b->col);
			auto wrap = [&](const Em &e) { return nm ? (e.k == K::F ? "ys::Num(" + e.c + ")" : "ys::Num((long long)(" + e.c + "))") : e.c; };
			std::string t = tmp();
			if (l.k == K::O) { l.c = ctagIf(b->left, l.c); r.c = ctagIf(b->right, r.c); } // D190: the operand chosen, with its mark
			if (l.k == K::O && (!l.ty || !r.ty || cppT(l.ty) != cppT(r.ty) || cppT(l.ty) != cppT(b->sty))) unsup("`and`/`or` of objects of different classes", b->line, b->col);
			std::string ty = l.k == K::I ? "long long" : l.k == K::F ? "double" : l.k == K::B ? "bool" : l.k == K::O ? cppT(l.ty) : "std::string";
			Em lt{t, l.k, false, l.ty};
			bool isAnd = b->op == TokenType::AND;
			return Em{"\001 " + ty + " " + t + " = " + l.c + "; " + truthy(lt) + " ? " + (isAnd ? wrap(r) : wrap(lt)) + " : " + (isAnd ? wrap(lt) : wrap(r)) + "; })", rk, false, b->sty};
		}
		return Em{condOf(b), K::B};
	}
	Em L = ex(b->left), R = ex(b->right);
	const TokenType bop = b->op == TokenType::XOR && b->bar && L.k == K::SE && R.k == K::SE ? TokenType::BITWISE_XOR : b->op; // `u ^ v` on two sets: symmetric difference
	if (proofsOn && L.k == K::I && R.k == K::I && !L.big && !R.big && b->sty && b->sty->k == TK::Int && !b->bar && !b->unary) { // 3b: the range analysis proved the result inside 64 bits (or a non-negative `%` `//`): plain C++
		const void *key = b;
		const bool shift = bop == TokenType::BITWISE_SHL || bop == TokenType::BITWISE_SHR;
		bool arith = bop == TokenType::PLUS || bop == TokenType::MINUS || bop == TokenType::STAR;
		bool divs = bop == TokenType::MOD || bop == TokenType::FLOOR_DIV;
		bool calls = false;
		visit(b, [&](Expr *y) { if (y->type == ExprType::METHOD_CALL || (y->type == ExprType::CALL && !plainNumFn(static_cast<CallExpr *>(y)))) calls = true; });
		if ((verSafe.count(key) || verDiv.count(key)) && quiet(b)) // D235: part of an index the plan has an interval for: every operand is inside its list, no order can be seen
			return Em{divs && !factNonneg(key) ? std::string(bop == TokenType::MOD ? "ys::modp(" : "ys::fdivp(") + L.c + ", " + R.c + ")" : "(" + L.c + (bop == TokenType::PLUS ? " + " : bop == TokenType::MINUS ? " - " : bop == TokenType::STAR ? " * " : bop == TokenType::MOD ? " % " : " / ") + R.c + ")", K::I};
		if (shift && !calls && !(raises(b->left) && raises(b->right)) && factSafe(key)) return Em{"(" + L.c + (bop == TokenType::BITWISE_SHL ? " << " : " >> ") + R.c + ")", K::I}; // the count is 0..62, nothing is shifted out
		auto still = [](Expr *e) { // no order to keep: a name, a number, the length of a named list
			if (e->type == ExprType::CALL && !static_cast<CallExpr *>(e)->callee && static_cast<CallExpr *>(e)->name == "length" && e->res && e->res->kind == Resolved::Builtin && static_cast<CallExpr *>(e)->args.size() == 1) e = static_cast<CallExpr *>(e)->args[0];
			return e->type == ExprType::VAR || e->type == ExprType::NUMBER;
		};
		if (((still(b->left) && still(b->right)) || ((!calls || !otherCalls(b, true)) && !(raises(b->left) && raises(b->right)))) && ((arith && factSafe(key)) || (divs && factNonneg(key))))
			return Em{"(" + L.c + (bop == TokenType::PLUS ? " + " : bop == TokenType::MINUS ? " - " : bop == TokenType::STAR ? " * " : bop == TokenType::MOD ? " % " : " / ") + R.c + ")", K::I};
		if (calls && ((arith && factSafe(key)) || (divs && factNonneg(key)))) return provenSteps(bop, L.c, R.c); // `f(a) - f(b)`
	}
	if (verCalc.count(b) && L.k == K::FX && R.k == K::FX && !otherCalls(b, true) && !(raises(b->left) && raises(b->right))) return fxExact(bop, L, R);
	std::string held; // a list, dict or set on the left that the right operand can replace: the operator reads the old one, with what was changed in place
	const bool leftHeld = b->left && !b->unary && laterWrites(b->right, b->left) == 0 && holdFor(b->left, {b->right}, held, L.c);
	std::string lSnap, lSnapT; // the left operand is read first, before a call on the right changes it (or after a call on the left, before the right reads): bound to a temporary
	const bool leftPlace = b->left && (b->left->type == ExprType::VAR || (b->left->type == ExprType::GET && simpleObj(b->left))) && (isList(L.k) || L.k == K::G || L.k == K::LO || L.k == K::LX); // not replaced (else held): read where the operator runs
	if (!leftHeld && b->left && !b->unary && ((laterWrites(b->left, b->right) == 1 && !leftPlace) || laterWrites(b->right, b->left) != 0) && !(bop == TokenType::PLUS && textOf.count(L.c)) && snapKind(L, b->left->sty, lSnapT)) { // (a text keeps its pieces: binary() works them out before the right operand)
		lSnap = L.c;
		L.c = tmp();
	}
	Em res = binary(bop, L, R, effectful(b->left), effectful(b->right), b->right, b->left, b->line, b->col, b->left->sty, b->right->sty);
	if (!lSnap.empty()) res.c = "\001 " + lSnapT + " " + L.c + " = " + lSnap + "; " + res.c + "; })";
	if (leftHeld) res.c = "\001 " + held + res.c + "; })";
	if (res.k == K::RG && !res.ty && b->sty && kindOf(b->sty) != K::RG) return fromV(res.c, b->sty, b->line, b->col); // an operator on a widening union whose result the checker knows
	if (res.k == K::RG && !res.ty) res.ty = b->sty;
	if (res.k == K::NM && b->sty && kindOf(b->sty) != K::NM) { // the checker knows the result is an int or a float
		if (kindOf(b->sty) == K::F) return Em{"ys::num_f(" + res.c + ")", K::F};
		if (kindOf(b->sty) == K::I) return Em{"ys::num_I(" + res.c + ")", K::I, true};
		unsup("int | float operator with a result of type " + b->sty->str(), b->line, b->col);
	}
	if (res.k == K::NM) res.ty = b->sty;
	return res;
}

// ------------------------------------------------------------------------------------------------ fixed-width numbers
// Operators on int8 .. uint64, float32, float64. The checker has made both operands one kind (a literal that fits took the other operand's kind), except ordering, which is exact across kinds.
// D236: the operation of a proven loop: the result fits the type, the operands of `% //` are not negative
// proven to fit, but an operand calls: the left one is read, then the right one, as the VM does
Em Emitter::provenSteps(TokenType op, const std::string &l, const std::string &r) {
	const std::string a = tmp(), b = tmp();
	return Em{"\001 int64_t " + a + " = " + l + "; int64_t " + b + " = " + r + "; (" + a + (op == TokenType::PLUS ? " + " : op == TokenType::MINUS ? " - " : op == TokenType::STAR ? " * " : op == TokenType::MOD ? " % " : " / ") + b + "); })", K::I};
}
Em Emitter::fxExact(TokenType op, const Em &L, const Em &R) {
	TypeP t = op == TokenType::FLOOR_DIV ? tFixed("int64") : L.ty;
	return Em{"(" + cppT(t) + ")(" + L.c + (op == TokenType::PLUS ? " + " : op == TokenType::MINUS ? " - " : op == TokenType::STAR ? " * " : op == TokenType::MOD ? " % " : " / ") + R.c + ")", K::FX, false, t};
}
Em Emitter::fxBinary(TokenType op, Em L, Em R, bool lEff, bool rEff, Expr *rexpr, Expr *lexpr, int line, int col) {
	std::string where = std::to_string(line) + ", " + std::to_string(col);
	if (L.big || R.big) unsup("fixed-width number next to a bigint", line, col);
	auto hasCallIn = [&](Expr *x) { bool r = false; if (x) visit(x, [&](Expr *y) { if (y->type == ExprType::CALL || y->type == ExprType::METHOD_CALL) r = true; }); return r; };
	bool temps = lEff || rEff || hasCallIn(lexpr) || hasCallIn(rexpr);
	auto tyOf2 = [&](const Em &v) -> std::string {
		switch (v.k) {
		case K::FX: return cppT(v.ty);
		case K::I: return "long long";
		case K::F: return "double";
		case K::B: return "bool";
		case K::S: return "std::string";
		default: unsup("operator on this type next to a fixed-width number", line, col);
		}
	};
	auto two = [&](const std::function<std::string(std::string, std::string)> &mk) {
		if (!temps) return mk(L.c, R.c);
		std::string a = tmp(), b = tmp();
		return "\001 " + tyOf2(L) + " " + a + " = " + L.c + "; " + tyOf2(R) + " " + b + " = " + R.c + "; " + mk(a, b) + "; })";
	};
	bool bothFx = L.k == K::FX && R.k == K::FX;
	bool sameT = bothFx && cppT(L.ty) == cppT(R.ty);
	if (op == TokenType::STRICT_EQ || op == TokenType::STRICT_NEQ) {
		bool neq = op == TokenType::STRICT_NEQ;
		auto plainLit = [](Expr *x) { return x && x->type == ExprType::NUMBER && !static_cast<NumberExpr *>(x)->fw; };
		if (sameT && plainLit(lexpr) != plainLit(rexpr)) // the checker gives a plain literal the fixed type, but the VM's `===` sees an int / float against an int8 .. float64: never the same
			return Em{"((void)(" + L.c + "), (void)(" + R.c + "), " + (neq ? "true" : "false") + ")", K::B};
		if (sameT) return Em{two([&](std::string a, std::string b) { return "(" + a + (neq ? " != " : " == ") + b + ")"; }), K::B};
		if (L.k == K::NL || R.k == K::NL || L.k == K::ER || R.k == K::ER) unsup("=== of a fixed-width number against this", line, col);
		return Em{"((void)(" + L.c + "), (void)(" + R.c + "), " + (neq ? "true" : "false") + ")", K::B}; // another kind (or a plain number) is never identical
	}
	if (op == TokenType::LT || op == TokenType::LTE || op == TokenType::GT || op == TokenType::GTE) {
		auto isFl = [&](const Em &v) { return v.k == K::F || (v.k == K::FX && fwIsFloat(fxK(v.ty))); };
		auto isIn = [&](const Em &v) { return v.k == K::I || (v.k == K::FX && !fwIsFloat(fxK(v.ty))); };
		if (!((isFl(L) && isFl(R)) || (isIn(L) && isIn(R)))) unsup("ordering of these number types", line, col);
		bool gt = op == TokenType::GT || op == TokenType::GTE, eq = op == TokenType::LTE || op == TokenType::GTE;
		auto wide = [this](Expr *x, std::string &c) { // a plain literal next to a float32 has the fixed type, but the order is exact: it is compared unrounded (`w < 1e-50`, `w <= 0.1`)
			auto *m = x && x->type == ExprType::BINARY && static_cast<BinExpr *>(x)->unary && static_cast<BinExpr *>(x)->op == TokenType::MINUS ? static_cast<BinExpr *>(x)->right : nullptr;
			auto *n = m ? m : x;
			if (n && n->type == ExprType::NUMBER && !static_cast<NumberExpr *>(n)->fw && static_cast<NumberExpr *>(n)->isFloat) c = floatLit(m ? -static_cast<NumberExpr *>(n)->val : static_cast<NumberExpr *>(n)->val);
		};
		if (sameT) return Em{two([&](std::string a, std::string b) { if (fwIsFloat(fxK(L.ty))) { wide(lexpr, a); wide(rexpr, b); } return "(" + a + (op == TokenType::LT ? " < " : op == TokenType::LTE ? " <= " : op == TokenType::GT ? " > " : " >= ") + b + ")"; }), K::B};
		return Em{two([&](std::string a, std::string b) { return std::string("ys::fx::") + (eq ? "le" : "lt") + "(" + (gt ? b + ", " + a : a + ", " + b) + ")"; }), K::B};
	}
	if (op == TokenType::PLUS && (L.k == K::S || R.k == K::S)) {
		std::string a = tmp(), b = tmp();
		return Em{"\001 " + tyOf2(L) + " " + a + " = " + L.c + "; " + tyOf2(R) + " " + b + " = " + R.c + "; " + fmtAny(Em{a, L.k, false, L.ty}, line, col) + " + " + fmtAny(Em{b, R.k, false, R.ty}, line, col) + "; })", K::S};
	}
	if (!sameT) unsup("operator on a fixed-width number and another type", line, col);
	uint8_t k = fxK(L.ty);
	bool flt = fwIsFloat(k);
	std::string T = cppT(L.ty);
	auto call = [&](const char *fn, bool wh = true) { return Em{two([&](std::string a, std::string b) { return std::string("ys::fx::") + fn + "<" + T + ">(" + a + ", " + b + (wh ? ", " + where : std::string()) + ")"; }), K::FX, false, L.ty}; };
	switch (op) {
	case TokenType::PLUS: return call("add");
	case TokenType::MINUS: return call("sub");
	case TokenType::STAR: return call("mul");
	case TokenType::MOD: return call("mod");
	case TokenType::SLASH: { Em r = call("divf"); r.ty = tFixed("float64"); return r; }
	case TokenType::FLOOR_DIV: {
		if (flt) unsup("// on floats of a fixed-width kind", line, col);
		Em r = call("fdiv");
		r.ty = tFixed("int64");
		return r;
	}
	case TokenType::POW: {
		if (!flt && fwIsSigned(k)) { // a negative exponent gives a float64 in the VM: only an exponent that is a plain non-negative literal is matched
			if (!rexpr || rexpr->type != ExprType::NUMBER || static_cast<NumberExpr *>(rexpr)->raw.empty() || static_cast<NumberExpr *>(rexpr)->raw[0] == '-') unsup("** of a signed fixed-width int with an exponent that can be negative (the VM gives a float64)", line, col);
		}
		return call("pw");
	}
	case TokenType::BITWISE_AND: if (flt) unsup("bit operator on a float", line, col); return call("band", false);
	case TokenType::BITWISE_OR: if (flt) unsup("bit operator on a float", line, col); return call("bor", false);
	case TokenType::BITWISE_XOR: if (flt) unsup("bit operator on a float", line, col); return call("bxor", false);
	case TokenType::BITWISE_SHL: if (flt) unsup("shift of a float", line, col); return call("shl");
	case TokenType::BITWISE_SHR: if (flt) unsup("shift of a float", line, col); return call("shr");
	default: unsup("operator on fixed-width numbers", line, col);
	}
}

// `uint8(x)`, `float32(x)`: a checked conversion (OverflowError when it does not fit)
Em Emitter::fxCall(CallExpr *c, uint8_t k) {
	std::string T = fxCpp(k), where = std::to_string(c->line) + ", " + std::to_string(c->col);
	TypeP rt = tFixed(fwName(k));
	if (c->args.empty()) return Em{"((" + T + ")0)", K::FX, false, rt};
	if (c->args.size() != 1) unsup("fixed-width constructor with several arguments", c->line, c->col);
	Em v = ex(c->args[0]);
	if (v.big) {
		if (k == FW_U64 && c->args[0]->type == ExprType::NUMBER) { // a literal above the int range that a uint64 holds: a constant
			const std::string &raw = static_cast<NumberExpr *>(c->args[0])->raw;
			errno = 0;
			unsigned long long u = strtoull(raw.c_str(), nullptr, 10);
			if (errno == 0 && raw.find_first_not_of("0123456789") == std::string::npos) return Em{"((" + T + ")" + std::to_string(u) + "ULL)", K::FX, false, rt};
		}
		return Em{"ys::fx::from_i<" + T + ">(" + v.c + ", " + where + ")", K::FX, false, rt};
	}
	if (v.k == K::FX) {
		if (cppT(v.ty) == T) return Em{v.c, K::FX, false, rt};
		return Em{"ys::fx::ctor<" + T + ", " + cppT(v.ty) + ">(" + v.c + ", " + where + ")", K::FX, false, rt};
	}
	if (v.k == K::RG && (isFxUnion(c->args[0]->sty) || isWideUnion(c->args[0]->sty))) return Em{"ys::fx::from_v<" + T + ">(ys::call_func(\"" + c->name + "\", {" + v.c + "}, " + where + "))", K::FX, false, rt}; // a union value: converted by the VM
	if (v.k == K::I) return Em{"ys::fx::ctor<" + T + ", long long>(" + v.c + ", " + where + ")", K::FX, false, rt};
	if (v.k == K::B) return Em{"ys::fx::ctor<" + T + ", long long>((long long)(" + v.c + "), " + where + ")", K::FX, false, rt};
	if (v.k == K::F) return Em{"ys::fx::ctor<" + T + ", double>(" + v.c + ", " + where + ")", K::FX, false, rt};
	if (v.k == K::S) return Em{"ys::fx::from_v<" + T + ">(ys::call_func(\"" + c->name + "\", {ys::V::of(" + v.c + ")}, " + where + "))", K::FX, false, rt}; // parsed by the VM
	unsup("fixed-width constructor of this argument", c->line, c->col);
}

// the Rust-style methods: wrapping_ / saturating_ give the receiver's kind, checked_ an optional of it, overflowing_ a (result, flag) tuple; add sub mul neg shl
Em Emitter::fxMethod(MethodCallExpr *m, Em recv) {
	const std::string &mn = m->method;
	uint8_t k = fxK(recv.ty);
	size_t us = mn.find('_');
	std::string style = us == std::string::npos ? "" : mn.substr(0, us), opn = us == std::string::npos ? "" : mn.substr(us + 1);
	bool styleOk = style == "wrapping" || style == "saturating" || style == "checked" || style == "overflowing";
	if (fwIsFloat(k) || !styleOk || !(opn == "add" || opn == "sub" || opn == "mul" || opn == "neg" || (opn == "shl" && style != "saturating"))) unsup("method " + mn + " of a fixed-width number", m->line, m->col);
	std::string T = cppT(recv.ty), where = std::to_string(m->line) + ", " + std::to_string(m->col);
	std::string a = tmp(), b = tmp(), r = tmp();
	auto finish = [&](const std::string &pre, const std::string &res) { // res: the Arith<T> expression
		std::string body = "\001 " + pre + "auto " + r + " = " + res + "; ";
		if (style == "wrapping") return Em{body + r + ".wrap; })", K::FX, false, recv.ty};
		if (style == "saturating") return Em{body + r + ".sat; })", K::FX, false, recv.ty};
		if (!m->sty) unsup("method " + mn + " without a type", m->line, m->col);
		if (style == "checked") {
			if (kindOf(m->sty) != K::P) unsup("checked_ result type", m->line, m->col);
			return Em{body + r + ".over ? std::optional<" + T + ">() : std::optional<" + T + ">(" + r + ".wrap); })", K::P, false, m->sty};
		}
		if (kindOf(m->sty) != K::T) unsup("overflowing_ result type", m->line, m->col);
		return Em{body + "std::make_tuple(" + r + ".wrap, " + r + ".over); })", K::T, false, m->sty};
	};
	if (opn == "neg") {
		if (!m->args.empty()) unsup("neg with an argument", m->line, m->col);
		return finish(T + " " + a + " = " + recv.c + "; ", "ys::fx::arith<" + T + ">('n', " + a + ", " + a + ")");
	}
	if (m->args.size() != 1) unsup("method " + mn + " with this many arguments", m->line, m->col);
	Em arg = ex(m->args[0]);
	if (opn == "shl") {
		if (arg.big || !(arg.k == K::I || (arg.k == K::FX && !fwIsFloat(fxK(arg.ty))))) unsup("shl method with this count", m->line, m->col);
		std::string C = arg.k == K::I ? "long long" : cppT(arg.ty);
		return finish(T + " " + a + " = " + recv.c + "; " + C + " " + b + " = " + arg.c + "; ", "ys::fx::arith_shl<" + T + ", " + C + ">(" + a + ", " + b + ", " + where + ")");
	}
	if (arg.k != K::FX || cppT(arg.ty) != T) unsup("method " + mn + " with an argument of another type", m->line, m->col);
	char op = opn == "add" ? '+' : opn == "sub" ? '-' : '*';
	return finish(T + " " + a + " = " + recv.c + "; " + T + " " + b + " = " + arg.c + "; ", "ys::fx::arith<" + T + ">('" + std::string(1, op) + "', " + a + ", " + b + ")");
}

static bool constScalar(Expr *x) { // a number, a negative number, a string or a bool written in the program
	if (x->type == ExprType::BINARY && static_cast<BinExpr *>(x)->unary && static_cast<BinExpr *>(x)->op == TokenType::MINUS && static_cast<BinExpr *>(x)->right) x = static_cast<BinExpr *>(x)->right;
	return (x->type == ExprType::NUMBER && !static_cast<NumberExpr *>(x)->fw) || x->type == ExprType::STRING || x->type == ExprType::BOOL;
}

// D149: a list / set literal of plain constants (numbers, strings, bools, negative numbers): a temporary nobody can observe or change
bool plainConstLit(Expr *e) {
	if (e->type != ExprType::LIST && e->type != ExprType::SET) return false;
	const std::vector<Expr *> &els = e->type == ExprType::LIST ? static_cast<ListExpr *>(e)->elements : static_cast<SetExpr *>(e)->elements;
	for (Expr *x : els) if (!constScalar(x)) return false;
	return true;
}

// `["a", "b"]`, `[(1, 2.0), (3, 4.0)]`: a literal list of constant strings or of tuples of constants
bool constCellList(Expr *e) {
	if (e->type != ExprType::LIST || static_cast<ListExpr *>(e)->elements.empty()) return false;
	for (Expr *x : static_cast<ListExpr *>(e)->elements) {
		if (x->type == ExprType::STRING) continue;
		if (x->type != ExprType::TUPLE) return false;
		for (Expr *y : static_cast<TupleExpr *>(x)->elements) if (!constScalar(y)) return false;
	}
	return true;
}

std::string hoistStatic(const std::string &c) { return "([]() -> const auto & { static const auto c_ = " + c + "; return c_; }())"; }

bool Emitter::snapKind(const Em &L, TypeP lt, std::string &ty) {
	if (L.big) return false;
	switch (L.k) {
	case K::I: ty = "long long"; return true;
	case K::F: ty = "double"; return true;
	case K::B: ty = "bool"; return true;
	case K::S: ty = "std::string"; return true;
	case K::LI: case K::LF: case K::LB: ty = cppK(L.k, L.ty); return true;
	case K::LX: case K::LO: if (!L.ty && !lt) return false; ty = cppT(L.ty ? L.ty : lt); return true;
	case K::T: case K::G: if (!L.ty && !lt) return false; ty = cppK(L.k, L.ty ? L.ty : lt); return true;
	default: return false;
	}
}

// the type an operand is bound with before the operation runs: a text, container, union or tuple that is a variable, a field or an element is named and not copied (`const T &`)
// when nothing evaluated after it (`later`) can change or replace it. An operand with a call is bound by value: it may point into an object that only the call holds.
std::string Emitter::operandT(const std::string &T, Expr *x, const std::vector<Expr *> &later) {
	if (!x || !x->sty || T.compare(0, 4, "auto") == 0 || T.back() == '&') return T;
	const K k = kindOf(x->sty);
	if (!(k == K::S || k == K::U || k == K::T || k == K::P || k == K::SE || k == K::D || k == K::G || k == K::LO || k == K::LX || isList(k)) || T != cppT(x->sty)) return T;
	for (Expr *p = x; p->type != ExprType::VAR;) {
		if (p->type == ExprType::GET) p = static_cast<GetExpr *>(p)->object;
		else if (p->type == ExprType::INDEX) {
			auto *ix = static_cast<IndexExpr *>(p);
			if (!ix->index || runsCode(ix->index) || effectful(ix->index)) return T;
			p = ix->base;
		} else return T;
	}
	if (runsCode(x)) return T;
	for (Expr *w : later) if (w && (laterWrites(x, w) != 0 || (gSpawnTicks && runsCode(w)))) return T;
	return "const " + T + " &";
}

// `T name = c; ` for an operand, without a copy where operandT or heldField allow it
std::string Emitter::operandDecl(const std::string &T, const std::string &name, const std::string &c, Expr *x, const std::vector<Expr *> &later) {
	const std::string ty = operandT(T, x, later);
	std::string obj, field;
	if (ty == T && x && x->sty && T == cppT(x->sty) && heldField(x, c, obj, field)) {
		const std::string h = tmp();
		return "const auto " + h + " = " + obj + "; const " + T + " &" + name + " = " + h + field + "; ";
	}
	return ty + " " + name + " = " + c + "; ";
}

Em Emitter::binary(TokenType op, Em L, Em R, bool lEff, bool rEff, Expr *rexpr, Expr *lexpr, int line, int col, TypeP lt, TypeP rt) {
	bool useView = false; // `x is in S` where the loop around holds a look-up view of S (setViews)
	if ((op == TokenType::IS_IN || op == TokenType::IS_NOT_IN) && R.k == K::SE && R.ty && !R.ty->args.empty() && !objKey(R.ty->args[0])) {
		auto v = lookupViews.find(R.c);
		if (v != lookupViews.end()) { R.c = v->second; useView = true; }
	}
	std::string where = std::to_string(line) + ", " + std::to_string(col);
	if (lt && isBitset(lt) && (op == TokenType::BITWISE_AND || op == TokenType::BITWISE_OR || op == TokenType::BITWISE_XOR || op == TokenType::BITWISE_SHL || op == TokenType::BITWISE_SHR)) return bitsetBinary(op, L, R, lt, line, col); // `a &&= b` (D187)
	if (L.k == K::ER || R.k == K::ER) unsup("operator on a caught error value", line, col);
	if (L.k == K::CL || R.k == K::CL) { // LT8A: classes are equal when they are the same class
		if (L.k != R.k || (op != TokenType::STRICT_EQ && op != TokenType::STRICT_NEQ)) unsup("operator on a class value", line, col);
		return Em{"((" + L.c + (op == TokenType::STRICT_EQ ? ") == (" : ") != (") + R.c + "))", K::B};
	}
	if (isWideUnion(lt) || isWideUnion(rt) || isFxUnion(lt) || isFxUnion(rt)) { // `T | bigint`, `uint8 | uint16`: the VM's own operator on the values (the result widens at run time)
		bool arith = op == TokenType::PLUS || op == TokenType::MINUS || op == TokenType::STAR || op == TokenType::FLOOR_DIV || op == TokenType::MOD;
		bool cmp = op == TokenType::STRICT_EQ || op == TokenType::STRICT_NEQ || op == TokenType::LT || op == TokenType::LTE || op == TokenType::GT || op == TokenType::GTE;
		auto okSide = [&](const Em &e) { return e.k == K::RG || e.k == K::FX || e.k == K::I; };
		if (!(arith || cmp) || !okSide(L) || !okSide(R) || (L.k == K::RG && !isWideUnion(lt) && !isFxUnion(lt)) || (R.k == K::RG && !isWideUnion(rt) && !isFxUnion(rt))) unsup("operator on a widening union", line, col);
		std::string a = tmp(), b2 = tmp();
		auto sideV = [&](const Em &e, Expr *x) { // the checker gives a plain literal the fixed type of its neighbour, the VM's literal is a plain int
			if (e.k == K::FX && x && x->type == ExprType::NUMBER && !static_cast<NumberExpr *>(x)->fw && !static_cast<NumberExpr *>(x)->isFloat) return "ys::V::of((long long)(" + e.c + "))";
			return vOf(e, line, col);
		};
		std::string va = sideV(L, lexpr), vb = sideV(R, rexpr);
		std::string call = "\001 ys::V " + a + " = " + va + "; ys::V " + b2 + " = " + vb + "; ys::binop((int)" + std::to_string((int)op) + ", " + a + ", " + b2 + ", " + where + "); })";
		if (op == TokenType::STRICT_EQ || op == TokenType::STRICT_NEQ) return Em{"\001 ys::V " + a + " = " + va + "; ys::V " + b2 + " = " + vb + "; " + (op == TokenType::STRICT_NEQ ? "!" : "") + "ys::vm_streq(" + a + ", " + b2 + "); })", K::B};
		if (cmp) return Em{"ys::as_b(" + call + ")", K::B};
		return Em{call, K::RG, false, nullptr};
	}
	auto tupRG = [&](TypeP t) { return t && t->k == TK::Tuple && kindOf(t) == K::RG; };
	if ((lt && lt->k == TK::Bytes) || (rt && rt->k == TK::Bytes) || (tupRG(lt) && tupRG(rt))) { // bytes, or two tuples of any length: the VM's own operators (+, * by an int, ===, !==, ordering); both operands are evaluated left to right
		bool eq = op == TokenType::STRICT_EQ || op == TokenType::STRICT_NEQ;
		bool ord = op == TokenType::LT || op == TokenType::LTE || op == TokenType::GT || op == TokenType::GTE;
		bool both = lt && rt && ((lt->k == TK::Bytes && rt->k == TK::Bytes) || (tupRG(lt) && tupRG(rt)));
		bool rep = op == TokenType::STAR && ((lt && lt->k == TK::Bytes && R.k == K::I && !R.big) || (rt && rt->k == TK::Bytes && L.k == K::I && !L.big));
		if ((op == TokenType::IS_IN || op == TokenType::IS_NOT_IN) && rt && rt->k == TK::Bytes && ((L.k == K::I && !L.big) || L.k == K::FX || (lt && lt->k == TK::Bytes))) { // `x is in b`: a byte value or a sub-bytes
			if (!runsCode(lexpr) && !runsCode(rexpr) && R.k == K::RG && ((L.k == K::I && !L.big) || (L.k == K::FX && L.ty && cppT(L.ty) == "uint8_t"))) return Em{std::string(op == TokenType::IS_NOT_IN ? "!" : "") + "ys::bhas(" + R.c + ", (int64_t)(" + L.c + "))", K::B};
			if (!runsCode(lexpr) && !runsCode(rexpr) && R.k == K::RG && L.k == K::RG && lt && lt->k == TK::Bytes) return Em{std::string(op == TokenType::IS_NOT_IN ? "!" : "") + "ys::bhas_b(" + R.c + ", " + L.c + ")", K::B};
			std::string a = tmp(), b2 = tmp();
			return Em{"\001 ys::V " + a + " = " + vOf(L, line, col) + "; ys::V " + b2 + " = " + vOf(R, line, col) + "; " + (op == TokenType::IS_NOT_IN ? "!" : "") + "ys::bytes_has(" + a + ", " + b2 + "); })", K::B};
		}
		if (!((both && (op == TokenType::PLUS || eq || ord)) || rep)) unsup("operator on bytes", line, col);
		if (both && lt->k == TK::Bytes && !runsCode(lexpr) && !runsCode(rexpr) && L.k == K::RG && R.k == K::RG) { // two bytes and nothing that runs code in between: C++ on the two vectors
			if (eq) return Em{std::string(op == TokenType::STRICT_EQ ? "" : "!") + "ys::beq(" + L.c + ", " + R.c + ")", K::B};
			if (ord) return Em{"(ys::bcmp(" + L.c + ", " + R.c + ") " + (op == TokenType::LT ? "< 0" : op == TokenType::LTE ? "<= 0" : op == TokenType::GT ? "> 0" : ">= 0") + ")", K::B};
			return Em{"ys::bcat(" + L.c + ", " + R.c + ")", K::RG, false, lt};
		}
		std::string a = tmp(), b2 = tmp();
		std::string head = "\001 ys::V " + a + " = " + vOf(L, line, col) + "; ys::V " + b2 + " = " + vOf(R, line, col) + "; ";
		if (eq) return Em{head + (op == TokenType::STRICT_EQ ? "" : "!") + "ys::vm_streq(" + a + ", " + b2 + "); })", K::B};
		if (ord) return Em{head + "ys::vm_ord(" + std::to_string(op == TokenType::LT ? 0 : op == TokenType::LTE ? 1 : op == TokenType::GT ? 2 : 3) + ", " + a + ", " + b2 + "); })", K::B};
		return Em{head + "ys::binop((int)" + std::to_string((int)op) + ", " + a + ", " + b2 + ", " + where + "); })", K::RG, false, op == TokenType::STAR ? (lt && lt->k == TK::Bytes ? lt : rt) : lt};
	}
	if (op == TokenType::PLUS && L.k == K::RG && R.k == K::RG && libList(lt) && libList(rt) && cppT(lt) == cppT(rt)) { // N3: `paths + more`: the VM's own list concatenation (a new list, the objects shared)
		std::string a = tmp(), b2 = tmp();
		return Em{"\001 ys::V " + a + " = " + L.c + "; ys::V " + b2 + " = " + R.c + "; ys::binop((int)" + std::to_string((int)op) + ", " + a + ", " + b2 + ", " + where + "); })", K::RG, false, lt};
	}
	if (L.k == K::FX || R.k == K::FX) return fxBinary(op, L, R, lEff, rEff, rexpr, lexpr, line, col);
	bool setOp = L.k == K::SE && R.k == K::SE && cppT(L.ty) == cppT(R.ty) && (op == TokenType::PLUS || op == TokenType::MINUS || op == TokenType::BITWISE_OR || op == TokenType::BITWISE_AND || op == TokenType::BITWISE_XOR || op == TokenType::LT || op == TokenType::LTE || op == TokenType::GT || op == TokenType::GTE || op == TokenType::STRICT_EQ || op == TokenType::STRICT_NEQ);
	if (((isOrdered(L.ty) && isOrdered(R.ty)) || (L.k == K::M && R.k == K::M)) && L.ty && R.ty && (op == TokenType::STRICT_EQ || op == TokenType::STRICT_NEQ) && cppT(L.ty) == cppT(R.ty)) { // D191: `===` of two ordered maps (the same keys and values) or two matrices
		std::string a = tmp(), b2 = tmp();
		return Em{"\001 auto " + a + " = " + L.c + "; auto " + b2 + " = " + R.c + "; " + (op == TokenType::STRICT_EQ ? "" : "!") + "(" + a + " == " + b2 + "); })", K::B};
	}
	if (L.k == K::D && R.k == K::D && (op == TokenType::STRICT_EQ || op == TokenType::STRICT_NEQ) && L.ty && R.ty && cppT(L.ty) == cppT(R.ty)) { // `===` of two dicts of scalars: the VM's own comparison of the two tables
		if (lexpr && rexpr && lexpr->type == ExprType::VAR && rexpr->type == ExprType::VAR && L.c == R.c) return Em{op == TokenType::STRICT_EQ ? "true" : "false", K::B}; // one object: equal to itself whatever it holds (a nan)
		std::string a = tmp(), b2 = tmp();
		return Em{"\001 ys::V " + a + " = " + vOf(L, line, col) + "; ys::V " + b2 + " = " + vOf(R, line, col) + "; " + (op == TokenType::STRICT_EQ ? "" : "!") + "ys::vm_streq(" + a + ", " + b2 + "); })", K::B};
	}
	if (!setOp && (L.k == K::D || R.k == K::D || L.k == K::SE || R.k == K::SE) && op != TokenType::IS_IN && op != TokenType::IS_NOT_IN) unsup("operator on a dict", line, col);
	// an operand with a call (a method can change a variable in place) against an operand that reads variables or has effects
	auto hasCallIn = [&](Expr *x) { bool r = false; visit(x, [&](Expr *y) { if (y->type == ExprType::CALL || y->type == ExprType::METHOD_CALL) r = true; }); return r; };
	auto readsVars = [&](Expr *x) { if (!x) return true; bool r = false; visit(x, [&](Expr *y) { if (y->type == ExprType::VAR) r = true; }); return r; };
	bool order = (lEff && rEff) || ((L.big || R.big) && (lEff || rEff)) || (hasCallIn(lexpr) && (rEff || readsVars(rexpr))) || (hasCallIn(rexpr) && (lEff || readsVars(lexpr)));
	// wrap an operation so both operands are evaluated left to right when both have effects
	auto seq = [&](const std::string &lc, const std::string &lty, const std::string &rc, const std::string &rty, const std::function<std::string(std::string, std::string)> &mk) {
		if (!order) return mk(lc, rc);
		// a string or list variable is an object the VM reads when the operator runs, after the other operand's effects (a method may change it in place)
		const bool lCont = isList(L.k) || L.k == K::G || L.k == K::LO || L.k == K::LX || L.k == K::D || L.k == K::SE;
		bool lLate = (lexpr && lexpr->type == ExprType::VAR && (L.k == K::S || isList(L.k))) || (lCont && lexpr && (pinned.count(lc) || lexpr->type == ExprType::VAR || (lexpr->type == ExprType::GET && simpleObj(lexpr)))), rLate = rexpr && rexpr->type == ExprType::VAR && (R.k == K::S || isList(R.k));
		std::string a = lLate ? lc : tmp(), b2 = rLate ? rc : tmp();
		return "\001 " + (lLate ? std::string() : operandDecl(lty, a, lc, lexpr, {rexpr})) + (rLate ? std::string() : operandDecl(rty, b2, rc, rexpr)) + mk(a, b2) + "; })";
	};
auto tyOf = [&](const Em &v) -> std::string { return v.k == K::NL ? "std::nullptr_t" : v.big ? "ys::IT" : v.k == K::B ? "bool" : v.k == K::I ? "long long" :v.k == K::F ? "double" : cppK(v.k, v.ty); };
	if (L.k == K::SE && R.k == K::SE && cppT(L.ty) == cppT(R.ty)) {
		// sets: + and | union, - difference, & ^ the VM's own loops (EvaluateConstBinary), < <= > >= inclusion (setOrder)
		const char *fn = op == TokenType::PLUS || op == TokenType::BITWISE_OR ? "ys::set_union" : op == TokenType::MINUS ? "ys::set_diff" : op == TokenType::BITWISE_AND ? "ys::set_inter" : op == TokenType::BITWISE_XOR ? "ys::set_symdiff" : nullptr;
		int mode = op == TokenType::LT ? 0 : op == TokenType::LTE ? 1 : op == TokenType::GT ? 2 : op == TokenType::GTE ? 3 : -1;
		if (op == TokenType::STRICT_EQ || op == TokenType::STRICT_NEQ) { // LT2: the same members (probed: {1, 2} === {2, 1})
			std::string r = seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string b) { return std::string(op == TokenType::STRICT_EQ ? "ys::set_same(" : "(!ys::set_same(") + a + ", " + b + (op == TokenType::STRICT_EQ ? ")" : "))"); });
			return Em{r, K::B};
		}
		if (fn || mode >= 0) {
			std::string r = seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string b) { return fn ? std::string(fn) + "(" + a + ", " + b + ")" : "ys::set_ord(" + std::to_string(mode) + ", " + a + ", " + b + ")"; });
			return fn ? Em{r, K::SE, false, L.ty} : Em{r, K::B};
		}
	}
	if ((L.k == K::U && (isClassUnion(L.ty) || isGenUnion(L.ty))) || (R.k == K::U && (isClassUnion(R.ty) || isGenUnion(R.ty)))) {
		if (!(op == TokenType::STRICT_EQ || op == TokenType::STRICT_NEQ) || L.big || R.big) unsup("operator on a union of objects", line, col);
		// LT8K: `===`: the same alternative and the same object (an object is its identity), or the same scalar
		auto okSide = [&](const Em &v, const Em &other) {
			if (v.k == K::U) return true;
			if (v.k == K::I || v.k == K::F || v.k == K::B || v.k == K::S || v.k == K::NL || v.k == K::FX) return true;
			if (v.k == K::O && v.ty && other.k == K::U && other.ty) { for (auto *m : other.ty->args) if (m->k == TK::Class && classOfType(v.ty) && m->name == classOfType(v.ty)->name && v.ty->k == TK::Class) return true; }
			return false;
		};
		if (!okSide(L, R) || !okSide(R, L)) unsup("`===` between a union of objects and this type", line, col);
		auto cUo = [&](const Em &v) { return v.k == K::NL ? std::string("std::monostate{}") : v.k == K::I ? "(long long)(" + v.c + ")" : v.k == K::F ? "(double)(" + v.c + ")" : v.k == K::B ? "(bool)(" + v.c + ")" : v.c; };
		auto tyUo = [&](const Em &v) { return v.k == K::NL ? std::string("std::monostate") : tyOf(v); };
		bool neg = op == TokenType::STRICT_NEQ;
		return Em{seq(cUo(L), tyUo(L), cUo(R), tyUo(R), [&](std::string x, std::string y) { return std::string(neg ? "(!" : "(") + "ys::ueq(" + x + ", " + y + "))"; }), K::B};
	}
	if ((L.k == K::U || R.k == K::U) && !((op == TokenType::IS_IN || op == TokenType::IS_NOT_IN) && (R.k == K::D || R.k == K::SE) && L.k == K::U)) { // a union of scalars: the VM's own comparison (arithmetic can leave 64 bits, whose store wording per place was not probed: refused)
		switch (op) {
		case TokenType::EQ: case TokenType::NEQ: case TokenType::STRICT_EQ: case TokenType::STRICT_NEQ:
		case TokenType::LT: case TokenType::LTE: case TokenType::GT: case TokenType::GTE: break;
		case TokenType::PLUS: case TokenType::MINUS: case TokenType::STAR: case TokenType::SLASH: case TokenType::FLOOR_DIV: case TokenType::MOD: case TokenType::POW: {
			// `int | bigint | float` (any union of those numbers): the VM's own operator on the two values; the caller turns the result into the type the checker gave the expression
			const bool joins = op == TokenType::PLUS && (L.k == K::S || R.k == K::S); // `"n = " + x`: a text joined with any scalar
			auto numeric = [&](const Em &v, TypeP t) {
				if (v.k == K::I || v.k == K::F || (joins && v.k == K::S)) return true;
				if (v.k != K::U || !t || t->k != TK::Union) return false;
				for (TypeP a : t->args) if (!(a->k == TK::Int || a->k == TK::BigInt || a->k == TK::Float || (joins && (a->k == TK::Str || a->k == TK::Bool)))) return false;
				return true;
			};
			if (!numeric(L, lt) || !numeric(R, rt)) unsup("operator on a union of scalars", line, col);
			std::string a = tmp(), b2 = tmp();
			return Em{"\001 ys::V " + a + " = " + vOf(L, line, col) + "; ys::V " + b2 + " = " + vOf(R, line, col) + "; ys::binop((int)" + std::to_string((int)op) + ", " + a + ", " + b2 + ", " + where + "); })", K::RG, false, nullptr};
		}
		default: unsup("operator on a union of scalars", line, col);
		}
		for (const Em *v : {&L, &R}) if (!(v->k == K::U || v->k == K::I || v->k == K::F || v->k == K::B || v->k == K::S || v->k == K::NL)) unsup("operator between a union of scalars and another type", line, col);
		auto tyU = [&](const Em &v) { return v.k == K::NL ? std::string("std::monostate") : tyOf(v); };
		auto cU = [&](const Em &v) { // the exact alternative types: an int literal is not an `int` alternative
			if (v.big) return v.c;
			return v.k == K::NL ? std::string("std::monostate{}") : v.k == K::I ? "(long long)(" + v.c + ")" : v.k == K::F ? "(double)(" + v.c + ")" : v.k == K::B ? "(bool)(" + v.c + ")" : v.c;
		};
		bool direct = !L.big && !R.big && (op == TokenType::EQ || op == TokenType::NEQ || op == TokenType::STRICT_EQ || op == TokenType::STRICT_NEQ);
		std::string r = seq(cU(L), tyU(L), cU(R), tyU(R), [&](std::string x, std::string y) {
			if (direct) { // no boxed value: `===` same alternative and value, `==` truthiness of both (probed, S17)
				bool strict = op == TokenType::STRICT_EQ || op == TokenType::STRICT_NEQ, neg = op == TokenType::NEQ || op == TokenType::STRICT_NEQ;
				return std::string(neg ? "(!" : "(") + (strict ? "ys::ueq(" : "ys::utreq(") + x + ", " + y + "))";
			}
			return "ys::ucmp(" + std::to_string((int)op) + ", " + x + ", " + y + ", " + where + ")";
		});
		bool neg = op == TokenType::NEQ || op == TokenType::STRICT_NEQ;
		(void)neg;
		return Em{r, K::B};
	}
	if (L.k == K::NM || R.k == K::NM) { // `int | float`: the VM's rule for the pair of kinds that meet (ys::nbin)
		auto num = [&](const Em &v) -> std::string { // an operand, not a store: a BigInt stays one
			if (v.k == K::NM) return v.c;
			if (v.k == K::F) return "ys::Num(" + v.c + ")";
			if (v.k == K::I) return v.big ? "ys::Num(" + v.c + ")" : "ys::Num((long long)(" + v.c + "))";
			if (v.k == K::B) return "ys::Num((long long)(" + v.c + "))";
			unsup("operator between int | float and another type", line, col);
		};
		const char *code = nullptr;
		int ci = -1;
		switch (op) {
		case TokenType::PLUS: code = "ys::ADD"; break;
		case TokenType::MINUS: code = "ys::SUB"; break;
		case TokenType::STAR: code = "ys::MUL"; break;
		case TokenType::SLASH: code = "ys::DIV"; break;
		case TokenType::MOD: code = "ys::MOD"; break;
		case TokenType::POW: code = "ys::POW"; break;
		case TokenType::FLOOR_DIV: code = "ys::FDIV"; break;
		case TokenType::LT: ci = 0; break;
		case TokenType::LTE: ci = 1; break;
		case TokenType::GT: ci = 2; break;
		case TokenType::GTE: ci = 3; break;
		case TokenType::EQ: case TokenType::NEQ: case TokenType::STRICT_EQ: case TokenType::STRICT_NEQ: break;
		default: unsup("operator on int | float", line, col);
		}
		std::string a = num(L), c = num(R);
		auto both = [&](const std::function<std::string(std::string, std::string)> &mk) { return seq("ys::Num(" + a + ")", "ys::Num", "ys::Num(" + c + ")", "ys::Num", mk); };
		if (code) return Em{both([&](std::string x, std::string y) { return "ys::nbin(" + std::string(code) + ", " + x + ", " + y + ", " + where + ")"; }), K::NM};
		if (ci >= 0) return Em{both([&](std::string x, std::string y) { return "ys::ncmp(" + std::to_string(ci) + ", " + x + ", " + y + ")"; }), K::B};
		bool neg = op == TokenType::NEQ || op == TokenType::STRICT_NEQ, strict = op == TokenType::STRICT_EQ || op == TokenType::STRICT_NEQ;
		return Em{both([&](std::string x, std::string y) {
			if (strict) return std::string(neg ? "(!ys::nstrict(" : "(ys::nstrict(") + x + ", " + y + "))";
			return std::string("(ys::ntruthy(") + x + (neg ? ") != " : ") == ") + "ys::ntruthy(" + y + "))";
		}), K::B};
	}
	if ((L.k == K::T || R.k == K::T) && (op == TokenType::IS_IN || op == TokenType::IS_NOT_IN)) {
		if (R.k == K::T && L.k != K::T && R.ty && (L.k == K::I || L.k == K::F || L.k == K::S || L.k == K::B) && !L.big) { // `x is in (a, b, c)`: an element of the same type with an equal value (probed: 2.0 is not in (1, 2), true is not in (1, 2))
			for (TypeP a : R.ty->args) if (bigT(a) || !(kindOf(a) == K::I || kindOf(a) == K::F || kindOf(a) == K::S || kindOf(a) == K::B)) unsup("`is in` with a tuple of these element types", line, col);
			std::string r = R.ty->args.empty() ? seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string b) { return "((void)(" + a + "), (void)(" + b + "), false)"; })
				: seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string b) { return "ys::tup_has(" + a + ", " + b + ")"; });
			return Em{(op == TokenType::IS_NOT_IN ? "(!" : "(") + r + ")", K::B};
		}
		if (L.k == K::T && (R.k == K::D || R.k == K::SE) && L.ty && R.ty && cppT(L.ty) == cppT(R.ty->args[0])) { // LT7: a tuple key of a dict / an element of a set
			std::string r = seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string b) { return std::string(R.k == K::D ? "ys::dhas_key(" : useView ? "ys::vhas(" : "ys::shas(") + a + ", " + b + ")"; });
			return Em{(op == TokenType::IS_NOT_IN ? "(!" : "(") + r + ")", K::B};
		}
		if (!(R.k == K::G && L.k == K::T && L.ty && R.ty && cppT(L.ty) == cppT(R.ty->args[0]))) unsup("`is in` with a tuple on these types", line, col);
		std::string r = seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string b) { return "ys::dhas(" + a + ", " + b + ")"; });
		return Em{(op == TokenType::IS_NOT_IN ? "(!" : "(") + r + ")", K::B};
	}
	if (L.k == K::T || R.k == K::T) { // docs/strict-mode-log-s7.md: `===` is structural, `==` compares truthiness (a tuple is always truthy), `<` `>` `<=` `>=` look at the first element only
		if ((L.k != K::T || R.k != K::T) && (op == TokenType::STRICT_EQ || op == TokenType::STRICT_NEQ) && (L.k == K::LI || L.k == K::LF || L.k == K::LB || L.k == K::G || L.k == K::SE || L.k == K::D || L.k == K::T) && (R.k == K::LI || R.k == K::LF || R.k == K::LB || R.k == K::G || R.k == K::SE || R.k == K::D || R.k == K::T))
			return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) { return "((void)(" + a + "), (void)(" + c + "), " + (op == TokenType::STRICT_EQ ? "false" : "true") + ")"; }), K::B}; // LT2: `===` of a tuple and a list, set or dict (another type) is false
		if (L.k != K::T || R.k != K::T) unsup("operator between a tuple and another value", line, col);
		if (op == TokenType::EQ || op == TokenType::NEQ) {
			std::string r = seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string b) { bool same = (L.ty && L.ty->args.empty()) == (R.ty && R.ty->args.empty()); return "((void)(" + a + "), (void)(" + b + "), " + ((op == TokenType::EQ) == same ? "true" : "false") + ")"; }); // LT2: `==` is truthiness, an empty tuple is falsy
			return Em{r, K::B};
		}
		if (op == TokenType::STRICT_EQ || op == TokenType::STRICT_NEQ) {
			if (!L.ty || !R.ty || cppT(L.ty) != cppT(R.ty)) unsup("`===` between tuples of different types", line, col);
			std::string r = seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string b) { return std::string(op == TokenType::STRICT_EQ ? "(" : "(!(") + a + " == " + b + (op == TokenType::STRICT_EQ ? ")" : "))"); });
			return Em{r, K::B};
		}
		if (op == TokenType::LT || op == TokenType::LTE || op == TokenType::GT || op == TokenType::GTE) {
			if (L.ty->args.empty() || R.ty->args.empty()) unsup("ordering of an empty tuple", line, col); // LT2
			TypeP t0 = L.ty->args[0], t1 = R.ty->args[0];
			if (kindOf(t0) == K::T || kindOf(t1) == K::T) unsup("ordering of tuples whose first element is a tuple", line, col);
			std::string r = seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string b) {
				Em l0{"ys::tget<0>(" + a + ")", kindOf(t0), false, t0}, r0{"ys::tget<0>(" + b + ")", kindOf(t1), false, t1};
				return binary(op, l0, r0, false, false, nullptr, nullptr, line, col, t0, t1).c;
			});
			return Em{r, K::B};
		}
		if (op == TokenType::PLUS && L.k == K::T && R.k == K::T && lt && rt && lt->k == TK::Tuple && rt->k == TK::Tuple) {
			std::vector<TypeP> el = lt->args;
			el.insert(el.end(), rt->args.begin(), rt->args.end());
			TypeP rty = tTuple(el);
			if (kindOf(rty) != K::T) unsup("tuple + tuple of this type", line, col);
			std::string r = seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string b) { return "std::tuple_cat(" + a + ", " + b + ")"; });
			return Em{r, K::T, false, rty};
		}
		unsup("operator on tuples", line, col);
	}
	bool lnum = L.k == K::I || L.k == K::F || L.k == K::B, rnum = R.k == K::I || R.k == K::F || R.k == K::B;
	bool lint =L.k == K::I || L.k == K::B, rint = R.k == K::I || R.k == K::B;
	bool anyF = L.k == K::F || R.k == K::F;
	auto cmpIdx = [&](TokenType t) { return t == TokenType::LT ? 0 : t == TokenType::LTE ? 1 : t == TokenType::GT ? 2 : t == TokenType::GTE ? 3 : t == TokenType::STRICT_EQ ? 4 : 5; };
	// an int expression that may be a BigInt against a float: the VM's own operator decides (see ys::mixd)
	if (anyF && (L.big || R.big) && lnum && rnum && (L.big != R.big) && (L.k == K::F || R.k == K::F)) {
		const char *code = nullptr;
		switch (op) {
		case TokenType::PLUS: code = "ys::ADD"; break;
		case TokenType::MINUS: code = "ys::SUB"; break;
		case TokenType::STAR: code = "ys::MUL"; break;
		case TokenType::SLASH: code = "ys::DIV"; break;
		case TokenType::MOD: code = "ys::MOD"; break;
		case TokenType::POW: code = "ys::POW"; break;
		case TokenType::FLOOR_DIV: code = "ys::FDIV"; break;
		default: break;
		}
		if (code) {
			bool flip = R.big; // the int side is the right operand
			std::string call = seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) {
				Em la{a, L.k, L.big}, ra{c, R.k, R.big};
				const Em &i2 = flip ? ra : la;
				const Em &f2 = flip ? la : ra;
				if (op == TokenType::FLOOR_DIV) return "ys::mixfloor(" + i2.c + ", " + f2.c + ", " + (flip ? "true" : "false") + ", " + where + ")";
				return "ys::mixd(" + std::string(code) + ", " + i2.c + ", " + f2.c + ", " + (flip ? "true" : "false") + ", " + where + ")";
			});
			return Em{call, op == TokenType::FLOOR_DIV ? K::I : K::F, op == TokenType::FLOOR_DIV};
		}
	}
	const bool bothAct = orderSeen({lexpr, rexpr}); // (`xs[9] + ys[0..2..0]`: the left side's error is the one that counts)
	auto fnSeq = [&](const std::string &fn, const std::string &r) { // fn(L, r), L first when both sides run code or can raise (a field of a temporary object is copied: the object dies with its statement)
		if (pinned.count(L.c) && runsCode(rexpr)) { // a held place says after r which list it was; C++ leaves the order of two arguments to the compiler
			const std::string b = tmp();
			return "\001 auto &&" + b + " = " + r + "; " + fn + "(" + L.c + ", std::forward<decltype(" + b + ")>(" + b + ")); })";
		}
		if (!bothAct) return fn + "(" + L.c + ", " + r + ")";
		std::string a = tmp();
		return std::string("\001 auto ") + (tempRoot(lexpr) ? "" : "&&") + a + " = " + L.c + "; " + fn + "(std::forward<decltype(" + a + ")>(" + a + "), " + r + "); })";
	};
	switch (op) {
	case TokenType::PLUS:
		if (L.k == K::S || R.k == K::S) {
			// the pieces of both sides in one text, unless the left side is a variable that the right side's code may change: the VM reads it when the operator runs
			if (lexpr && rexpr && !(order && lexpr->type == ExprType::VAR && L.k == K::S && !quietText(rexpr))) {
				Text a = textPieces(L, lexpr, line, col), b = textPieces(R, rexpr, line, col);
				if (!b.quiet) keepPieces(a);
				a.p.insert(a.p.end(), b.p.begin(), b.p.end());
				a.quiet = a.quiet && b.quiet;
				return Em{makeText(a), K::S};
			}
			if (L.k == K::S && R.k == K::S) {
				std::string q; size_t n;
				if (asStrLit(R.c, q, n)) return Em{"ys::cat(" + L.c + ", " + q + ", " + std::to_string(n) + ")", K::S}; // one allocation, no temporary for the literal
				if (asStrLit(L.c, q, n)) return Em{"ys::cat(" + q + ", " + std::to_string(n) + ", " + R.c + ")", K::S};
				return Em{seq(L.c, "std::string", R.c, "std::string", [&](std::string a, std::string c) { return a + " + " + c; }), K::S};
			}
			std::string a = fmtAny(L, line, col), c = fmtAny(R, line, col);
			if (!order) return Em{"(" + a + " + " + c + ")", K::S};
			std::string t1 = tmp(), t2 = tmp();
			return Em{"\001 std::string " + t1 + " = " + a + "; std::string " + t2 + " = " + c + "; " + t1 + " + " + t2 + "; })", K::S};
		}
			if ((isList(L.k) || L.k == K::G || L.k == K::LO) && L.k == R.k) return Em{fnSeq("ys::list_cat", R.c), L.k, false, L.ty};
			if (L.k == K::LX && R.k == K::LX && L.ty && R.ty && cppT(L.ty) == cppT(R.ty)) return Em{fnSeq("ys::list_cat", R.c), K::LX, false, L.ty};
		[[fallthrough]];
	case TokenType::MINUS:
	case TokenType::STAR:
		if (op == TokenType::STAR) {
			if (L.k == K::S && rint) return Em{fnSeq("ys::str_mul", asIntLike(R)), K::S};
				if (isList(L.k) && rint && lexpr && lexpr->type == ExprType::LIST && static_cast<ListExpr *>(lexpr)->elements.size() == 1 && !bothAct && L.c.rfind("std::vector<", 0) == 0 && L.c.back() == '}') { // sp4: `[x] * n`, one allocation
					size_t lb = L.c.find(">{");
					if (lb != std::string::npos) return Em{"ys::list_rep1<" + L.c.substr(12, lb - 12) + ">(" + L.c.substr(lb + 2, L.c.size() - lb - 3) + ", " + asIntLike(R) + ")", L.k, false, L.ty};
				}
				if ((isList(L.k) || L.k == K::LO || L.k == K::LX) && rint) return Em{fnSeq("ys::list_mul", asIntLike(R)), L.k, false, L.ty};
				if (L.k == K::G && rint) return Em{fnSeq("ys::list_rep_c", asIntLike(R)), L.k, false, L.ty};
		}
		if (!lnum || !rnum) unsup("operator on these types", line, col);
		if (anyF) {
			const char *o = op == TokenType::PLUS ? " + " : op == TokenType::MINUS ? " - " : " * ";
			return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) {
				Em la{a, L.k, L.big}, ra{c, R.k, R.big};
				return "(" + asDouble(la) + o + asDouble(ra) + ")";
			}), K::F};
		} else {
			if (intModeOn(L, R, lt, rt)) { // --int-overflow=raise|wrap: native 64-bit arithmetic, no bigint
				std::string nm = std::string(gIntOverflow == 1 ? "ys::r" : "ys::w") + (op == TokenType::PLUS ? "add" : op == TokenType::MINUS ? "sub" : "mul");
				return Em{seq(L.c, "long long", R.c, "long long", [&](std::string a, std::string c) { return nm + "(" + a + ", " + c + (gIntOverflow == 1 ? ", " + where : std::string()) + ")"; }), K::I};
			}
			const char *f = op == TokenType::PLUS ? "ys::add" : op == TokenType::MINUS ? "ys::sub" : "ys::mul";
			Em r{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) {
				Em la{a, L.k, L.big}, ra{c, R.k, R.big};
				return std::string(f) + "(" + asIntLike(la) + ", " + asIntLike(ra) + ")";
			}), K::I, true};
			return withFT(r, L, R, op == TokenType::PLUS ? '+' : op == TokenType::MINUS ? '-' : '*', "");
		}
	case TokenType::SLASH:
		if (L.k == K::RG && lt && lt->k == TK::Class && lt->name == "path") { // N3: `path / part` is the VM's own operator
			Em R2 = R;
			return Em{seq(L.c, "ys::V", vOf(R2, line, col), "ys::V", [&](std::string a, std::string c) { return "ys::obj_op(\"__divide__\", " + a + ", " + c + ", " + where + ")"; }), K::RG, false, lt};
		}
		if (!lnum || !rnum) unsup("division of these types", line, col);
		return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) {
			Em la{a, L.k, L.big}, ra{c, R.k, R.big};
			if (anyF && rexpr && divSafe.count(rexpr)) return "(" + asDouble(la) + " / " + asDouble(ra) + ")"; // a guard above leaves the round when |w| is small
			if (anyF) return "ys::divf(" + asDouble(la) + ", " + asDouble(ra) + ", " + where + ")";
			return "ys::divi(" + asIntLike(la) + ", " + asIntLike(ra) + ", " + where + ")";
		}), K::F};
	case TokenType::FLOOR_DIV:
	case TokenType::MOD: {
		if (!lnum || !rnum) unsup("operator on these types", line, col);
		bool isDiv = op == TokenType::FLOOR_DIV;
		if (anyF) {
			if (!isDiv) return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) {
				Em la{a, L.k, L.big}, ra{c, R.k, R.big};
				return "ys::fmodf_(" + asDouble(la) + ", " + asDouble(ra) + ", " + where + ")";
			}), K::F};
			return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) {
				Em la{a, L.k, L.big}, ra{c, R.k, R.big};
				return "ys::ffloor(" + asDouble(la) + ", " + asDouble(ra) + ", " + where + ")";
			}), K::I, true};
		}
		if (intModeOn(L, R, lt, rt)) {
			std::string nm = std::string(gIntOverflow == 1 ? "ys::r" : "ys::w") + (isDiv ? "fdiv" : "mod");
			return Em{seq(L.c, "long long", R.c, "long long", [&](std::string a, std::string c) { return nm + "(" + a + ", " + c + ", " + where + ")"; }), K::I};
		}
		Em r{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) {
			Em la{a, L.k, L.big}, ra{c, R.k, R.big};
			return std::string(isDiv ? "ys::fdiv(" : "ys::mod(") + asIntLike(la) + ", " + asIntLike(ra) + ", " + where + ")";
		}), K::I, true};
		return withFT(r, L, R, isDiv ? '/' : '%', where);
	}
	case TokenType::BITWISE_SHL:
	case TokenType::BITWISE_SHR:
	case TokenType::BITWISE_AND:
	case TokenType::BITWISE_OR:
	case TokenType::BITWISE_XOR: {
		if (!lint || !rint) unsup("bit operator on these types", line, col);
		const char *f = op == TokenType::BITWISE_SHL ? "ys::shl" : op == TokenType::BITWISE_SHR ? "ys::shr" : op == TokenType::BITWISE_AND ? "ys::bit_and" : op == TokenType::BITWISE_OR ? "ys::bit_or" : "ys::bit_xor";
		bool sh = op == TokenType::BITWISE_SHL || op == TokenType::BITWISE_SHR;
		if (L.k == K::I && R.k == K::I && !L.big && !R.big) { // both operands native 64-bit ints: `| & ^` of two int64 is an int64, a right shift by a literal 0..62 too; no overflow, no error to raise
			long long cnt = -1;
			Value fv;
			if (op == TokenType::BITWISE_SHR && rexpr && foldConst(rexpr, fv) && fv.type == ValueType::INT) cnt = fv.iVal;
			if (!sh || (op == TokenType::BITWISE_SHR && cnt >= 0 && cnt <= 62)) {
				const char *sym = op == TokenType::BITWISE_AND ? " & " : op == TokenType::BITWISE_OR ? " | " : op == TokenType::BITWISE_XOR ? " ^ " : " >> ";
				return Em{seq(L.c, "long long", R.c, "long long", [&](std::string a, std::string c) { return "(" + a + sym + c + ")"; }), K::I};
			}
		}
		return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) {
			Em la{a, L.k, L.big}, ra{c, R.k, R.big};
			return std::string(f) + "(" + asIntLike(la) + ", " + asIntLike(ra) + (sh ? ", " + where : std::string()) + ")";
		}), K::I, true};
	}
	case TokenType::POW: {
		if (!lnum || !rnum) unsup("** on these types", line, col);
		if (anyF) {
			return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) {
				Em la{a, L.k, L.big}, ra{c, R.k, R.big};
				if (L.k == K::F) return "ys::powf_(" + asDouble(la) + ", " + asDouble(ra) + ", " + where + ")";
				return "ys::pow_if(" + asIntLike(la) + ", " + asDouble(ra) + ", " + where + ")";
			}), K::F};
		}
		long long e = 0;
		{ // the exponent must be a literal int (`-1` is `0 - 1`: folded as the VM compiler folds it)
			Value fv;
			if (!rexpr || !foldConst(rexpr, fv) || fv.type != ValueType::INT) {
				// LT1: int ** int with an exponent that is not a literal: the checker types it `int | float` (a negative exponent gives a float, an overflow a BigInt): the VM's operator through ys::nbin
				if (L.k != K::I || R.k != K::I || !lt || lt->k != TK::Int || !rt || rt->k != TK::Int) unsup("** with a run-time exponent", line, col);
				auto num = [&](const Em &v) { return v.big ? "ys::Num(" + v.c + ")" : "ys::Num((long long)(" + v.c + "))"; };
				return Em{seq(num(L), "ys::Num", num(R), "ys::Num", [&](std::string x, std::string y) { return "ys::nbin(ys::POW, " + x + ", " + y + ", " + where + ")"; }), K::NM};
			}
			e = fv.iVal;
		}
		if (e >= 0) return Em{"ys::ipow(" + asIntLike(L) + ", " + std::to_string(e) + ", " + where + ")", K::I, true};
		return Em{"ys::powf_(" + asDouble(L) + ", " + std::to_string(e) + ".0, " + where + ")", K::F};
	}
	case TokenType::LT: case TokenType::GT: case TokenType::LTE: case TokenType::GTE: {
		int ci = cmpIdx(op);
		static const char *sym[4] = {" < ", " > ", " <= ", " >= "};
		const char *s = op == TokenType::LT ? sym[0] : op == TokenType::GT ? sym[1] : op == TokenType::LTE ? sym[2] : sym[3];
		static const char *ifn[4] = {"ys::lt", "ys::gt", "ys::le", "ys::ge"};
		const char *fn = op == TokenType::LT ? ifn[0] : op == TokenType::GT ? ifn[1] : op == TokenType::LTE ? ifn[2] : ifn[3];
		if (L.k == K::S && R.k == K::S) { // `c >= "0"`: a letter against a text of one byte, both as numbers
			auto num = [&](const std::string &c, std::string &type) {
				std::string q; size_t n;
				if (isOneStrAt(c)) { type = "char"; return oneCh(c); }
				if (!asStrLit(c, q, n) || n != 1) return std::string();
				type = "";
				return q;
			};
			std::string lch, rch;
			const std::string l = num(L.c, lch), r = num(R.c, rch);
			if (!l.empty() && !r.empty() && (lch == "char" || rch == "char")) {
				auto lit = [](const std::string &q) { return "ys::only_ch(" + q + ")"; };
				if (rch.empty()) return Em{"((unsigned char)" + l + s + lit(r) + ")", K::B};
				if (lch.empty()) return Em{"(" + lit(l) + s + "(unsigned char)" + r + ")", K::B};
				return Em{seq(l, "char", r, "char", [&](std::string a, std::string c) { return "((unsigned char)" + a + s + "(unsigned char)" + c + ")"; }), K::B};
			}
		}
		if (L.k == K::S && R.k == K::S) return Em{seq(L.c, "std::string", R.c, "std::string", [&](std::string a, std::string c) { return "(ys::str_cmp(" + a + ", " + c + ")" + s + "0)"; }), K::B};
		if (L.k == R.k && (L.k == K::LI || L.k == K::LF || L.k == K::LB)) // lessSeq of the VM: element by element, then the length
			return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) {
				return op == TokenType::LT ? "ys::lseq(" + a + ", " + c + ")" : op == TokenType::GT ? "ys::lseq(" + c + ", " + a + ")" : op == TokenType::LTE ? "(!ys::lseq(" + c + ", " + a + "))" : "(!ys::lseq(" + a + ", " + c + "))";
			}), K::B};
		if (!lnum || !rnum) unsup("comparison of these types", line, col);
		if (L.k != K::F && R.k != K::F && (L.big || R.big) && (ftOk(L) || ftOk(R)) && ftOf(L) && ftOf(R)) // native operands: compare in 64 bits unless an overflow happened (ftUse evaluates each operand once, in order; seq would run them as well)
			return Em{ftUse({&L, &R}, [&](const std::vector<std::string> &v) { return "(" + v[0] + s + v[1] + ")"; }, [&](const std::vector<std::string> &g) { return std::string(fn) + "(" + g[0] + ", " + g[1] + ")"; }), K::B};
		return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) {
			Em la{a, L.k, L.big}, ra{c, R.k, R.big};
			if (L.k == K::F && R.k == K::F) return "(" + a + s + c + ")";
			if (L.k == K::F) { return "ys::cmp_fi(" + std::to_string(ci) + ", " + a + ", " + asIntLike(ra) + ")"; }
			if (R.k == K::F) { return "ys::cmp_if(" + std::to_string(ci) + ", " + asIntLike(la) + ", " + c + ")"; }
			if (!L.big && !R.big) return "((long long)(" + a + ")" + s + "(long long)(" + c + "))";
			return std::string(fn) + "(" + asIntLike(la) + ", " + asIntLike(ra) + ")";
		}), K::B};
	}
	case TokenType::EQ: case TokenType::NEQ: {
		auto tr = [&](const std::string &c, const Em &v) { return v.k == K::O ? "((" + c + ") != nullptr)" : truthy(Em{c, v.k, v.big, v.ty}); }; // `==` never calls __to_bool__ (probed)
		bool neq = op == TokenType::NEQ;
		return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) { return "(" + tr(a, L) + (neq ? " != " : " == ") + tr(c, R) + ")"; }), K::B};
	}
	case TokenType::STRICT_EQ: case TokenType::STRICT_NEQ: {
		bool neq = op == TokenType::STRICT_NEQ;
			if ((L.k == K::O || L.k == K::NL) && (R.k == K::O || R.k == K::NL)) {
				return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) {
					std::string r = L.k == K::NL && R.k == K::NL ? "true" : L.k == K::NL ? "((" + c + ") == nullptr)" : R.k == K::NL ? "((" + a + ") == nullptr)" : "ys::oeq(" + a + ", " + c + ")";
					return neq ? "(!" + r + ")" : r;
				}), K::B};
			}
			if (L.k == K::P || R.k == K::P) { // an optional against None, an optional of the same type, or its plain value
				auto kd = [&](const Em &v) { return v.k == K::P ? kindOf(optInner(v.ty)) : v.k; };
				if (L.k == K::NL || R.k == K::NL) {
					return Em{"\001 " + dropOf(L) + "; " + dropOf(R) + "; " + (neq ? "(" : "(!") + "(" + (L.k == K::P ? L.c : R.c) + ").has_value()); })", K::B};
				}
				if (kd(L) != kd(R) || L.big || R.big || !(kd(L) == K::I || kd(L) == K::F || kd(L) == K::B || kd(L) == K::S)) unsup("=== of an optional against this operand", line, col);
				return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) { return "(" + a + (neq ? " != " : " == ") + c + ")"; }), K::B};
			}
			if (L.k == K::LX && R.k == K::LX && L.ty && R.ty && cppT(L.ty) == cppT(R.ty)) {
				const bool fl = fwIsFloat(fxK(L.ty->args[0])); // the VM looks at the identity first: a list with a nan is equal to itself
				return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) { return fl ? std::string(neq ? "(!" : "(") + "ys::leq(" + a + ", " + c + "))" : "(" + a + (neq ? " != " : " == ") + c + ")"; }), K::B};
			}
			if (L.k == K::LO && R.k == K::LO)
				return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) { return std::string(neq ? "(!ys::feq(" : "(ys::feq(") + a + ", " + c + "))"; }), K::B};
			if (L.k == K::RG && lt && lt->k == TK::Class && (lt->name == "path" || lt->name == "permission") && (R.k == K::RG || R.k == K::S || R.k == K::I)) { // N3: the VM's own `__identical__` of Path / Permission (Path === "text" and Permission === 0o600 are true there)
				Em R2 = R;
				return Em{seq(L.c, "ys::V", vOf(R2, line, col), "ys::V", [&](std::string a, std::string c) { return std::string(neq ? "(!ys::as_b(" : "(ys::as_b(") + "ys::obj_op(\"__identical__\", " + a + ", " + c + ", " + where + ")))"; }), K::B};
			}
			if ((L.k == K::RG && R.k == K::NL) || (L.k == K::NL && R.k == K::RG)) { // N6: a VM-held value (`file | None`, ...) against None: the value may be None at run time
				const Em &v = L.k == K::RG ? L : R;
				return Em{"\001 ys::V t_ = " + v.c + "; " + dropOf(L.k == K::RG ? R : L) + "; " + (neq ? "(!" : "(") + "ys::V::is_none(t_)); })", K::B};
			}
			if ((L.k == K::N || L.k == K::NL) && (R.k == K::N || R.k == K::NL)) // a call that returns None against None (`f.close() === None`)
				return Em{"\001 " + dropOf(L) + "; " + dropOf(R) + "; " + (neq ? "false" : "true") + "; })", K::B};
			if (L.k != R.k) // different static types are never identical (`5 === 5.0` is false)
			return Em{"\001 " + dropOf(L) + "; " + dropOf(R) + "; " + (neq ? "true" : "false") + "; })", K::B};
		if (L.k == K::S && R.k == K::S) { // `s[i] === "a"`: a bounds check and a byte compare (A13)
			auto chCmp = [&](const Em &x, const Em &lit, std::string &res) {
				std::string q; size_t n;
				static const char at[] = "ys::str_at1(";
				if (x.c.compare(0, sizeof at - 1, at) != 0 || !asStrLit(lit.c, q, n) || n != 1) return false;
				std::string ch = q.substr(1, q.size() - 2);
				if (ch == "'") ch = "\\'";
				res = std::string("(ys::str_ch(") + x.c.substr(sizeof at - 1) + (neq ? " != '" : " == '") + ch + "')";
				return true;
			};
			std::string res;
			if (chCmp(L, R, res) || chCmp(R, L, res)) return Em{res, K::B};
			// `a[i] === b[j]`: two byte reads and one compare, no string made (the left read runs first, as on the VM; the index errors are the same ones)
			auto wholeAt = [&](const std::string &c) { // c is one `ys::str_at1(...)` call, nothing after it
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
			};
			if (wholeAt(L.c) && wholeAt(R.c)) {
				auto ch = [](const std::string &c) { return "ys::str_ch(" + c.substr(sizeof "ys::str_at1(" - 1); };
				return Em{seq(ch(L.c), "char", ch(R.c), "char", [&](std::string a, std::string c) { return "(" + a + (neq ? " != " : " == ") + c + ")"; }), K::B};
			}
		}
		if (L.k == K::S && R.k == K::S) { // `s === "abc"`: compared with the literal itself, no temporary string
			std::string q; size_t n;
			const bool right = asStrLit(R.c, q, n);
			if ((right || asStrLit(L.c, q, n)) && q.find("\\000") == std::string::npos) return Em{"(" + (right ? L.c : R.c) + (neq ? " != " : " == ") + q + ")", K::B};
		}
		if (L.k == K::I && R.k == K::I && (L.big || R.big) && (ftOk(L) || ftOk(R)) && ftOf(L) && ftOf(R)) // see `<`: ftUse evaluates each operand once
			return Em{ftUse({&L, &R}, [&](const std::vector<std::string> &v) { return "(" + v[0] + (neq ? " != " : " == ") + v[1] + ")"; }, [&](const std::vector<std::string> &g) { return std::string(neq ? "ys::ine(" : "ys::ieq(") + g[0] + ", " + g[1] + ")"; }), K::B};
		return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) {
			if (L.k == K::I && (L.big || R.big)) {
				Em la{a, L.k, L.big}, ra{c, R.k, R.big};
				return std::string(neq ? "ys::ine(" : "ys::ieq(") + asI(la) + ", " + asI(ra) + ")";
			}
			if (L.k == K::FN && R.k == K::FN && L.ty && R.ty && cppT(L.ty) == cppT(R.ty)) return std::string(neq ? "(!ys::feq(" : "(ys::feq(") + a + ", " + c + "))"; // the identity of the function object
			if (L.k == K::G) return std::string(neq ? "(!ys::deq(" : "(ys::deq(") + a + ", " + c + "))";
			if (L.k == K::LF) return std::string(neq ? "(!ys::leq(" : "(ys::leq(") + a + ", " + c + "))";
			if (L.k == K::S || L.k == K::I || L.k == K::F || L.k == K::B || isList(L.k)) return "(" + a + (neq ? " != " : " == ") + c + ")";
			if (L.k == K::RG && R.k == K::RG && L.ty && R.ty && (libClassType(L.ty) || libValT(L.ty)) && cppT(L.ty) == cppT(R.ty)) return std::string(neq ? "(!ys::vm_streq(" : "(ys::vm_streq(") + a + ", " + c + "))"; // two library objects: the VM's own ===
			unsup("=== on this type", line, col);
		}), K::B};
	}
	case TokenType::XOR: case TokenType::NAND: case TokenType::NOR: case TokenType::NXOR: {
		return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) {
			std::string x = truthy(Em{a, L.k, L.big, L.ty}), y = truthy(Em{c, R.k, R.big, R.ty});
			switch (op) {
			case TokenType::XOR: return "(" + x + " != " + y + ")";
			case TokenType::NXOR: return "(" + x + " == " + y + ")";
			case TokenType::NAND: return "(!(" + x + " & " + y + "))"; // both operands are evaluated: no short circuit
			default: return "(!(" + x + " | " + y + "))";
			}
		}), K::B};
	}
	case TokenType::IS_IN: case TokenType::IS_NOT_IN: {
		bool neg = op == TokenType::IS_NOT_IN;
		std::string fn, okeyIn;
		if (R.k == K::D || R.k == K::SE) {
			if ((L.k == K::I || L.k == K::F || L.k == K::B || L.k == K::S) && L.k != kindOf(R.ty->args[0]) && (kindOf(R.ty->args[0]) == K::I || kindOf(R.ty->args[0]) == K::S)) // LT2: a key of another kind is never found (probed: 1.0 in {1}, true in {1}, 1 in {"a"})
				return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) { return "((void)(" + a + "), (void)(" + c + "), " + (neg ? "true" : "false") + ")"; }), K::B};
			if (L.big && L.k == K::I && kindOf(R.ty->args[0]) == K::I && !bigT(R.ty->args[0]) && !objKey(R.ty->args[0]) && !useView && isOrdered(R.ty) == false) { // a key that may have outgrown 64 bits is in no dict / set of ints
				std::string r = seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) { return "ys::has_bigkey(" + a + ", " + c + ")"; });
				return Em{(neg ? "(!" : "(") + r + ")", K::B};
			}
			if (L.big || L.k != kindOf(R.ty->args[0])) unsup("`is in` a dict or set with this key", line, col);
			fn = R.k == K::D ? "ys::dhas_key" : useView ? "ys::vhas" : "ys::shas";
			if (objKey(R.ty->args[0])) { if (!L.ty || cppT(L.ty) != cppT(R.ty->args[0])) unsup("`is in` a set of objects with an object of another class", line, col); okeyIn = cppKey(R.ty->args[0]); }
		} else if (R.k == K::RG && ((L.k == K::I && !L.big) || L.k == K::F)) { // S21: the VM's own test on the RangeObject
			std::string r = seq(L.c, tyOf(L), R.c, "ys::V", [&](std::string a, std::string b) { return "ys::in_range(" + vOf(Em{a, L.k, false}, line, col) + ", " + b + ")"; });
			return Em{(neg ? "(!" : "(") + r + ")", K::B};
		} else if (R.k == K::S && L.k == K::S) fn = "ys::str_has";
		else if (R.k == K::LI && L.k == K::I && !L.big) fn = "ys::list_has<long long>";
		else if (R.k == K::LI && L.k == K::I) fn = "ys::list_has_big";
		else if (R.k == K::LF && L.k == K::F) fn = "ys::list_has<double>";
		else if (R.k == K::G && L.k == kindOf(R.ty->args[0]) && (L.k == K::S || L.k == K::LI || L.k == K::LF || L.k == K::LB || L.k == K::G || (L.k == K::LX && L.ty && cppT(L.ty) == cppT(R.ty->args[0])))) fn = "ys::dhas";
		else if ((L.k == K::I || L.k == K::F || L.k == K::B || L.k == K::S) && (R.k == K::LI || R.k == K::LF || R.k == K::LB || (R.k == K::G && R.ty && !R.ty->args.empty() && kindOf(R.ty->args[0]) == K::S)) &&
			(R.k == K::LI ? K::I : R.k == K::LF ? K::F : R.k == K::LB ? K::B : K::S) != L.k) {
			// LT2: an int in a list of floats (and every other pair of different kinds) is never found: the VM tests the kind as well as the value
			return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) { return "((void)(" + a + "), (void)(" + c + "), " + (neg ? "true" : "false") + ")"; }), K::B};
		}
		else if (R.k == K::LO && L.k == K::O && L.ty && R.ty && cppT(L.ty) == cppT(R.ty->args[0])) fn = "ys::list_has_o"; // 8H
		else if (L.k == K::O && (R.k == K::LI || R.k == K::LF || R.k == K::LB || R.k == K::S)) // LT7: an object (its __missing__ is a plain name) is never in a list of numbers or a string (probed)
			return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) { return "((void)(" + a + "), (void)(" + c + "), " + (neg ? "true" : "false") + ")"; }), K::B};
		else if (R.k == K::RG && R.ty && R.ty->k == TK::Dict && jsonT(R.ty) && (L.k == K::S || (L.k == K::I && !L.big))) { // `k is in d` of a dict[str, json]: the VM's own has_key on the dict it holds
			std::string r = seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string b) { return "[&]() { ys::V dv_ = " + b + "; return ys::as_b(ys::call_method(dv_, \"has_key\", {" + vOf(Em{a, L.k, false}, line, col) + "}, " + std::to_string(line) + ", " + std::to_string(col) + ")); }()"; });
			return Em{(neg ? "(!" : "(") + r + ")", K::B};
		}
		else unsup("`is in` on these types", line, col);
		if (fn == "ys::dhas" && L.k == K::S && rexpr && rexpr->type == ExprType::LIST && !getenv("YS_NO_PROOFS")) { // `op is in ["+", "-"]`: compared one by one, no list
			std::string lits;
			auto &els = static_cast<ListExpr *>(rexpr)->elements;
			bool plain = !els.empty() && els.size() <= 8;
			for (Expr *x : els) { plain = plain && x->type == ExprType::STRING && static_cast<StringExpr *>(x)->val.size() < 64; if (plain) lits += ", " + quote(static_cast<StringExpr *>(x)->val); }
			std::string set; // texts of one byte each: a letter is looked up in them like in `c is in "+-"`
			for (Expr *x : els) if (plain && static_cast<StringExpr *>(x)->val.size() == 1) set += static_cast<StringExpr *>(x)->val;
			if (plain && set.size() == els.size() && isOneStrAt(L.c)) return Em{(neg ? "(!" : "(") + ("ys::str_has(" + oneCh(L.c) + ", " + quote(set)) + "))", K::B};
			if (plain) return Em{(neg ? "(!" : "(") + ("ys::str_in(" + L.c + lits) + "))", K::B};
		}
		// D149: a list / set literal of plain constants is a temporary nobody can observe: built once into a function-local static (no heap allocation per test)
		if (rexpr && (rexpr->type == ExprType::LIST || rexpr->type == ExprType::SET) && R.k != K::D && R.k != K::S && !R.c.empty() && R.c[0] != '\001' && !getenv("YS_NO_PROOFS")) {
			bool plain = plainConstLit(rexpr);
			if (plain) R.c = hoistStatic(R.c);
		} else if (rexpr && rexpr->type == ExprType::VAR && R.k != K::D && R.k != K::S && !getenv("YS_NO_PROOFS")) { // D154: a `let const` local bound to plain constants: const forbids rebinding and writes, so the same static
			VarInfo *cv = find(static_cast<VarExpr *>(rexpr)->name);
			if (cv && !cv->constLit.empty() && cv->k == R.k && cv->cpp == R.c) R.c = hoistStatic(cv->constLit);
		}
		size_t n = 0;
		if (std::string q; fn == "ys::str_has" && L.c[0] != '\001' && asStrLit(R.c, q, n)) return Em{(neg ? "(!" : "(") + ("ys::str_has(" + (isOneStrAt(L.c) ? oneCh(L.c) : L.c) + ", " + q + "))"), K::B};
		std::string r = seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string b) { return fn + "(" + (okeyIn.empty() ? a : okeyIn + "(" + a + ")") + ", " + b + ")"; });
		return Em{(neg ? "(!" : "(") + r + ")", K::B};
	}
	default: unsup("operator", line, col);
	}
}

// ------------------------------------------------------------------------------------------------ the rest of the emitter
bool reassigns(const std::vector<Stmt *> &body, const std::string &name, const std::set<Stmt *> *skip) {
	bool r = false;
	auto root = [&](Expr *e) { return e && e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == name; };
	Emitter::visitStmts(body, [&](Stmt *s) {
		if (s->type == StmtType::ASSIGN && root(static_cast<AssignStmt *>(s)->target) && !(skip && skip->count(s))) r = true;
		if (s->type == StmtType::MULTI_ASSIGN)
			for (auto *t : static_cast<MultiAssignStmt *>(s)->targets) if (root(t)) r = true;
	}, [&](Expr *x) {
		if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF && root(static_cast<OwnershipExpr *>(x)->expr)) r = true;
		if (x->type == ExprType::INC_DEC && root(static_cast<IncDecExpr *>(x)->expr)) r = true; // `i++` moves the variable too
		if (x->type == ExprType::CALL) {
			auto *c = static_cast<CallExpr *>(x);
			if (c->res && c->res->decl)
				for (size_t i = 0; i < c->args.size() && i < c->res->decl->params.size(); i++)
					if (c->res->decl->params[i].mode == CopyMode::REF && root(c->args[i])) r = true;
		}
	});
	if (Emitter::capWritten(body).count(name)) r = true; // a closure holding `@name` writes it when it runs
	return r;
}

// a loop over a list whose body only reads: the variable can name the element itself instead of holding a copy of it (a string, a list). Nothing in the body may change
// any collection or string in place, bind a name, call user code (it could change the list), or define a closure.
bool readOnlyBody(const std::vector<Stmt *> &body) {
	static const std::set<std::string> pure = {"length", "println", "print", "eprintln", "eprint", "string", "int", "float", "abs", "min", "max"};
	bool ok = true;
	Emitter::visitStmts(body, [&](Stmt *s) {
		switch (s->type) {
		case StmtType::ASSIGN: if (static_cast<AssignStmt *>(s)->target->type != ExprType::VAR) ok = false; break;
		case StmtType::FOR_EACH: for (bool r : static_cast<ForEachStmt *>(s)->isRef) if (r) ok = false; break; // a `for @v` loop writes the list through v
		case StmtType::EXPR: case StmtType::IF: case StmtType::LET: case StmtType::WHILE: case StmtType::BREAK: case StmtType::CONTINUE: case StmtType::FOR: break;
		default: ok = false; break;
		}
	}, [&](Expr *x) {
		switch (x->type) {
		case ExprType::VAR: case ExprType::NUMBER: case ExprType::BOOL: case ExprType::STRING: case ExprType::BINARY: case ExprType::INDEX: case ExprType::TERNARY: case ExprType::FSTRING: break;
		case ExprType::CALL: {
			auto *c = static_cast<CallExpr *>(x);
			if (!(c->res && c->res->kind == Resolved::Builtin && pure.count(c->res->name))) ok = false;
			break;
		}
		default: ok = false; break;
		}
	});
	return ok;
}

// `x++` / `++x` / `x--` / `--x` on an object (LT3): the VM calls __increment__ / __decrement__ and stores what it returns into the place (a None result keeps the object);
// the postfix value is a deep copy taken before the call, the prefix value is the place afterwards (probed: ch10/inc2).
Em Emitter::incObj(IncDecExpr *inc, bool value) {
	Expr *t = inc->expr;
	if (!t->sty || t->sty->k != TK::Class || kindOf(t->sty) != K::O) unsup("++/-- on this object", inc->line, inc->col);
	FnInfo *fi = dunderOn(t->sty, inc->isIncrement ? "__increment__" : "__decrement__");
	if (!fi) unsup("++/-- on an object whose class has no __increment__/__decrement__", inc->line, inc->col);
	if (!simpleObj(t) || !(t->type == ExprType::VAR || t->type == ExprType::INDEX)) unsup("++ through a computed object", inc->line, inc->col);
	if (t->type == ExprType::INDEX && kindOf(static_cast<IndexExpr *>(t)->base->sty) != K::LO) unsup("++ on an element of this collection", inc->line, inc->col);
	const bool rebind = fi->ret == K::O;
	if (rebind && (!fi->retTy || cppT(fi->retTy) != cppT(t->sty))) unsup("__increment__ / __decrement__ that does not return its own class", inc->line, inc->col);
	if (!rebind && fi->ret != K::N) unsup("__increment__ / __decrement__ with this result", inc->line, inc->col);
	Em call = bindCall(*fi, {}, inc->line, inc->col, objRef(t), fi->cpp, fi->ret);
	std::string place;
	if (t->type == ExprType::VAR) place = ex(t).c;
	else {
		auto *ix = static_cast<IndexExpr *>(t);
		Em idx = ex(ix->index);
		if (idx.k != K::I || idx.big) unsup("++ on an element with this index", inc->line, inc->col);
		place = "ys::at_w(" + ex(ix->base).c + ", " + idx.c + ", " + loc(ix) + ")";
	}
	std::string st = rebind ? place + " = " + call.c + ";" : "(void)" + call.c + ";";
	if (!value) return Em{"\001 " + st + " 0; })", K::N};
	if (inc->isPrefix) return Em{"\001 " + st + " " + place + "; })", K::O, false, t->sty};
	std::string o = tmp();
	const bool hooked = dunderOn(t->sty, "__clone__") != nullptr;
	return Em{"\001 auto " + o + " = " + (hooked ? "ys_plain_" + t->sty->name + "(" + place + ")" : "ys::dp(" + place + ")") + "; " + st + " " + o + "; })", K::O, false, t->sty};
}

// ---------------------------------------------------------------------------------------------------- tuples that hold lists (LT3)
// The VM's own tuple in a ys::V. A plain tuple's elements are const (a mutating method raises ConstError), a `$` copy's are not (probed: every tuple that was not made by `$` is const).
// The lists inside are fresh (a literal, a `$x`), or a variable the function never changes (so sharing it with the tuple cannot be seen).
Em Emitter::tlLit(TupleExpr *t) {
	TypeP ty = t->sty;
	if (t->elements.size() != ty->args.size()) unsup("tuple literal of type " + ty->str(), t->line, t->col);
	std::string pre, parts;
	std::map<std::string, std::string> shared;
	for (size_t i = 0; i < t->elements.size(); i++) {
		Expr *x = t->elements[i];
		TypeP et = ty->args[i];
		Em e = ex(x);
		std::string v;
		if (et->k == TK::List) {
			if (e.k != kindOf(et)) unsup("list element of another type in a tuple", x->line, x->col);
			if (x->type == ExprType::VAR) {
				const std::string &n = static_cast<VarExpr *>(x)->name;
				VarInfo *vi = find(n);
				if (!cur || !cur->f || !vi || vi->boxed || vi->isAlias || vi->global) unsup("a list variable put in a tuple that the function also changes (the VM shares the list)", x->line, x->col);
				if (mutatedNames(cur->f->body).count(n)) {
					if (!isList(e.k)) unsup("a list of this type put in a tuple, and changed later (the VM shares the list)", x->line, x->col);
					if (!tlLetOk || vi->dyn || vi->eref || !tlUsesOk(tlLetName, n, cur->f->body)) unsup("a list variable put in a tuple that the function also changes (the VM shares the list)", x->line, x->col);
					tlPend.push_back({i, rawEm.count(x) ? vi->cpp : e.c}); // (read at every later use of the tuple: by the name of the variable, not by a temporary of this expression)
				}
				auto it = shared.find(n);
				if (it == shared.end()) { std::string tv = tmp(); pre += "ys::V " + tv + " = " + vOf(e, x->line, x->col) + "; "; it = shared.emplace(n, tv).first; }
				v = it->second;
			} else if (x->type == ExprType::LIST || (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::DEEP)) v = vOf(e, x->line, x->col);
			else unsup("list element of this form in a tuple", x->line, x->col);
		} else if (et->k == TK::Dict && e.k == K::D && (x->type == ExprType::DICT || (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::DEEP))) { // 8L: a fresh dict of scalars in the tuple (the VM's tuple holds the dict itself; nothing else can reach it)
			v = "ys::vof(" + e.c + ")";
		} else {
			if (!(e.k == K::I || e.k == K::F || e.k == K::B || e.k == K::S) || e.k != kindOf(et)) unsup("tuple element of this type", x->line, x->col);
			v = vOf(e, x->line, x->col);
		}
		parts += (i ? ", " : "") + v;
	}
	return Em{"\001 " + pre + "ys::tl_new({" + parts + "}, true); })", K::TL, false, ty};
}

// 8H: the tuple `t` shares the list variable `list` that the function changes: it is read through a copy of the variables (tl_sync), so it may only be used where a read happens at
// once (println / print, `$t`, an operator, an index, `let u = t`); the list variable is never rebound, and no lambda or nested function can run later
bool Emitter::tlUsesOk(const std::string &t, const std::string &list, const std::vector<Stmt *> &body) {
	std::set<std::string> names{t};
	bool ok = true;
	for (bool grew = true; grew;) { // `let u = t` and its aliases
		grew = false;
		visitStmts(body, [&](Stmt *st) { if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->value && static_cast<LetStmt *>(st)->value->type == ExprType::VAR && names.count(static_cast<VarExpr *>(static_cast<LetStmt *>(st)->value)->name) && names.insert(static_cast<LetStmt *>(st)->name).second) grew = true; }, [](Expr *) {});
	}
	std::set<Expr *> allowed;
	size_t total = 0, listLets = 0;
	auto isT = [&](Expr *x) { return x && x->type == ExprType::VAR && names.count(static_cast<VarExpr *>(x)->name); };
	visitStmts(body, [&](Stmt *st) {
		if (st->type == StmtType::LET && isT(static_cast<LetStmt *>(st)->value)) allowed.insert(static_cast<LetStmt *>(st)->value);
		else if (st->type == StmtType::ASSIGN && static_cast<AssignStmt *>(st)->target->type == ExprType::VAR && (static_cast<VarExpr *>(static_cast<AssignStmt *>(st)->target)->name == list || names.count(static_cast<VarExpr *>(static_cast<AssignStmt *>(st)->target)->name))) ok = false;
		else if (st->type == StmtType::MULTI_ASSIGN || st->type == StmtType::FUNC || st->type == StmtType::DELETE) ok = false;
		else if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->name == list && ++listLets > 1) ok = false; // (a second `let` of the name: another variable)
	}, [&](Expr *x) {
		if (x->type == ExprType::CALL) { auto *c = static_cast<CallExpr *>(x); if (isPrintFn(c->name)) for (Expr *a : c->args) if (isT(a)) allowed.insert(a); }
		else if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::DEEP && isT(static_cast<OwnershipExpr *>(x)->expr)) allowed.insert(static_cast<OwnershipExpr *>(x)->expr);
		else if (x->type == ExprType::BINARY && !static_cast<BinExpr *>(x)->unary) { auto *b = static_cast<BinExpr *>(x); if (isT(b->left)) allowed.insert(b->left); if (isT(b->right)) allowed.insert(b->right); }
		else if (x->type == ExprType::INDEX && isT(static_cast<IndexExpr *>(x)->base)) allowed.insert(static_cast<IndexExpr *>(x)->base);
		else if (x->type == ExprType::LAMBDA) ok = false;
		if (isT(x)) total++;
	});
	return ok && total == allowed.size();
}

// may `x` be an element of a returned tuple? A list, dict or set must be the tuple's alone when the function has returned: a fresh one, or a variable of the function that nothing else holds (isVar)
bool Emitter::tupOwned(Expr *x, bool &isVar) {
	K k = kindOf(x->sty);
	if (!(isList(k) || k == K::G || k == K::LX || k == K::D || k == K::SE)) return true;
	if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF) return false;
	if (k == K::D || k == K::SE ? freshContExpr(x) : freshListExpr(x)) return true;
	if (x->type != ExprType::VAR || !cur || !cur->f) return false;
	const std::string &n = static_cast<VarExpr *>(x)->name;
	VarInfo *vi = find(n);
	if (!vi || vi->global || vi->boxed || vi->isAlias || vi->dyn || vi->capBoxed || vi->viaRef) return false;
	int lets = 0;
	bool bad = false;
	for (auto &p : cur->f->params) if (p.name == n) { lets++; bad = p.mode == CopyMode::REF || p.isVariadic || p.isKwargs; }
	visitStmts(cur->f->body, [&](Stmt *st) {
		if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->name == n) { auto *l = static_cast<LetStmt *>(st); lets++; if (l->value && l->value->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(l->value)->mode == CopyMode::REF) bad = true; }
		else if (st->type == StmtType::MULTI_LET) { for (auto &m : static_cast<MultiLetStmt *>(st)->names) if (m == n) { lets++; if (!static_cast<MultiLetStmt *>(st)->unpack) bad = true; } }
		else if (st->type == StmtType::FUNC) bad = true;
	}, [&](Expr *y) { if (y->type == ExprType::LAMBDA) bad = true; });
	return isVar = lets == 1 && !bad;
}

// The value of a `return` in a function with a K::TR result
std::string Emitter::tupReturn(Expr *v, int line, int col) {
	const std::string T = tupResCpp(cur->retTy);
	if (!fins.empty()) unsup("return of a tuple that holds lists inside try with finally", line, col);
	if (v->type == ExprType::TERNARY) { auto *t = static_cast<TernaryExpr *>(v); std::string c = condOf(t->condition); return "(" + c + " ? " + tupReturn(t->trueBranch, line, col) + " : " + tupReturn(t->falseBranch, line, col) + ")"; }
	if (tupResCpp(v->sty) != T || !(v->type == ExprType::TUPLE || v->type == ExprType::CALL || v->type == ExprType::METHOD_CALL)) unsup("return of this value as " + cur->retTy->str(), line, col);
	std::set<std::string> seen;
	if (v->type == ExprType::TUPLE)
		for (Expr *x : static_cast<TupleExpr *>(v)->elements) { bool var = false; if (tupOwned(x, var) && var && !seen.insert(static_cast<VarExpr *>(x)->name).second) unsup("one list twice in a returned tuple (the VM shares it)", line, col); }
	trWant.insert(v);
	Em e = ex(v);
	if (e.k != K::TR) unsup("return of this value as " + cur->retTy->str(), line, col);
	return e.c;
}

Em Emitter::tlMutCall(MethodCallExpr *m) { // `t[i].append(x)`: the VM's method on the list inside the tuple (ConstError when the tuple is plain)
	auto *ix = static_cast<IndexExpr *>(m->object);
	Expr *ie = ix->index;
	if (ix->base->type != ExprType::VAR || ie->type != ExprType::NUMBER || static_cast<NumberExpr *>(ie)->isFloat || static_cast<NumberExpr *>(ie)->val < 0 || static_cast<NumberExpr *>(ie)->val >= (double)ix->base->sty->args.size()) unsup("in-place method on an element of this tuple expression", m->line, m->col);
	if (m != discardExpr) unsup("in-place method on a tuple element whose result is used", m->line, m->col);
	VarInfo *vi = find(static_cast<VarExpr *>(ix->base)->name);
	if (!vi || vi->k != K::TL) unsup("in-place method on an element of this tuple", m->line, m->col);
	if (ix->base->sty->args[(size_t)static_cast<NumberExpr *>(ie)->val]->k != TK::List) unsup("in-place method on a tuple element that is not a list", m->line, m->col);
	std::string list;
	for (size_t i = 0; i < m->args.size(); i++) {
		if (!vecPure(m->args[i])) unsup("in-place method with a call in its argument", m->line, m->col);
		list += (i ? ", " : "") + vOf(ex(m->args[i]), m->line, m->col);
	}
	return Em{"((void)ys::tl_call(" + vi->cpp + ", " + std::to_string((size_t)static_cast<NumberExpr *>(ie)->val) + ", " + quote(m->method) + ", {" + list + "}, " + loc(m) + "))", K::N};
}

Em Emitter::tlBinary(BinExpr *b) {
	const TokenType op = b->op;
	if (!vecPure(b->left) || !vecPure(b->right)) unsup("operator on a tuple with a call in an operand", b->line, b->col);
	Em L = ex(b->left), R = ex(b->right);
	if (op == TokenType::IS_IN || op == TokenType::IS_NOT_IN) {
		if (R.k != K::TL || L.k == K::TL || !(L.k == K::I || L.k == K::F || L.k == K::B || L.k == K::S || L.k == K::LI || L.k == K::LF || L.k == K::LB)) unsup("`is in` a tuple that holds lists with this left operand", b->line, b->col);
		std::string r = "ys::tl_has(" + vOf(L, b->line, b->col) + ", " + R.c + ")";
		return Em{op == TokenType::IS_IN ? r : "(!" + r + ")", K::B};
	}
	if (op == TokenType::EQ || op == TokenType::NEQ || op == TokenType::STRICT_EQ || op == TokenType::STRICT_NEQ) {
		if (L.k != K::TL || R.k != K::TL || cppT(L.ty) != cppT(R.ty) || L.ty->str() != R.ty->str()) unsup("comparison of a tuple that holds lists with another type", b->line, b->col);
		return Em{"ys::as_b(ys::vec_vcall(" + std::to_string((int)op) + ", " + L.c + ", " + R.c + ", " + loc(b) + "))", K::B};
	}
	unsup("operator on a tuple that holds lists", b->line, b->col);
}

// ---------------------------------------------------------------------------------------------------- vectors (LT3, docs/strict-mode-log-lt3.md)
// A vector is the VM's own VectorObject in a ys::Vec: every operator and method runs in the VM. The checker's element type is trusted only for a vector that is
// built from values of one kind (isMixed says when it is not); a bind copies (`let b := a` makes a new object, probed), which is what the C++ copy of a Vec does.
Em Emitter::vecLit(VectorExpr *v) {
	TypeP target = vecTarget;
	vecTarget = nullptr;
	if (v->sty && v->sty->k == TK::Invalid && v->elements.empty()) { // `1 is in <>`: the checker has no element type for it; only printed, measured and searched
		mixedVec.insert(v);
		return Em{"ys::vec_new({})", K::VC, false, v->sty};
	}
	if (!v->sty || kindOf(v->sty) != K::VC) unsup("vector literal of this type", v->line, v->col);
	std::vector<Em> es;
	bool allI = true, allF = true;
	for (Expr *x : v->elements) {
		Em e = ex(x);
		if (e.k != K::I && e.k != K::F) unsup("vector element of this type", x->line, x->col);
		allI = allI && e.k == K::I;
		allF = allF && e.k == K::F;
		es.push_back(e);
	}
	char want = 0;
	if (target && target->k == TK::Vector && kindOf(target) == K::VC) want = vecChar(target);
	bool mixed = es.empty() || (!want && !allI && !allF);
	std::string parts;
	for (size_t i = 0; i < es.size(); i++) parts += (i ? ", " : "") + vecElemV(es[i], want, v->elements[i]->line, v->elements[i]->col);
	if (mixed) mixedVec.insert(v);
	return Em{"ys::vec_new({" + parts + "})", K::VC, false, v->sty};
}

Em Emitter::vecCall(CallExpr *c) { // the constructor of the Vector library: `vector(1, 2)`; no argument gives three float zeros
	if (kindOf(c->sty) != K::VC) unsup("vector of this type", c->line, c->col);
	if (c->args.empty()) return Em{"ys::vec_new({ys::V::f(0.0), ys::V::f(0.0), ys::V::f(0.0)})", K::VC, false, c->sty};
	std::vector<Em> es;
	bool allI = true, allF = true;
	for (Expr *x : c->args) {
		Em e = ex(x);
		if (e.k != K::I && e.k != K::F) unsup("vector element of this type", x->line, x->col);
		allI = allI && e.k == K::I;
		allF = allF && e.k == K::F;
		es.push_back(e);
	}
	std::string parts;
	for (size_t i = 0; i < es.size(); i++) parts += (i ? ", " : "") + vecElemV(es[i], 0, c->args[i]->line, c->args[i]->col);
	if (!allI && !allF) mixedVec.insert(c);
	return Em{"ys::vec_new({" + parts + "})", K::VC, false, c->sty};
}

Em Emitter::vecBinary(BinExpr *b) {
	if (!vecPure(b->left) || !vecPure(b->right)) unsup("operator on a vector with a call in an operand", b->line, b->col);
	Em L = ex(b->left), R = ex(b->right);
	if (!orderSeen({b->left, b->right})) return vecOp(b, L, R);
	const std::string l = tmp(), r = tmp(), pre = "\001 const auto &" + l + " = " + L.c + "; const auto &" + r + " = " + R.c + "; ";
	L.c = l;
	R.c = r;
	Em v = vecOp(b, L, R);
	v.c = pre + v.c + "; })";
	return v;
}

Em Emitter::vecOp(BinExpr *b, const Em &L, const Em &R) {
	const TokenType op = b->op;
	const std::string where = loc(b);
	const bool lv = L.k == K::VC, rv = R.k == K::VC;
	auto num = [](const Em &e) { return e.k == K::I || e.k == K::F; };
	auto arg = [&](const Em &e) { return e.k == K::VC ? "(" + e.c + ").v" : vOf(e, b->line, b->col); };
	if (op == TokenType::IS_IN || op == TokenType::IS_NOT_IN) { // the element kinds do not matter: the VM's own search
		if (!rv || lv || !num(L)) unsup("`is in` a vector with this left operand", b->line, b->col);
		std::string r = "ys::vec_has(" + arg(L) + ", " + R.c + ")";
		return Em{op == TokenType::IS_IN ? r : "(!" + r + ")", K::B};
	}
	if (lv) noMixed(b->left);
	if (rv) noMixed(b->right);
	if (!lv && !num(L)) unsup("operand of a vector operator", b->line, b->col);
	if (!rv && !num(R)) unsup("operand of a vector operator", b->line, b->col);
	std::string call = "ys::vec_vcall(" + std::to_string((int)op) + ", " + arg(L) + ", " + arg(R) + ", " + where + ")";
	auto sameElem = [&](char c) { if (kindOf(b->sty) != K::VC || vecChar(b->sty) != c) unsup("vector result whose element type the checker states differently (the VM's is " + std::string(c == 'I' ? "int" : "float") + ")", b->line, b->col); };
	auto ch = [&](const Em &e) { return e.k == K::VC ? vecChar(e.ty) : e.k == K::I ? 'I' : 'F'; };
	switch (op) {
	case TokenType::EQ: case TokenType::NEQ: case TokenType::STRICT_EQ: case TokenType::STRICT_NEQ:
		if (!(lv && rv)) unsup("comparison of a vector with a number", b->line, b->col);
		return Em{"ys::as_b(" + call + ")", K::B};
	case TokenType::LT: case TokenType::LTE: case TokenType::GT: case TokenType::GTE:
		if (!(lv && rv)) unsup("comparison of a vector with a number", b->line, b->col);
		return Em{"ys::vec_ord(" + std::to_string(op == TokenType::LT ? 0 : op == TokenType::LTE ? 1 : op == TokenType::GT ? 2 : 3) + ", " + arg(L) + ", " + arg(R) + ", " + where + ")", K::B};
	case TokenType::PLUS: case TokenType::MINUS:
		if (!(lv && rv)) unsup("vector plus a number", b->line, b->col);
		sameElem(ch(L) == 'I' && ch(R) == 'I' ? 'I' : 'F');
		return Em{"ys::Vec(" + call + ")", K::VC, false, b->sty};
	case TokenType::STAR:
		if (lv && rv) { // the dot product: a number (int for two int vectors), computed by the VM
			K pk = kindOf(b->sty);
			if (!((pk == K::I && ch(L) == 'I' && ch(R) == 'I') || (pk == K::F && !(ch(L) == 'I' && ch(R) == 'I'))) || bigT(b->sty)) unsup("product of two vectors whose result type the checker states differently", b->line, b->col);
			return fromV(call, b->sty, b->line, b->col);
		}
		if (lv == rv) unsup("product of two vectors", b->line, b->col);
		sameElem(ch(L) == 'I' && ch(R) == 'I' ? 'I' : 'F');
		return Em{"ys::Vec(" + call + ")", K::VC, false, b->sty};
	case TokenType::SLASH:
		if (!(lv && !rv)) unsup("division of this kind", b->line, b->col);
		sameElem('F');
		return Em{"ys::Vec(" + call + ")", K::VC, false, b->sty};
	default: unsup("operator on a vector", b->line, b->col);
	}
}

Em Emitter::vecMethod(MethodCallExpr *m, const Em &recv) {
	const std::string &mn = m->method;
	const std::string where = loc(m);
	const bool mut = mn == "vector_reversal" || mn == "expand" || mn == "shrink";
	const bool one = mn == "dot" || mn == "cross" || mn == "projectOnto" || mn == "expand" || mn == "shrink";
	if ((mn == "select" || mn == "reject" || mn == "map" || mn == "All_Of" || mn == "Any_Of" || mn == "None_Of" || mn == "One_Of") && m->args.size() == 1) { // 8H: the VM's own method with a function value (a lambda or a function; it runs in the VM's loop, in order)
		if (!vecPure(m->object)) unsup("vector method on a receiver with a call", m->line, m->col);
		noMixed(m->object);
		Em f = ex(m->args[0]);
		if (f.k != K::FN) unsup("vector method argument of this type", m->line, m->col);
		K rk = kindOf(m->sty);
		if (!(mn == "map" ? (rk == K::VC || rk == K::G) : (mn == "select" || mn == "reject") ? rk == K::VC : rk == K::B)) unsup("vector method " + mn + " with this result", m->line, m->col);
		std::string r = tmp();
		std::string call = "\001 ys::V " + r + " = (" + recv.c + ").v; ys::call_method(" + r + ", " + quote(mn) + ", {" + vOf(f, m->line, m->col) + "}, " + where + "); })";
		if (rk == K::VC) { if (mn == "map" && vecChar(m->sty) == 'F') unsup("vector map with a float result", m->line, m->col); return Em{"ys::Vec(" + call + ")", K::VC, false, m->sty}; }
		return fromV(call, m->sty, m->line, m->col);
	}
	if (!(mut || one || mn == "dimension" || mn == "magnitude" || mn == "unitVec")) unsup("vector method " + mn, m->line, m->col);
	if (m->args.size() != (one ? 1u : 0u)) unsup("vector method with another number of arguments", m->line, m->col);
	if (!vecPure(m->object)) unsup("vector method on a receiver with a call", m->line, m->col);
	if (mn != "dimension") noMixed(m->object);
	std::string list;
	for (Expr *x : m->args) {
		if (!vecPure(x)) unsup("vector method with a call in its argument", m->line, m->col);
		Em a = ex(x);
		if (mn == "expand" || mn == "shrink") {
			if (a.k != K::I || a.big) unsup("vector method argument of this type", m->line, m->col);
			list = "ys::V::i(" + a.c + ")";
		} else {
			if (a.k != K::VC) unsup("vector method argument of this type", m->line, m->col);
			noMixed(x);
			list = "(" + a.c + ").v";
		}
	}
	if (mut) {
		if (m != discardExpr && m != printArg) unsup("in-place vector method whose result is used", m->line, m->col); // (a bind of the result is the receiver itself in the VM)
		if (m == printArg) { // 8H: the printed result is the receiver after the change
			if (m->object->type == ExprType::VAR && printSiblings)
				for (Expr *o : *printSiblings) if (o != m) visit(o, [&](Expr *x) { if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == static_cast<VarExpr *>(m->object)->name) unsup("in-place vector method whose result is printed next to its receiver (the VM prints the one changed object)", m->line, m->col); });
			std::string t = tmp();
			if (m->object->type == ExprType::VAR) return Em{"\001 ys::call_method((" + recv.c + ").v, " + quote(mn) + ", {" + list + "}, " + where + "); " + recv.c + "; })", K::VC, false, m->sty};
			return Em{"\001 ys::Vec " + t + " = " + recv.c + "; ys::call_method(" + t + ".v, " + quote(mn) + ", {" + list + "}, " + where + "); " + t + "; })", K::VC, false, m->sty};
		}
		if (m->object->type == ExprType::VAR) return Em{"((void)ys::call_method((" + recv.c + ").v, " + quote(mn) + ", {" + list + "}, " + where + "))", K::N};
		std::string t = tmp();
		return Em{"((void)\001 ys::Vec " + t + " = " + recv.c + "; ys::call_method(" + t + ".v, " + quote(mn) + ", {" + list + "}, " + where + "); }))", K::N};
	}
	std::string r = tmp();
	std::string call = "\001 ys::V " + r + " = (" + recv.c + ").v; ys::call_method(" + r + ", " + quote(mn) + ", {" + list + "}, " + where + "); })";
	if (mn == "cross") { // two dimensions give a scalar, three a vector; the checker says vector: only the printed form is taken
		if (m != printArg) unsup("cross() outside println (a 2D cross product is a scalar, the checker types a vector)", m->line, m->col);
		return Em{"ys::V::str(" + call + ")", K::S};
	}
	if (mn == "unitVec" || mn == "projectOnto") {
		if (kindOf(m->sty) != K::VC || vecChar(m->sty) != 'F') unsup("vector result of this type", m->line, m->col);
		return Em{"ys::Vec(" + call + ")", K::VC, false, m->sty};
	}
	if (mn == "dot" && kindOf(m->sty) == K::F && vecChar(m->object->sty) == 'I' && vecChar(m->args[0]->sty) == 'I') unsup("dot product typed float of two int vectors", m->line, m->col);
	if (mn == "dot" && kindOf(m->sty) == K::I && !(vecChar(m->object->sty) == 'I' && vecChar(m->args[0]->sty) == 'I')) unsup("dot product typed int of float vectors", m->line, m->col);
	if (mn == "dot" || mn == "dimension" || mn == "magnitude") return fromV(call, m->sty, m->line, m->col);
	unsup("vector method " + mn, m->line, m->col);
}

} // namespace ysemit
