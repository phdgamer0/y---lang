// Generics version 1: see src/strict_generic.hpp and docs/generics.md.
#include "strict_generic.hpp"
#include "strict_internal.hpp"
#include "ylang/parser.hpp"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <set>

namespace {
struct State {
	std::map<std::string, GenericDecl> decls;
	std::vector<std::string> order;					  // generic names in program order
	std::map<std::string, GenInst> byName;
	std::map<std::string, std::string> byKey;		  // key -> instance name
	std::map<std::string, std::vector<std::string>> perGeneric; // generic -> instance names in creation order
	struct Pend { std::string generic, key, ikey, name; std::vector<TypeP> args; };
	std::vector<Pend> pend;
	std::set<std::string> usedNames;
	bool seen = false;
};
State &S() {
	static State s;
	return s;
}
std::string mangle(const std::string &key) {
	std::string r;
	bool sep = false;
	for (char c : key) {
		if (std::isalnum((unsigned char)c) || c == '_') {
			if (sep && !r.empty()) r += '_';
			sep = false;
			r += c;
		} else
			sep = true;
	}
	return r;
}
std::shared_ptr<TypeSpec> mkSpec(ValueType b) {
	auto t = std::make_shared<TypeSpec>();
	t->base = b;
	return t;
}
// a type as a written type: the bound of a type parameter when an instance is parsed
std::shared_ptr<TypeSpec> specOf(TypeP t) {
	switch (t->k) {
	case TK::Var: {
		auto s = mkSpec(ValueType::NOTYPE);
		s->tvar = t->name;
		if (!t->args.empty()) { // a constrained parameter keeps its constraint
			auto b = std::make_shared<TypeSpec>();
			if (t->args.size() == 1) b = specOf(t->args[0]);
			else
				for (TypeP a : t->args) b->alts.push_back(specOf(a));
			s->tbound = b;
		}
		return s;
	}
	case TK::List: case TK::Set: case TK::Vector: {
		if (!gen::hasVar(t)) break;
		auto s = mkSpec(t->k == TK::List ? ValueType::LIST : t->k == TK::Set ? ValueType::SET : ValueType::VECTOR);
		s->args.push_back(specOf(t->args[0]));
		return s;
	}
	case TK::Dict: case TK::Pair: {
		if (!gen::hasVar(t)) break;
		auto s = mkSpec(t->k == TK::Dict ? ValueType::DICT : ValueType::PAIRED);
		s->args.push_back(specOf(t->args[0]));
		s->args.push_back(specOf(t->args[1]));
		return s;
	}
	case TK::Tuple: {
		if (!gen::hasVar(t)) break;
		auto s = mkSpec(ValueType::TUPLE);
		for (TypeP a : t->args) s->args.push_back(specOf(a));
		s->variadic = t->flex;
		return s;
	}
	case TK::Union: {
		if (!gen::hasVar(t)) break;
		auto s = std::make_shared<TypeSpec>();
		for (TypeP a : t->args) s->alts.push_back(specOf(a));
		return s;
	}
	case TK::Func: {
		if (!gen::hasVar(t)) break;
		auto s = mkSpec(ValueType::FUNCTION);
		s->hasSig = true;
		for (TypeP a : t->args) s->fnParams.push_back(specOf(a));
		s->fnRet = specOf(t->ret);
		return s;
	}
	case TK::Class: {
		const GenInst *gi = gen::instOf(t->name);
		if (gi && gi->hasVar) {
			auto s = mkSpec(ValueType::INSTANCE);
			s->className = gi->generic;
			for (TypeP a : gi->args) s->typeArgs.push_back(specOf(a));
			return s;
		}
		break;
	}
	default: break;
	}
	return parseTypeSpecText(t->str());
}
} // namespace

namespace gen {
bool hasVar(TypeP t) {
	if (!t) return false;
	if (t->k == TK::Var) return true;
	for (TypeP a : t->args)
		if (hasVar(a)) return true;
	if (t->ret && hasVar(t->ret)) return true;
	if (t->k == TK::Class)
		if (const GenInst *gi = instOf(t->name)) return gi->hasVar;
	return false;
}
bool any() { return !S().decls.empty(); }
const GenericDecl *decl(const std::string &name) {
	auto it = S().decls.find(name);
	return it == S().decls.end() ? nullptr : &it->second;
}
const GenInst *instOf(const std::string &n) {
	auto it = S().byName.find(n);
	return it == S().byName.end() ? nullptr : &it->second;
}
std::string display(const std::string &n) {
	auto it = S().byName.find(n);
	return it == S().byName.end() ? n : it->second.key;
}
std::string fixText(const std::string &text) {
	std::string r = text;
	// longest names first: `Stack_list_int` before `Stack_list`
	std::vector<const GenInst *> v;
	for (auto &kv : S().byName) v.push_back(&kv.second);
	std::sort(v.begin(), v.end(), [](const GenInst *a, const GenInst *b) { return a->name.size() > b->name.size(); });
	for (const GenInst *gi : v) {
		size_t at = 0;
		while ((at = r.find(gi->name, at)) != std::string::npos) {
			bool before = at == 0 || !(std::isalnum((unsigned char)r[at - 1]) || r[at - 1] == '_');
			size_t e = at + gi->name.size();
			bool after = e >= r.size() || !(std::isalnum((unsigned char)r[e]) || r[e] == '_');
			if (before && after) {
				r.replace(at, gi->name.size(), gi->key);
				at += gi->key.size();
			} else
				at = e;
		}
	}
	return r;
}
bool pendingSeen() { return S().seen; }
void clearPendingSeen() { S().seen = false; }
bool pending() { return !S().pend.empty(); }
size_t count() { return S().byName.size(); }
const GenericDecl *biggest() {
	const GenericDecl *best = nullptr;
	size_t n = 0;
	for (auto &kv : S().perGeneric)
		if (kv.second.size() > n) { n = kv.second.size(); best = decl(kv.first); }
	return best;
}

const GenInst *request(const std::string &generic, const std::vector<TypeP> &args) {
	State &st = S();
	auto d = st.decls.find(generic);
	if (d == st.decls.end()) return nullptr;
	std::string key = generic + "[", ikey = key;
	for (size_t i = 0; i < args.size(); i++) {
		if (args[i]->k == TK::Invalid) return nullptr;
		key += (i ? ", " : "") + args[i]->str();
		ikey += (i ? ", " : "") + args[i]->str();
		if (args[i]->k == TK::Var && !args[i]->args.empty() && !(i < d->second.tparams.size() && args[i]->name == d->second.tparams[i])) // a constrained parameter of another generic is a different type from an unconstrained one of the same name
			ikey += "#" + std::to_string(reinterpret_cast<uintptr_t>(args[i]));
	}
	key += "]";
	ikey += "]";
	auto it = st.byKey.find(ikey);
	if (it != st.byKey.end()) return &st.byName[it->second];
	for (auto &p : st.pend)
		if (p.ikey == ikey) { st.seen = true; return nullptr; }
	std::string base = mangle(key), name = base;
	for (int n = 2; st.usedNames.count(name); n++) name = base + "_" + std::to_string(n);
	st.usedNames.insert(name);
	st.pend.push_back({generic, key, ikey, name, args});
	st.seen = true;
	return nullptr;
}
bool materialize() {
	State &st = S();
	if (st.pend.empty()) return false;
	std::vector<State::Pend> todo;
	todo.swap(st.pend);
	for (auto &p : todo) {
		const GenericDecl &g = st.decls[p.generic];
		std::shared_ptr<GenericSrc> src = g.isClass ? static_cast<ClassStmt *>(g.decl)->gsrc : static_cast<FuncStmt *>(g.decl)->gsrc;
		std::map<std::string, std::shared_ptr<TypeSpec>> bound;
		for (size_t i = 0; i < g.tparams.size() && i < p.args.size(); i++) {
			bound[g.tparams[i]] = specOf(p.args[i]);
			// the generic's own checking instance: its parameters carry the declared constraints
			if (p.args[i]->k == TK::Var && p.args[i]->args.empty() && p.args[i]->name == g.tparams[i] && i < g.bounds.size() && g.bounds[i]) bound[g.tparams[i]]->tbound = g.bounds[i];
		}
		GenInst gi;
		gi.name = p.name;
		gi.key = p.key;
		gi.generic = p.generic;
		gi.args = p.args;
		gi.isClass = g.isClass;
		for (TypeP a : p.args) gi.hasVar = gi.hasVar || hasVar(a);
		try {
			gi.decl = Parser::instantiate(*src, bound, p.name);
		} catch (...) {
			gi.decl = nullptr;
		}
		st.byName[p.name] = gi;
		st.byKey[p.ikey] = p.name;
		if (gi.decl) st.perGeneric[p.generic].push_back(p.name);
	}
	return true;
}
void reset(const std::vector<Stmt *> &prog) {
	State &st = S();
	st = State();
	for (Stmt *s : prog) {
		if (!s) continue;
		if (s->type == StmtType::CLASS) st.usedNames.insert(static_cast<ClassStmt *>(s)->name);
		else if (s->type == StmtType::FUNC) st.usedNames.insert(static_cast<FuncStmt *>(s)->name);
	}
	for (Stmt *s : prog) {
		if (!s) continue;
		GenericDecl g;
		if (s->type == StmtType::CLASS && !static_cast<ClassStmt *>(s)->typeParams.empty() && static_cast<ClassStmt *>(s)->gsrc) {
			g.isClass = true;
			g.name = static_cast<ClassStmt *>(s)->name;
			g.tparams = static_cast<ClassStmt *>(s)->typeParams;
			g.bounds = static_cast<ClassStmt *>(s)->typeBounds;
		} else if (s->type == StmtType::FUNC && !static_cast<FuncStmt *>(s)->typeParams.empty() && static_cast<FuncStmt *>(s)->gsrc) {
			g.name = static_cast<FuncStmt *>(s)->name;
			g.tparams = static_cast<FuncStmt *>(s)->typeParams;
			g.bounds = static_cast<FuncStmt *>(s)->typeBounds;
		} else
			continue;
		if (st.decls.count(g.name)) continue; // a second one with the name: the checker reports it
		g.decl = s;
		st.decls[g.name] = g;
		st.order.push_back(g.name);
	}
	if (st.decls.empty()) return;
	gStrictClassDisplay = display;
	for (auto &n : st.order) { // the checking instance: every type parameter is an opaque type
		std::vector<TypeP> args;
		for (auto &tp : st.decls[n].tparams) args.push_back(tVar(tp));
		request(n, args);
	}
	materialize();
	st.seen = false;
}
std::vector<Stmt *> augment(const std::vector<Stmt *> &prog, bool emission) {
	State &st = S();
	std::vector<Stmt *> out;
	for (Stmt *s : prog) {
		std::string gname;
		if (s && s->type == StmtType::CLASS && !static_cast<ClassStmt *>(s)->typeParams.empty()) gname = static_cast<ClassStmt *>(s)->name;
		else if (s && s->type == StmtType::FUNC && !static_cast<FuncStmt *>(s)->typeParams.empty()) gname = static_cast<FuncStmt *>(s)->name;
		if (gname.empty()) {
			out.push_back(s);
			continue;
		}
		auto d = st.decls.find(gname);
		if (d == st.decls.end() || d->second.decl != s) continue; // a duplicate: dropped
		for (auto &in : st.perGeneric[gname]) {
			GenInst &gi = st.byName[in];
			if (emission && gi.hasVar) continue;
			out.push_back(gi.decl);
		}
	}
	return out;
}
TypeP subst(TypeP t, const std::map<std::string, TypeP> &b) {
	if (!hasVar(t)) return t;
	switch (t->k) {
	case TK::Var: {
		auto it = b.find(t->name);
		return it == b.end() ? t : it->second;
	}
	case TK::List: return tList(subst(t->args[0], b));
	case TK::Set: return tSet(subst(t->args[0], b));
	case TK::Vector: return tVector(subst(t->args[0], b));
	case TK::Dict: return tDict(subst(t->args[0], b), subst(t->args[1], b));
	case TK::Pair: return tPair(subst(t->args[0], b), subst(t->args[1], b));
	case TK::Tuple: {
		std::vector<TypeP> e;
		for (TypeP x : t->args) e.push_back(subst(x, b));
		return t->flex ? tVarTuple(e[0]) : tTuple(e);
	}
	case TK::Union: {
		std::vector<TypeP> e;
		for (TypeP x : t->args) e.push_back(subst(x, b));
		return tUnion(e);
	}
	case TK::Func: {
		std::vector<TypeP> e;
		for (TypeP x : t->args) e.push_back(subst(x, b));
		return tFunc(e, subst(t->ret, b));
	}
	case TK::Class: {
		const GenInst *gi = instOf(t->name);
		if (!gi) return t;
		std::vector<TypeP> e;
		for (TypeP x : gi->args) e.push_back(subst(x, b));
		const GenInst *ni = request(gi->generic, e);
		return ni ? tClass(ni->name) : tInvalid();
	}
	default: return t;
	}
}
bool unify(TypeP p, TypeP a, std::map<std::string, TypeP> &b) {
	if (a->k == TK::Invalid || p->k == TK::Invalid) return true;
	if (p->k == TK::Var) {
		auto it = b.find(p->name);
		if (it == b.end()) {
			b[p->name] = a;
			return true;
		}
		if (it->second == a || strictAssignable(a, it->second)) return true;
		if (strictAssignable(it->second, a)) {
			it->second = a;
			return true;
		}
		return false;
	}
	if (!hasVar(p)) return strictAssignable(a, p);
	switch (p->k) {
	case TK::Union:
		for (TypeP alt : p->args) {
			auto copy = b;
			if (unify(alt, a, copy)) {
				b = copy;
				return true;
			}
		}
		return false;
	case TK::List: case TK::Set: case TK::Vector: case TK::Dict: case TK::Pair: case TK::Tuple:
		if (a->k != p->k) return false;
		if (p->k == TK::Tuple && p->flex) {
			for (TypeP e : a->args)
				if (!unify(p->args[0], e, b)) return false;
			return true;
		}
		if (a->args.size() != p->args.size() || (p->k == TK::Tuple && a->flex != p->flex)) return false;
		for (size_t i = 0; i < p->args.size(); i++)
			if (!unify(p->args[i], a->args[i], b)) return false;
		return true;
	case TK::Func:
		if (a->k != TK::Func || a->args.size() != p->args.size()) return false;
		for (size_t i = 0; i < p->args.size(); i++)
			if (!unify(p->args[i], a->args[i], b)) return false;
		return unify(p->ret, a->ret, b);
	case TK::Class: {
		const GenInst *pi = instOf(p->name), *ai = a->k == TK::Class ? instOf(a->name) : nullptr;
		if (pi && a->k == TK::Class && (!ai || ai->generic != pi->generic) && gStrictDescends) { // a subclass of an instance (`IntQueue` where `Queue[T]` is wanted)
			ai = nullptr;
			for (auto &kv : S().byName)
				if (kv.second.generic == pi->generic && !kv.second.hasVar && gStrictDescends(a->name, kv.first)) { ai = &kv.second; break; }
		}
		if (!pi || !ai || pi->generic != ai->generic) return false; // invariant: only the same generic class
		for (size_t i = 0; i < pi->args.size(); i++) {
			if (hasVar(pi->args[i])) {
				if (!unify(pi->args[i], ai->args[i], b)) return false;
			} else if (pi->args[i] != ai->args[i])
				return false;
		}
		return true;
	}
	default: return strictAssignable(a, p);
	}
}
} // namespace gen

// ------------------------------------------------------------------ the checker side
static bool isNamed(Expr *a) { return a && a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON; }

bool StrictTc::refuseVar(TypeP t, const std::string &what, Expr *at, const char *kind) {
	if (!t || t->k != TK::Var) return false;
	if (std::string(kind) == "generic-narrow") {
		err(kind, what + " on a value of type " + t->str() + ": a generic body does the same for every type, so a type parameter cannot be narrowed", at->line, at->col, "", t->str())
			.helps.push_back("write one function per type (overloads), or test the value where its type is known, at the call site");
		return true;
	}
	err(kind, what + " on a value of type " + t->str() + ": a type parameter can only be stored, returned, passed on, printed and compared with `===`", at->line, at->col, "", t->str())
		.helps.push_back("version 1 of generics has no constraints: take a function argument that does the work, or write the function for the concrete types");
	return true;
}

std::vector<std::string> StrictTc::genericParents(ClassStmt *c) {
	std::vector<std::string> r = c->parents;
	std::vector<bool> drop(r.size(), false); // a parent already reported: not reported again as undefined
	for (size_t i = 0; i < c->parentArgs.size() && i < r.size(); i++) {
		if (c->parentArgs[i].empty()) continue;
		const GenericDecl *g = gen::decl(r[i]);
		if (!g || !g->isClass) {
			err("generic-arity", "'" + r[i] + "' is not a generic class: it takes no type arguments", c->line, c->col, r[i], "not generic");
			drop[i] = true;
			continue;
		}
		if (c->parentArgs[i].size() != g->tparams.size()) {
			err("generic-arity", "the parent '" + r[i] + "' takes " + std::to_string(g->tparams.size()) + " type argument(s), got " + std::to_string(c->parentArgs[i].size()), c->line, c->col, r[i], "wrong number of type arguments");
			drop[i] = true;
			continue;
		}
		std::vector<TypeP> args;
		for (auto &ta : c->parentArgs[i]) args.push_back(resolveSpec(ta.get(), ValueType::NOTYPE, false, c->line, c->col, "a type argument of the parent '" + r[i] + "'"));
		if (!checkBounds(*g, args, c->line, c->col)) { drop[i] = true; continue; }
		const GenInst *gi = gen::request(r[i], args);
		if (gi) {
			r[i] = gi->name;
			if (mono) { c->parents[i] = gi->name; c->parentArgs[i].clear(); }
		}
	}
	for (size_t i = 0; i < r.size(); i++) // a generic parent written without type arguments
		if ((i >= c->parentArgs.size() || c->parentArgs[i].empty()) && gen::decl(r[i]) && gen::decl(r[i])->isClass) {
			err("generic-arity", "the parent '" + r[i] + "' is generic: write its type arguments, `" + r[i] + "[" + gen::decl(r[i])->tparams[0] + "]`", c->line, c->col, r[i], "type arguments missing");
			drop[i] = true;
		}
	std::vector<std::string> kept;
	for (size_t i = 0; i < r.size(); i++)
		if (!drop[i]) kept.push_back(r[i]);
	return kept;
}

bool StrictTc::checkBounds(const GenericDecl &g, const std::vector<TypeP> &targs, int line, int col) {
	bool ok = true;
	for (size_t i = 0; i < g.bounds.size() && i < targs.size(); i++) {
		if (!g.bounds[i] || targs[i]->k == TK::Invalid) continue;
		TypeP bt = resolveSpec(g.bounds[i].get(), ValueType::NOTYPE, false, line, col, "the constraint of " + g.tparams[i]);
		if (bt->k == TK::Invalid || strictAssignable(targs[i], bt)) continue;
		std::string shown = bt->str();
		err("generic-bound", "the type argument " + targs[i]->str() + " for " + g.tparams[i] + " of '" + g.name + "' is not " + (bt->k == TK::Union ? "one of " + shown : bt->k == TK::Class ? shown + " or a subclass of it" : shown), line, col, g.name, "breaks the constraint " + g.tparams[i] + ": " + shown)
			.helps.push_back("the declaration says `" + g.tparams[i] + ": " + shown + "`: use a type that fits it");
		ok = false;
	}
	return ok;
}

TypeP StrictTc::genericValue(VarExpr *v, const GenericDecl &g) {
	if (v->typeArgs.empty()) {
		std::string want = g.name + "[";
		for (size_t i = 0; i < g.tparams.size(); i++) want += (i ? ", " : "") + (g.isClass ? g.tparams[i] : std::string("int"));
		want += "]";
		if (g.isClass)
			err("generic-arity", "'" + g.name + "' takes " + std::to_string(g.tparams.size()) + " type argument(s): write " + g.name + "[" + g.tparams[0] + "]", v->line, v->col, g.name, "type arguments missing");
		else
			err("generic-unsupported", "'" + g.name + "' has type parameters: write the type arguments, `" + want + "`", v->line, v->col, g.name, "generic function");
		return tInvalid();
	}
	if (v->typeArgs.size() != g.tparams.size()) {
		err("generic-arity", "'" + g.name + "' takes " + std::to_string(g.tparams.size()) + " type argument(s), got " + std::to_string(v->typeArgs.size()), v->line, v->col, g.name, "wrong number of type arguments");
		return tInvalid();
	}
	std::vector<TypeP> targs;
	for (auto &ta : v->typeArgs) targs.push_back(resolveSpec(ta.get(), ValueType::NOTYPE, false, v->line, v->col, "a type argument of '" + g.name + "'"));
	if (!checkBounds(g, targs, v->line, v->col)) return tInvalid();
	const GenInst *gi = gen::request(g.name, targs);
	if (!gi) return tInvalid();
	if (g.isClass) {
		if (mono) { v->name = gi->name; v->typeArgs.clear(); }
		return tClassObj(gi->name);
	}
	auto it = funcs.find(gi->name);
	if (it == funcs.end() || it->second.empty()) return tInvalid();
	v->res = newRes(Resolved::UserFunction, gi->name, "", it->second[0]->decl, 0);
	if (mono) { v->name = gi->name; v->typeArgs.clear(); }
	return it->second[0]->type;
}

TypeP StrictTc::genericCall(CallExpr *c, const GenericDecl &g, TypeP expected) {
	auto evalArgs = [&]() {
		for (auto *a : c->args)
			expr(isNamed(a) ? static_cast<BinExpr *>(a)->right : a);
	};
	std::vector<TypeP> targs;
	if (!c->typeArgs.empty()) {
		if (c->typeArgs.size() != g.tparams.size()) {
			err("generic-arity", "'" + g.name + "' takes " + std::to_string(g.tparams.size()) + " type argument(s), got " + std::to_string(c->typeArgs.size()), c->line, c->col, g.name, "wrong number of type arguments");
			evalArgs();
			return tInvalid();
		}
		for (auto &ta : c->typeArgs) targs.push_back(resolveSpec(ta.get(), ValueType::NOTYPE, false, c->line, c->col, "a type argument of '" + g.name + "'"));
	} else if (g.isClass) {
		if (expected && expected->k == TK::Class)
			if (const GenInst *gi = gen::instOf(expected->name))
				if (gi->generic == g.name) targs = gi->args;
		if (targs.empty()) {
			err("cannot-infer-type", g.name + "() needs its type arguments: the class is generic", c->line, c->col, g.name, "generic class")
				.helps.push_back("write `" + g.name + "[" + g.tparams[0] + "]()` with the type, or declare the variable: `let s: " + g.name + "[int] = " + g.name + "()`");
			evalArgs();
			return tInvalid();
		}
	} else {
		std::vector<TypeP> varArgs;
		for (auto &tp : g.tparams) varArgs.push_back(tVar(tp));
		const GenInst *pat = gen::request(g.name, varArgs);
		auto fit = pat ? funcs.find(pat->name) : funcs.end();
		if (fit == funcs.end() || fit->second.empty()) {
			evalArgs();
			return tInvalid();
		}
		FuncInfo &fi = *fit->second[0];
		std::map<std::string, TypeP> b;
		std::map<std::string, int> boundBy;
		quiet++;
		std::vector<TypeP> types;
		for (size_t i = 0; i < c->args.size(); i++) {
			Expr *a = c->args[i];
			if (a->type == ExprType::SPREAD) { types.push_back(tInvalid()); continue; }
			TypeP hint = nullptr;
			if (!isNamed(a) && i < fi.params.size() && !gen::hasVar(fi.params[i].type)) hint = fi.params[i].type;
			types.push_back(expr(isNamed(a) ? static_cast<BinExpr *>(a)->right : a, hint));
		}
		quiet--;
		bool bad = false;
		size_t pos = 0;
		for (size_t i = 0; i < c->args.size() && !bad; i++) {
			Expr *a = c->args[i];
			if (a->type == ExprType::SPREAD) continue;
			const ParamInfo *pi = nullptr;
			if (isNamed(a)) {
				auto *l = static_cast<BinExpr *>(a)->left;
				if (l->type == ExprType::STRING)
					for (auto &p : fi.params)
						if (p.name == static_cast<StringExpr *>(l)->val) pi = &p;
			} else {
				size_t k = pos++;
				if (k < fi.params.size() && !fi.params[k].kwargs) pi = &fi.params[k];
				else if (!fi.params.empty() && fi.params.back().variadic) pi = &fi.params.back();
			}
			if (!pi || !gen::hasVar(pi->type)) continue;
			auto before = b;
			if (!gen::unify(pi->type, types[i], b)) {
				std::map<std::string, TypeP> fresh;
				if (gen::unify(pi->type, types[i], fresh) && pi->type->k == TK::Var) {
					TypeP prev = before.count(pi->type->name) ? before[pi->type->name] : nullptr;
					err("generic-conflict", "the arguments of '" + g.name + "' give " + pi->type->name + " both " + (prev ? prev->str() : std::string("?")) + " (argument " + std::to_string(boundBy.count(pi->type->name) ? boundBy[pi->type->name] : 1) + ") and " + types[i]->str() + " (argument " + std::to_string(i + 1) + ")", c->line, c->col, g.name, "conflicting types")
						.helps.push_back("pass values of one type, or write the type argument: `" + g.name + "[" + (prev ? prev->str() : std::string("T")) + "](...)`");
				} else
					err("type-mismatch", "cannot call '" + g.name + "': argument " + std::to_string(i + 1) + " ('" + pi->name + "') is " + types[i]->str() + " but the parameter is " + pi->type->str(), c->line, c->col, "", "")
						.helps.push_back("the definition is " + describeFn(fi));
				bad = true;
				break;
			}
			for (auto &kv : b)
				if (!before.count(kv.first)) boundBy[kv.first] = (int)i + 1;
		}
		if (bad) {
			evalArgs();
			return tInvalid();
		}
		if (expected && fi.ret && gen::hasVar(fi.ret)) { // `let xs: list[int] = make_empty()`
			auto copy = b;
			if (gen::unify(fi.ret, expected, copy)) b = copy;
		}
		for (auto &tp : g.tparams) {
			auto it = b.find(tp);
			if (it == b.end()) {
				err("cannot-infer-type", "the type parameter " + tp + " of '" + g.name + "' cannot be inferred from this call", c->line, c->col, g.name, "cannot infer " + tp)
					.helps.push_back("write the type argument: `" + g.name + "[int](...)`");
				evalArgs();
				return tInvalid();
			}
			targs.push_back(it->second);
		}
	}
	if (!checkBounds(g, targs, c->line, c->col)) {
		evalArgs();
		return tInvalid();
	}
	const GenInst *gi = gen::request(g.name, targs);
	if (!gi) { // made between two passes (or an argument was already an error)
		evalArgs();
		return tInvalid();
	}
	if (mono) {
		c->name = gi->name;
		c->typeArgs.clear();
	}
	if (g.isClass) {
		ClassData *cd = findClass(gi->name);
		if (!cd) { evalArgs(); return tInvalid(); }
		return constructorCall(c, cd);
	}
	auto it = funcs.find(gi->name);
	if (it == funcs.end() || it->second.empty()) { evalArgs(); return tInvalid(); }
	std::vector<std::shared_ptr<FuncInfo>> cands = it->second;
	return strictUserCall(*this, c, c->args, cands, "'" + gi->key + "'", Resolved::UserFunction, &c->modes);
}
