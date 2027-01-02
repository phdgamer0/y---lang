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
	std::vector<std::string> order;					  // generic keys in program order
	std::map<std::string, std::vector<std::string>> overloads; // user name -> keys (generic functions of one name)
	std::map<std::string, GenInst> byName;
	std::map<std::string, std::string> byKey;		  // key -> instance name
	std::map<std::string, std::vector<std::string>> perGeneric; // generic -> instance names in creation order
	struct Pend { std::string generic, key, ikey, name; std::vector<TypeP> args; };
	std::vector<Pend> pend;
	struct PendM { std::string ikey; MethodInst mi; const FuncStmt *generic; };
	std::vector<PendM> pendM;
	std::map<std::string, MethodInst> methods;		   // ikey -> instance
	std::map<std::string, ClassStmt *> plainClasses;   // the top-level classes of the program (a generic method instance is added to one)
	std::map<std::string, std::set<std::string>> methodNames; // class -> method names taken
	bool methodGenerics = false;
	std::map<std::string, std::string> bare; // generics 5: `first` -> `m.first` for a generic function of a namespace-imported module: the module's own generics call each other by the bare name
	std::map<const Stmt *, std::vector<std::string>> importedAt; // an import statement -> the generics it brought in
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
		if (!varHas(t).empty()) { // `[T: has __plus__]`
			auto b = std::make_shared<TypeSpec>();
			b->has = varHas(t);
			for (auto &hm : varHasMethods(t)) { // generics 6
				TypeSpec::HasMethod m;
				m.name = hm.first;
				for (TypeP a : hm.second->args) m.params.push_back(specOf(a));
				m.ret = specOf(hm.second->ret);
				b->hasMethods.push_back(m);
			}
			s->tbound = std::move(b);
		} else if (!t->args.empty()) { // a constrained parameter keeps its constraint
			auto b = std::make_shared<TypeSpec>();
			if (t->args.size() == 1) b = specOf(t->args[0]);
			else
				for (TypeP a : t->args) b->alts.push_back(specOf(a));
			s->tbound = std::move(b);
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
bool any() { return !S().decls.empty() || S().methodGenerics; }
const GenericDecl *decl(const std::string &name) {
	auto it = S().decls.find(name);
	return it == S().decls.end() ? nullptr : &it->second;
}
std::vector<const GenericDecl *> overloads(const std::string &name) {
	std::vector<const GenericDecl *> r;
	auto it = S().overloads.find(name);
	if (it != S().overloads.end())
		for (auto &k : it->second) r.push_back(&S().decls[k]);
	return r;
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
	for (auto &kv : S().overloads) // `f#2` is the second generic `f`
		for (size_t i = kv.second.size(); i-- > 1;) {
			const std::string &k = kv.second[i];
			size_t at = 0;
			while ((at = r.find(k, at)) != std::string::npos) {
				size_t e = at + k.size();
				if (e < r.size() && std::isdigit((unsigned char)r[e])) { at = e; continue; }
				r.replace(at, k.size(), kv.first);
				at += kv.first.size();
			}
		}
	return r;
}
bool pendingSeen() { return S().seen; }
void clearPendingSeen() { S().seen = false; }
bool pending() { return !S().pend.empty() || !S().pendM.empty(); }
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
	std::string key = d->second.userName + "[", ikey = generic + "[";
	for (size_t i = 0; i < args.size(); i++) {
		if (args[i]->k == TK::Invalid) return nullptr;
		key += (i ? ", " : "") + args[i]->str();
		ikey += (i ? ", " : "") + args[i]->str();
		if (args[i]->k == TK::Var && !args[i]->args.empty()) { // a constrained parameter of another generic is a different type from an unconstrained one of the same name
			bool own = i < d->second.tparams.size() && args[i]->name == d->second.tparams[i];
			if (own && !varHas(args[i]).empty()) { // ... and `[T: has __plus__]` calling `[T: has __plus__ and __less__]`: same name, other operators
				std::vector<std::string> mine = varHas(args[i]), decl = i < d->second.bounds.size() && d->second.bounds[i] ? d->second.bounds[i]->has : std::vector<std::string>();
				own = mine == decl;
			}
			if (!own) ikey += "#" + std::to_string(reinterpret_cast<uintptr_t>(args[i]));
		}
	}
	key += ']';
	ikey += ']';
	auto it = st.byKey.find(ikey);
	if (it != st.byKey.end()) return &st.byName[it->second];
	for (auto &p : st.pend)
		if (p.ikey == ikey) { st.seen = true; return nullptr; }
	std::string base = mangle(generic == d->second.userName ? key : generic + key.substr(d->second.userName.size())), name = base;
	for (int n = 2; st.usedNames.count(name); n++) name = base + "_" + std::to_string(n);
	st.usedNames.insert(name);
	st.pend.push_back({generic, key, ikey, name, args});
	st.seen = true;
	return nullptr;
}
static std::vector<Stmt *> *bodyHolding(ClassStmt *c, const Stmt *f) {
	for (auto *v : {&c->publicBody, &c->privateBody, &c->protectedBody})
		for (Stmt *x : *v)
			if (x == f) return v;
	return &c->publicBody;
}
const MethodInst *requestMethod(const std::string &owner, const FuncStmt *generic, const std::vector<TypeP> &args) {
	State &st = S();
	std::string key = owner + "." + generic->name + "[", ikey = owner + "." + generic->name + "@" + std::to_string(generic->line) + ":" + std::to_string(generic->col) + "["; // the position tells overloaded generic methods apart
	for (size_t i = 0; i < args.size(); i++) {
		if (args[i]->k == TK::Invalid) return nullptr;
		key += (i ? ", " : "") + args[i]->str();
		ikey += (i ? ", " : "") + args[i]->str();
	}
	key += ']';
	ikey += ']';
	auto it = st.methods.find(ikey);
	if (it != st.methods.end()) return &it->second;
	for (auto &p : st.pendM)
		if (p.ikey == ikey) { st.seen = true; return nullptr; }
	std::string base = mangle(generic->name + "[" + key.substr(key.find('[') + 1)), name = base;
	auto &taken = st.methodNames[owner];
	if (taken.empty()) { // the names the class already has
		ClassStmt *oc = nullptr;
		if (const GenInst *gi = instOf(owner)) oc = gi->decl && gi->decl->type == StmtType::CLASS ? static_cast<ClassStmt *>(gi->decl) : nullptr;
		else if (st.plainClasses.count(owner)) oc = st.plainClasses[owner];
		if (oc)
			for (auto *v : {&oc->publicBody, &oc->privateBody, &oc->protectedBody})
				for (Stmt *m : *v)
					if (m && m->type == StmtType::FUNC) taken.insert(static_cast<FuncStmt *>(m)->name);
		taken.insert("");
	}
	for (int n = 2; taken.count(name); n++) name = base + "_" + std::to_string(n);
	taken.insert(name);
	MethodInst mi;
	mi.owner = owner;
	mi.method = generic->name;
	mi.name = name;
	mi.key = key;
	mi.args = args;
	st.pendM.push_back({ikey, mi, generic});
	st.seen = true;
	return nullptr;
}
bool materialize() {
	State &st = S();
	bool did = false;
	if (!st.pendM.empty()) {
		std::vector<State::PendM> todo;
		todo.swap(st.pendM);
		for (auto &p : todo) {
			ClassStmt *cls = nullptr;
			std::map<std::string, std::shared_ptr<TypeSpec>> bound;
			if (const GenInst *gi = instOf(p.mi.owner)) {
				cls = gi->decl && gi->decl->type == StmtType::CLASS ? static_cast<ClassStmt *>(gi->decl) : nullptr;
				if (const GenericDecl *gd = decl(gi->generic))
					for (size_t i = 0; i < gd->tparams.size() && i < gi->args.size(); i++) bound[gd->tparams[i]] = specOf(gi->args[i]);
			} else {
				auto pc = st.plainClasses.find(p.mi.owner);
				if (pc != st.plainClasses.end()) cls = pc->second;
			}
			for (size_t i = 0; i < p.generic->typeParams.size() && i < p.mi.args.size(); i++) bound[p.generic->typeParams[i]] = specOf(p.mi.args[i]);
			MethodInst mi = p.mi;
			try {
				if (p.generic->gsrc) mi.decl = static_cast<FuncStmt *>(Parser::instantiate(*p.generic->gsrc, bound, mi.name));
			} catch (...) {
				mi.decl = nullptr;
			}
			if (mi.decl && cls) bodyHolding(cls, p.generic)->push_back(mi.decl);
			st.methods[p.ikey] = mi;
		}
		did = true;
	}
	if (st.pend.empty()) return did;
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
			if (g.imported && gi.decl) (g.isClass ? static_cast<ClassStmt *>(gi.decl)->genericFile : static_cast<FuncStmt *>(gi.decl)->genericFile) = g.importPath;
		} catch (...) {
			gi.decl = nullptr;
		}
		st.byName[p.name] = gi;
		st.byKey[p.ikey] = p.name;
		if (gi.decl) st.perGeneric[p.generic].push_back(p.name);
	}
	return true;
}
std::shared_ptr<void> save() { return std::make_shared<State>(S()); }
void restore(const std::shared_ptr<void> &saved) { S() = *static_cast<State *>(saved.get()); }
std::string bareAlias(const std::string &name) {
	auto it = S().bare.find(name);
	return it == S().bare.end() ? std::string() : it->second;
}
bool isImported(const std::string &generic) {
	auto it = S().decls.find(generic);
	return it != S().decls.end() && it->second.imported;
}
bool isImportedOrigin(const std::string &origin) {
	if (isImported(origin)) return true;
	if (S().decls.count(origin)) return false; // the importing file's own generic of that name
	for (auto &kv : S().decls) {
		if (!kv.second.imported || !kv.second.decl) continue;
		const std::string &n = kv.second.isClass ? static_cast<ClassStmt *>(kv.second.decl)->name : static_cast<FuncStmt *>(kv.second.decl)->name;
		if (n == origin) return true;
	}
	return false;
}
void addImported(const std::vector<Stmt *> &moduleProg, const Stmt *importStmt, int line, int col, const std::string &path, const std::string &alias, const std::set<std::string> *hide) {
	State &st = S();
	std::map<std::string, int> ordinal; // the second generic function of a name in the module is an overload
	for (Stmt *s : moduleProg) {
		if (!s) continue;
		GenericDecl g;
		if (s->type == StmtType::CLASS && !static_cast<ClassStmt *>(s)->typeParams.empty() && static_cast<ClassStmt *>(s)->gsrc) {
			g.isClass = true;
			g.name = static_cast<ClassStmt *>(s)->name;
			g.tparams = static_cast<ClassStmt *>(s)->typeParams;
			g.bounds = static_cast<ClassStmt *>(s)->typeBounds;
			g.defaults = static_cast<ClassStmt *>(s)->typeDefaults;
		} else if (s->type == StmtType::FUNC && !static_cast<FuncStmt *>(s)->typeParams.empty() && static_cast<FuncStmt *>(s)->gsrc) {
			g.name = static_cast<FuncStmt *>(s)->name;
			g.tparams = static_cast<FuncStmt *>(s)->typeParams;
			g.bounds = static_cast<FuncStmt *>(s)->typeBounds;
			g.defaults = static_cast<FuncStmt *>(s)->typeDefaults;
		} else
			continue;
		bool isPriv = hide && hide->count(g.name); // a `#private:` generic of the module: instances may call it, the importer's own code may not
		const std::string written = g.name;
		if (!alias.empty() && !g.isClass) g.name = alias + "." + g.name; // the namespace form: a generic function is called `m.first` (a generic class keeps its name, file-wide as in a named import)
		g.userName = g.name;
		if (!alias.empty() && !g.isClass && !st.bare.count(written)) st.bare[written] = g.userName;
		int ord = ordinal[g.userName]++;
		if (ord > 0 && !g.isClass) g.name += "#" + std::to_string(ord + 1);
		auto have = st.decls.find(g.name);
		if (have != st.decls.end()) {
			if (have->second.imported) have->second.decl = s; // the module was parsed again for a new pass
			if (have->second.imported && g.isClass && alias.empty()) have->second.nsAlias.clear(); // a named import of the class also makes the bare name legal
			auto &lst = st.importedAt[importStmt];
			if (have->second.imported && std::find(lst.begin(), lst.end(), g.name) == lst.end()) lst.push_back(g.name);
			continue;
		}
		if (ord == 0 && st.usedNames.count(g.name)) continue; // the importing file has its own declaration of that name
		if (ord > 0 && !st.decls.count(g.userName)) continue;  // the first of the set was not taken
		g.decl = s;
		g.imported = true;
		if (g.isClass) g.nsAlias = alias;
		g.priv = isPriv;
		g.importPath = path;
		g.importLine = line;
		g.importCol = col;
		st.decls[g.name] = g;
		st.overloads[g.userName].push_back(g.name);
		st.order.push_back(g.name);
		st.usedNames.insert(g.userName);
		st.importedAt[importStmt].push_back(g.name);
		gStrictClassDisplay = display;
		std::vector<TypeP> args;
		args.reserve(g.tparams.size());
		for (auto &tp : g.tparams) args.push_back(tVar(tp));
		request(g.name, args); // the checking instance: its signature is what a call infers from
	}
}
// generics 3: the VM erases type parameters, so it tells overloads apart by arity and by the kind of each parameter only (an erased `T` fits anything).
// Two overloads of which one is generic are accepted when no call can fit both on the VM: different numbers of parameters (no defaults or
// variadics involved) or a position where both parameters have a definite, different kind (list, dict, set, str, number, class vs a non-class ...).
// Then the checker's choice and the VM's cannot differ. Returns 0 when told apart, 1 when they overlap, 2 when the parameter kinds are identical
// (the checker already reports those as a duplicate definition).
static std::string paramKind(const ParamSpec &p) {
	if (p.isVariadic || p.isKwargs) return "";
	const TypeSpec *t = p.spec.get();
	if (t && (!t->tvar.empty() || !t->alts.empty() || t->isJson)) return "";
	ValueType v = t ? t->base : p.type;
	switch (v) {
	case ValueType::INT: case ValueType::FLOAT: case ValueType::BIGINT: case ValueType::BOOL: return "num";
	case ValueType::STRING: return "str";
	case ValueType::LIST: return "list";
	case ValueType::DICT: return "dict";
	case ValueType::VECTOR: return "vector";
	case ValueType::SET: return "set";
	case ValueType::TUPLE: return "tuple";
	case ValueType::FUNCTION: return "function";
	case ValueType::INSTANCE: return "class";
	default: return "";
	}
}
int overloadsOverlap(const FuncStmt *a, const FuncStmt *b) {
	auto simple = [](const FuncStmt *f) {
		for (auto &p : f->params)
			if (p.defaultValue || p.defaultChunk || p.isVariadic || p.isKwargs) return false;
		return true;
	};
	if (a->params.size() != b->params.size() && simple(a) && simple(b)) return 0;
	bool same = a->params.size() == b->params.size();
	for (size_t i = 0; i < a->params.size() && i < b->params.size(); i++) {
		std::string ka = paramKind(a->params[i]), kb = paramKind(b->params[i]);
		if (!ka.empty() && !kb.empty() && ka != kb && ka != "class" && kb != "class") return 0;
		if (!ka.empty() && !kb.empty() && ((ka == "class") != (kb == "class"))) return 0;
		if (ka != kb) same = false;
	}
	return same ? 2 : 1;
}
void reset(const std::vector<Stmt *> &prog) {
	State &st = S();
	st = State();
	for (Stmt *s : prog) {
		if (!s) continue;
		if (s->type == StmtType::CLASS) {
			auto *c = static_cast<ClassStmt *>(s);
			st.plainClasses[c->name] = c;
			for (auto *v : {&c->publicBody, &c->privateBody, &c->protectedBody})
				for (Stmt *m : *v)
					if (m && m->type == StmtType::FUNC && !static_cast<FuncStmt *>(m)->typeParams.empty()) st.methodGenerics = true;
		}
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
			g.defaults = static_cast<ClassStmt *>(s)->typeDefaults;
		} else if (s->type == StmtType::FUNC && !static_cast<FuncStmt *>(s)->typeParams.empty() && static_cast<FuncStmt *>(s)->gsrc) {
			g.name = static_cast<FuncStmt *>(s)->name;
			g.tparams = static_cast<FuncStmt *>(s)->typeParams;
			g.bounds = static_cast<FuncStmt *>(s)->typeBounds;
			g.defaults = static_cast<FuncStmt *>(s)->typeDefaults;
		} else
			continue;
		g.userName = g.name;
		if (st.decls.count(g.name)) { // a second generic function of the name is an overload (generics 3); a second class is reported by the checker
			if (g.isClass || st.decls[g.name].isClass) continue;
			g.name += "#" + std::to_string(st.overloads[g.userName].size() + 1);
		}
		g.decl = s;
		st.overloads[g.userName].push_back(g.name);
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
// a class for emission: the generic methods (checked once with opaque type parameters) are dropped, their instances stay
static Stmt *withoutGenericMethods(Stmt *s) {
	if (!s || s->type != StmtType::CLASS) return s;
	auto *c = static_cast<ClassStmt *>(s);
	bool any = false;
	for (auto *v : {&c->publicBody, &c->privateBody, &c->protectedBody})
		for (Stmt *m : *v) any = any || (m && m->type == StmtType::FUNC && !static_cast<FuncStmt *>(m)->typeParams.empty());
	if (!any) return s;
	auto *copy = new ClassStmt(*c);
	int acc = 0;
	for (auto *v : {&copy->publicBody, &copy->privateBody, &copy->protectedBody}) {
		std::vector<Stmt *> kept;
		for (Stmt *m : *v)
			if (!(m && m->type == StmtType::FUNC && !static_cast<FuncStmt *>(m)->typeParams.empty())) kept.push_back(m);
			else if (m) copy->erasedMethods.push_back({static_cast<FuncStmt *>(m)->name, acc}); // the VM lists the generic method once, by the name written
		*v = kept;
		acc++;
	}
	return copy;
}
std::vector<Stmt *> augment(const std::vector<Stmt *> &prog, bool emission) {
	State &st = S();
	std::vector<Stmt *> out;
	for (Stmt *s : prog) {
		std::string gname;
		if (s && s->type == StmtType::CLASS && !static_cast<ClassStmt *>(s)->typeParams.empty()) gname = static_cast<ClassStmt *>(s)->name;
		else if (s && s->type == StmtType::FUNC && !static_cast<FuncStmt *>(s)->typeParams.empty()) {
			gname = static_cast<FuncStmt *>(s)->name;
			for (auto &k : st.overloads[gname]) // an overload: its registry key
				if (st.decls[k].decl == s) gname = k;
		}
		if (gname.empty()) {
			out.push_back(emission ? withoutGenericMethods(s) : s);
			auto ia = st.importedAt.find(s);
			if (ia != st.importedAt.end()) // the instances of the generics this import brought in sit right after it
				for (auto &gn : ia->second)
					for (auto &in : st.perGeneric[gn]) {
						GenInst &gi = st.byName[in];
						if (emission && gi.hasVar) continue;
						out.push_back(emission ? withoutGenericMethods(gi.decl) : gi.decl);
					}
			continue;
		}
		auto d = st.decls.find(gname);
		if (d == st.decls.end() || d->second.decl != s) continue; // a duplicate: dropped
		for (auto &in : st.perGeneric[gname]) {
			GenInst &gi = st.byName[in];
			if (emission && gi.hasVar) continue;
			out.push_back(emission ? withoutGenericMethods(gi.decl) : gi.decl);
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
		e.reserve(t->args.size());
		for (TypeP x : t->args) e.push_back(subst(x, b));
		return t->flex ? tVarTuple(e[0]) : tTuple(e);
	}
	case TK::Union: {
		std::vector<TypeP> e;
		e.reserve(t->args.size());
		for (TypeP x : t->args) e.push_back(subst(x, b));
		return tUnion(e);
	}
	case TK::Func: {
		std::vector<TypeP> e;
		e.reserve(t->args.size());
		for (TypeP x : t->args) e.push_back(subst(x, b));
		return tFunc(e, subst(t->ret, b));
	}
	case TK::Class: {
		const GenInst *gi = instOf(t->name);
		if (!gi) return t;
		std::vector<TypeP> e;
		e.reserve(gi->args.size());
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
				b = std::move(copy);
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
		if (!pi && a->k == TK::Class && a->name == p->name && a->args.size() == p->args.size()) { // Task[T], Channel[T], Mutex[T], RwLock[T], Atomic[T]
			for (size_t i = 0; i < p->args.size(); i++)
				if (!unify(p->args[i], a->args[i], b)) return false;
			return true;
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

static std::string argCountText(const GenericDecl &g) { return g.minArgs() == g.tparams.size() ? std::to_string(g.tparams.size()) : std::to_string(g.minArgs()) + " to " + std::to_string(g.tparams.size()); }
bool StrictTc::refuseVar(TypeP t, const std::string &what, Expr *at, const char *kind) {
	if (!t || t->k != TK::Var) return false;
	if (std::string(kind) == "generic-narrow") {
		err(kind, what + " on a value of type " + t->str() + ": only a type test (`x is int`, `x is list`, `x is Circle`, `typeof(x) === \"string\"`) narrows a type parameter", at->line, at->col, "", t->str())
			.helps.push_back("write one function per type (overloads), or test the value where its type is known, at the call site");
		return true;
	}
	err(kind, what + " on a value of type " + t->str() + ": a type parameter can only be stored, returned, passed on, printed and compared with `===`", at->line, at->col, "", t->str())
		.helps.push_back("constrain the type parameter (`[T: int | float]`, `[T: Shape]`, `[T: has __plus__ and __less__]`), take a function argument that does the work, or write the function for the concrete types");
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
		if (c->parentArgs[i].size() < g->minArgs() || c->parentArgs[i].size() > g->tparams.size()) {
			err("generic-arity", "the parent '" + r[i] + "' takes " + argCountText(*g) + " type argument(s), got " + std::to_string(c->parentArgs[i].size()), c->line, c->col, r[i], "wrong number of type arguments");
			drop[i] = true;
			continue;
		}
		std::vector<TypeP> args;
		for (auto &ta : c->parentArgs[i]) args.push_back(resolveSpec(ta.get(), ValueType::NOTYPE, false, c->line, c->col, "a type argument of the parent '" + r[i] + "'"));
		if (!completeTypeArgs(*g, args, c->line, c->col)) { drop[i] = true; continue; }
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

// generics 4: the operator methods a `has` constraint may name (the dunders of the language), the operators they stand for
struct HasOp { const char *name; std::vector<TokenType> ops; bool cmp; bool unary; };
static const std::vector<HasOp> &hasOps() {
	static const std::vector<HasOp> t = {
		{"__plus__", {TokenType::PLUS}, false, false}, {"__minus__", {TokenType::MINUS}, false, false}, {"__times__", {TokenType::STAR}, false, false},
		{"__divide__", {TokenType::SLASH}, false, false}, {"__int_divide__", {TokenType::FLOOR_DIV}, false, false}, {"__modulo__", {TokenType::MOD}, false, false},
		{"__power__", {TokenType::POW}, false, false}, {"__bit_and__", {TokenType::BITWISE_AND}, false, false}, {"__bit_or__", {TokenType::BITWISE_OR}, false, false},
		{"__bit_xor__", {TokenType::BITWISE_XOR}, false, false}, {"__bit_shl__", {TokenType::BITWISE_SHL}, false, false}, {"__bit_shr__", {TokenType::BITWISE_SHR}, false, false},
		{"__less__", {TokenType::LT, TokenType::GT, TokenType::LTE, TokenType::GTE}, true, false}, {"__greater__", {TokenType::GT, TokenType::LT}, true, false},
		{"__less_eq__", {TokenType::LTE}, true, false}, {"__greater_eq__", {TokenType::GTE}, true, false}, {"__negative__", {TokenType::MINUS}, false, true},
	};
	return t;
}
static const HasOp *findHasOp(const std::string &n) {
	for (auto &o : hasOps())
		if (n == o.name) return &o;
	return nullptr;
}
bool hasOpKnown(const std::string &n) { return findHasOp(n) != nullptr; }
static std::vector<std::string> varHasOps(TypeP v) { // the operator names only (generics 6: a method with a signature is no operator)
	std::vector<std::string> r;
	for (auto &n : varHas(v))
		if (findHasOp(n)) r.push_back(n);
	return r;
}
bool StrictTc::hasMissing(TypeP targ, const std::vector<std::string> &has, std::string &missing) {
	for (auto &n : has) {
		const HasOp *o = findHasOp(n);
		if (!o) continue; // reported at the declaration
		bool ok;
		if (targ->k == TK::Var) { // a type parameter of another generic: it must declare the operator itself (or its constraint type must have it)
			auto h = varHas(targ);
			ok = std::find(h.begin(), h.end(), n) != h.end();
			if (!ok)
				if (TypeP b = varBound(targ)) {
					std::string m2;
					ok = !hasMissing(b, {n}, m2);
				}
		} else if (o->unary) {
			ok = targ->k == TK::Int || targ->k == TK::Float || targ->k == TK::BigInt || (targ->k == TK::Fixed) || (targ->k == TK::Class && findMethods(targ->name, "__negative__"));
		} else {
			quiet++;
			TypeP r = binaryTypes(o->ops[0], targ, targ, nullptr);
			quiet--;
			ok = r->k != TK::Invalid && (o->cmp || strictAssignable(r, targ));
		}
		if (!ok) { missing = n; return true; }
	}
	return false;
}
// `a + b` where both are the same type parameter with `has __plus__`: a T (arithmetic) or a bool (comparison). Null: not such a pair.
TypeP StrictTc::hasOperation(TokenType op, TypeP L, TypeP R, BinExpr *at, bool report) {
	if (L->k != TK::Var || varHasOps(L).empty()) return nullptr;
	if (R->k != TK::Var || R != L) {
		if (report && R->k != TK::Invalid)
			err("generic-operation", std::string("'") + opText(op) + "' on " + L->str() + " and " + R->str() + ": a type parameter with `has` supports its operators between two values of that type parameter only", at ? at->line : 0, at ? at->col : 0, "", L->str())
				.helps.push_back("`a " + std::string(opText(op)) + " b` needs both operands to be " + L->str() + " (a literal does not fit a type parameter: start from a parameter or an element)");
		return tInvalid();
	}
	auto has = varHas(L);
	for (auto &o : hasOps()) {
		if (std::find(has.begin(), has.end(), o.name) == has.end() || o.unary) continue;
		if (std::find(o.ops.begin(), o.ops.end(), op) != o.ops.end()) return o.cmp ? tBool() : L;
	}
	if (report) {
		std::string need;
		for (auto &o : hasOps())
			if (!o.unary && std::find(o.ops.begin(), o.ops.end(), op) != o.ops.end()) { need = o.name; break; }
		err("generic-operation", std::string("'") + opText(op) + "' on a value of type " + L->str() + ": the constraint does not say it has " + (need.empty() ? "that operator" : "`" + need + "`"), at ? at->line : 0, at ? at->col : 0, "", L->str())
			.helps.push_back(need.empty() ? "this operator cannot be required with `has`" : "add it to the constraint: `" + L->name + ": has " + need + (has.empty() ? "" : " and " + has[0]) + "`");
	}
	return tInvalid();
}

// generics 6: does a value of type `targ` have the method `name` with this signature? A synthetic call `r.name(a0, a1, ...)` is checked quietly (a user class, a built-in
// type and a type parameter that declares the method all go through the checker's own rules); the result must fit the required one (a required `None` accepts any
// result: the body discards it, and the built-in mutating methods return their receiver)
bool StrictTc::methodFits(TypeP targ, const std::string &name, TypeP sig, std::string &detail) {
	if (targ->k == TK::Invalid) return true;
	if (targ->k == TK::Var) { // a type parameter of another generic: it must declare the method itself (same signature)
		std::map<std::string, TypeP> self{{targ->name, targ}};
		for (auto &hm : varHasMethods(targ))
			if (hm.first == name) {
				bool same = hm.second->args.size() == sig->args.size();
				for (size_t i = 0; same && i < sig->args.size(); i++) same = gen::subst(hm.second->args[i], self) == gen::subst(sig->args[i], self);
				if (same && (sig->ret->k == TK::None || gen::subst(hm.second->ret, self) == gen::subst(sig->ret, self))) return true;
				detail = "its constraint declares `" + name + "` with another signature";
				return false;
			}
		return false;
	}
	push();
	VarInfo rv;
	rv.type = targ;
	declare("__has_r", rv);
	std::vector<Expr *> args;
	for (size_t i = 0; i < sig->args.size(); i++) {
		VarInfo av;
		av.type = sig->args[i];
		declare("__has_a" + std::to_string(i), av);
		args.push_back(new VarExpr("__has_a" + std::to_string(i)));
	}
	auto *call = new MethodCallExpr(new VarExpr("__has_r"), name, args); // not freed: the checker keeps pointers to the nodes it visits (gMutCalls)
	int before = quietErrs;
	FnCtx saved = fn;
	quiet++;
	TypeP r = expr(call);
	quiet--;
	fn = std::move(saved);
	pop();
	if (quietErrs != before || r->k == TK::Invalid) {
		if (targ->k == TK::Class)
			if (auto *ms = findMethods(targ->name, name))
				if (!ms->empty()) detail = (*ms)[0]->access != AccessLevel::PUBLIC ? "'" + name + "' is " + ((*ms)[0]->access == AccessLevel::PRIVATE ? "private" : "protected") + " in '" + targ->str() + "'" : "the method of '" + targ->str() + "' is " + describeFn(*(*ms)[0]);
		return false;
	}
	if (sig->ret->k == TK::None || strictAssignable(r, sig->ret)) return true;
	detail = "the result is " + r->str() + ", not " + sig->ret->str();
	return false;
}

bool StrictTc::checkBounds(const GenericDecl &g, const std::vector<TypeP> &targs, int line, int col) {
	return checkBoundsOf(g.name, g.tparams, g.bounds, targs, line, col);
}
bool StrictTc::checkBoundsOf(const std::string &gname, const std::vector<std::string> &tparams, const std::vector<std::shared_ptr<TypeSpec>> &bounds, const std::vector<TypeP> &targs, int line, int col) {
	bool ok = true;
	for (size_t i = 0; i < bounds.size() && i < targs.size(); i++) {
		if (!bounds[i] || targs[i]->k == TK::Invalid) continue;
		bool refused = false;
		for (auto &ex : bounds[i]->excluded) { // generics 7: `[T: not int]`: the type argument (or a member of it) may not be the excluded type or a subclass of it
			TypeP et = resolveSpec(ex.get(), ValueType::NOTYPE, false, line, col, "the excluded type of " + tparams[i]);
			if (et->k == TK::Invalid) continue;
			std::vector<TypeP> members = targs[i]->k == TK::Union ? targs[i]->args : std::vector<TypeP>{targs[i]};
			for (TypeP m : members) {
				std::vector<TypeP> inner = m->k == TK::Var && !m->args.empty() && !(m->args[0]->k == TK::Any && m->args[0]->name.compare(0, 4, "has:") == 0) ? m->args : std::vector<TypeP>{m};
				bool hit = false;
				for (TypeP x : inner) hit = hit || x->k == TK::Var || strictExcludedBy(x, et);
				if (!hit) continue;
				std::string ex_s = et->str();
				const bool opaque = m->k == TK::Var && (m->args.empty() || (m->args[0]->k == TK::Any && m->args[0]->name.compare(0, 4, "has:") == 0));
				err("generic-bound", "the type argument " + targs[i]->str() + " for " + tparams[i] + " of '" + gname + "' " + (opaque ? "may be " + ex_s + ", which `not " + ex_s + "` excludes" : m != targs[i] ? "contains " + m->str() + ", which `not " + ex_s + "` excludes" : et->k == TK::Class && m->str() != ex_s ? "is a subclass of " + ex_s + ", which `not " + ex_s + "` excludes" : "is excluded by `not " + ex_s + "`"), line, col, gname, "breaks the constraint " + tparams[i] + ": not " + ex_s)
					.helps.push_back("the declaration says `" + tparams[i] + ": ... not " + ex_s + "`: " + (et->k == TK::Class ? "`not " + ex_s + "` excludes the class and its subclasses; " : "") + (opaque ? "a type parameter that is not itself limited by `not " + ex_s + "` could be that type: give it the same `not`" : "use a type argument that is not " + ex_s + (targs[i]->k == TK::Union ? " (a union with it is refused too)" : "")));
				refused = true;
				break;
			}
			if (refused) break;
		}
		if (refused) { ok = false; continue; }
		if (bounds[i]->has.empty() && bounds[i]->alts.empty() && bounds[i]->base == ValueType::NOTYPE && bounds[i]->className.find(':') != std::string::npos && !bounds[i]->excluded.empty()) continue; // only `not` items: nothing else to check
		if (!bounds[i]->has.empty()) { // generics 4: `[T: has __plus__ and __less__]`, checked at every instantiation
			std::string missing, list;
			for (auto &n : bounds[i]->has) list += (list.empty() ? "" : " and ") + n;
			std::map<std::string, TypeP> sub;
			for (size_t j = 0; j < tparams.size() && j < targs.size(); j++) sub[tparams[j]] = targs[j];
			struct MReq { std::string name, shown; TypeP sig; };
			std::vector<MReq> reqs;
			for (auto &m : bounds[i]->hasMethods) { // generics 6: `has size() -> int`
				std::vector<TypeP> ps;
				ps.reserve(m.params.size());
				for (auto &p : m.params) ps.push_back(resolveSpec(p.get(), ValueType::NOTYPE, false, line, col, "a parameter of `" + m.name + "`"));
				TypeP rt = resolveSpec(m.ret.get(), ValueType::NOTYPE, false, line, col, "the result of `" + m.name + "`");
				std::string shown = m.name + "(";
				for (size_t j = 0; j < ps.size(); j++) shown += (j ? ", " : "") + ps[j]->str();
				shown += ") -> " + rt->str();
				for (auto &p : ps) p = gen::subst(p, sub);
				reqs.push_back({m.name, shown, tFunc(ps, gen::subst(rt, sub))});
			}
			list.clear();
			for (auto &n : bounds[i]->has) {
				std::string t = n;
				for (auto &r : reqs)
					if (r.name == n) t = r.shown;
				list += (list.empty() ? "" : " and ") + t;
			}
			for (auto &r : reqs) {
				std::string detail;
				if (!methodFits(targs[i], r.name, r.sig, detail)) {
					err("generic-bound", "the type argument " + targs[i]->str() + " for " + tparams[i] + " of '" + gname + "' has no method `" + r.shown + "`" + (detail.empty() ? "" : ": " + detail), line, col, gname, "breaks the constraint " + tparams[i] + ": has " + list)
						.helps.push_back("`" + tparams[i] + ": has " + list + "` needs `x." + r.name + "(...)` to work on a value of that type: use a type with that method, or a class that defines it with that signature");
					ok = false;
				}
			}
			std::vector<std::string> opsOnly;
			for (auto &n : bounds[i]->has)
				if (!isHasMethod(*bounds[i], n)) opsOnly.push_back(n);
			if (hasMissing(targs[i], opsOnly, missing)) {
				bool known = findHasOp(missing) != nullptr;
				err("generic-bound", known ? "the type argument " + targs[i]->str() + " for " + tparams[i] + " of '" + gname + "' has no `" + missing + "`: `" + tparams[i] + ": has " + list + "` needs `" + std::string(findHasOp(missing)->unary ? "-a" : "a op b") + "` to work on two values of that type" : "'" + missing + "' in the constraint of " + tparams[i] + " is not an operator method", line, col, gname, known ? "breaks the constraint " + tparams[i] + ": has " + list : "unknown operator method")
					.helps.push_back(known ? "use a type that has it (a number or str for the arithmetic and ordering operators, or a class that defines `" + missing + "`)" : "the names are the operator methods of the language: __plus__, __minus__, __times__, __divide__, __int_divide__, __modulo__, __power__, __less__, __greater__, __less_eq__, __greater_eq__, __negative__, __bit_and__, __bit_or__, __bit_xor__, __bit_shl__, __bit_shr__");
				ok = false;
			}
			continue;
		}
		TypeP bt = resolveSpec(bounds[i].get(), ValueType::NOTYPE, false, line, col, "the constraint of " + tparams[i]);
		if (bt->k == TK::Invalid || strictAssignable(targs[i], bt)) continue;
		std::string shown = bt->str();
		err("generic-bound", "the type argument " + targs[i]->str() + " for " + tparams[i] + " of '" + gname + "' is not " + (bt->k == TK::Union ? "one of " + shown : bt->k == TK::Class ? shown + " or a subclass of it" : shown), line, col, gname, "breaks the constraint " + tparams[i] + ": " + shown)
			.helps.push_back("the declaration says `" + tparams[i] + ": " + shown + "`: use a type that fits it");
		ok = false;
	}
	return ok;
}

TypeP StrictTc::defaultArg(const GenericDecl &g, size_t i, const std::map<std::string, TypeP> &b, int line, int col) {
	if (i >= g.defaults.size() || !g.defaults[i]) return nullptr;
	TypeP t = resolveSpec(g.defaults[i].get(), ValueType::NOTYPE, false, line, col, "the default of " + g.tparams[i] + " in '" + g.name + "'");
	if (t->k == TK::Invalid) return t;
	return gen::subst(t, b);
}
bool StrictTc::completeTypeArgs(const GenericDecl &g, std::vector<TypeP> &targs, int line, int col) {
	std::map<std::string, TypeP> b;
	for (size_t i = 0; i < targs.size() && i < g.tparams.size(); i++) b[g.tparams[i]] = targs[i];
	for (size_t i = targs.size(); i < g.tparams.size(); i++) {
		TypeP d = defaultArg(g, i, b, line, col);
		if (!d || d->k == TK::Invalid) return false;
		targs.push_back(d);
		b[g.tparams[i]] = d;
	}
	return true;
}

TypeP StrictTc::genericValue(VarExpr *v, const GenericDecl &g) {
	if (v->typeArgs.empty()) {
		std::string want = g.name + "[";
		for (size_t i = 0; i < g.tparams.size(); i++) want += (i ? ", " : "") + (g.isClass ? g.tparams[i] : std::string("int"));
		want += ']';
		if (g.isClass)
			err("generic-arity", "'" + g.name + "' takes " + std::to_string(g.tparams.size()) + " type argument(s): write " + g.name + "[" + g.tparams[0] + "]", v->line, v->col, g.name, "type arguments missing");
		else
			err("generic-unsupported", "'" + g.name + "' has type parameters: write the type arguments, `" + want + "`", v->line, v->col, g.name, "generic function");
		return tInvalid();
	}
	if (v->typeArgs.size() < g.minArgs() || v->typeArgs.size() > g.tparams.size()) {
		err("generic-arity", "'" + g.name + "' takes " + argCountText(g) + " type argument(s), got " + std::to_string(v->typeArgs.size()), v->line, v->col, g.name, "wrong number of type arguments");
		return tInvalid();
	}
	std::vector<TypeP> targs;
	targs.reserve(v->typeArgs.size());
	for (auto &ta : v->typeArgs) targs.push_back(resolveSpec(ta.get(), ValueType::NOTYPE, false, v->line, v->col, "a type argument of '" + g.name + "'"));
	if (!completeTypeArgs(g, targs, v->line, v->col)) return tInvalid();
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

// infers the type arguments of a generic call from its argument types: `fi` is the signature of the checking instance (type parameters opaque)
bool StrictTc::inferGeneric(const std::string &gname, const std::vector<std::string> &tparams, FuncInfo &fi, const std::vector<Expr *> &args, TypeP expected, int line, int col, std::vector<TypeP> &targs, bool report, const GenericDecl *gd) {
	std::map<std::string, TypeP> b;
	std::map<std::string, int> boundBy;
	quiet++;
	std::vector<TypeP> types;
	for (size_t i = 0; i < args.size(); i++) {
		Expr *a = args[i];
		if (a->type == ExprType::SPREAD) { types.push_back(tInvalid()); continue; }
		TypeP hint = nullptr;
		if (!isNamed(a) && i < fi.params.size() && !gen::hasVar(fi.params[i].type)) hint = fi.params[i].type;
		types.push_back(expr(isNamed(a) ? static_cast<BinExpr *>(a)->right : a, hint));
	}
	quiet--;
	bool bad = false;
	size_t pos = 0;
	for (size_t i = 0; i < args.size() && !bad; i++) {
		Expr *a = args[i];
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
				if (report) err("generic-conflict", "the arguments of '" + gname + "' give " + pi->type->name + " both " + (prev ? prev->str() : std::string("?")) + " (argument " + std::to_string(boundBy.count(pi->type->name) ? boundBy[pi->type->name] : 1) + ") and " + types[i]->str() + " (argument " + std::to_string(i + 1) + ")", line, col, gname, "conflicting types")
					.helps.push_back("pass values of one type, or write the type argument: `" + gname + "[" + (prev ? prev->str() : std::string("T")) + "](...)`");
			} else
				if (report) err("type-mismatch", "cannot call '" + gname + "': argument " + std::to_string(i + 1) + " ('" + pi->name + "') is " + types[i]->str() + " but the parameter is " + pi->type->str(), line, col, "", "")
					.helps.push_back("the definition is " + describeFn(fi));
			bad = true;
			break;
		}
		for (auto &kv : b)
			if (!before.count(kv.first)) boundBy[kv.first] = (int)i + 1;
	}
	if (bad) {
		return false;
	}
	if (expected && fi.ret && gen::hasVar(fi.ret)) { // `let xs: list[int] = make_empty()`
		auto copy = b;
		if (gen::unify(fi.ret, expected, copy)) b = copy;
	}
	for (size_t ti = 0; ti < tparams.size(); ti++) {
		const std::string &tp = tparams[ti];
		auto it = b.find(tp);
		if (it == b.end() && gd && ti < gd->defaults.size() && gd->defaults[ti]) { // nothing binds it: its default
			TypeP d = defaultArg(*gd, ti, b, line, col);
			if (d && d->k != TK::Invalid) { b[tp] = d; it = b.find(tp); }
		}
		if (it == b.end()) {
			if (report) err("cannot-infer-type", "the type parameter " + tp + " of '" + gname + "' cannot be inferred from this call", line, col, gname, "cannot infer " + tp)
				.helps.push_back("write the type argument: `" + gname + "[int](...)`");
			return false;
		}
		targs.push_back(it->second);
	}

	return true;
}

TypeP StrictTc::genericCall(CallExpr *c, const GenericDecl &g, TypeP expected) {
	auto evalArgs = [&]() {
		for (auto *a : c->args)
			expr(isNamed(a) ? static_cast<BinExpr *>(a)->right : a);
	};
	std::vector<TypeP> targs;
	if (!c->typeArgs.empty()) {
		if (c->typeArgs.size() < g.minArgs() || c->typeArgs.size() > g.tparams.size()) {
			err("generic-arity", "'" + g.name + "' takes " + argCountText(g) + " type argument(s), got " + std::to_string(c->typeArgs.size()), c->line, c->col, g.name, "wrong number of type arguments");
			evalArgs();
			return tInvalid();
		}
		for (auto &ta : c->typeArgs) targs.push_back(resolveSpec(ta.get(), ValueType::NOTYPE, false, c->line, c->col, "a type argument of '" + g.name + "'"));
		if (!completeTypeArgs(g, targs, c->line, c->col)) { evalArgs(); return tInvalid(); }
	} else if (g.isClass) {
		if (expected && expected->k == TK::Class)
			if (const GenInst *gi = gen::instOf(expected->name))
				if (gi->generic == g.name) targs = gi->args;
		if (targs.empty()) { // `Box(1)`: the type arguments come from the constructor's parameter types when one constructor fits
			std::vector<TypeP> varArgs;
			varArgs.reserve(g.tparams.size());
			for (auto &tp : g.tparams) varArgs.push_back(tVar(tp));
			const GenInst *pat = gen::request(g.name, varArgs);
			if (!pat) {
				evalArgs();
				return tInvalid();
			}
			if (!c->args.empty())
				if (auto *ms = this->findMethods(pat->name, "__construct__")) {
					std::vector<std::vector<TypeP>> found;
					for (auto &cand : *ms) {
						std::vector<TypeP> t2;
						if (inferGeneric(g.name, g.tparams, *cand, c->args, nullptr, c->line, c->col, t2, false, &g)) found.push_back(t2);
					}
					if (found.size() == 1) targs = found[0];
				}
		}
		if (targs.empty()) {
			err("cannot-infer-type", g.name + "() needs its type arguments: the class is generic", c->line, c->col, g.name, "generic class")
				.helps.push_back("write `" + g.name + "[" + g.tparams[0] + "]()` with the type, or declare the variable: `let s: " + g.name + "[int] = " + g.name + "()`");
			evalArgs();
			return tInvalid();
		}
	} else {
		std::vector<TypeP> varArgs;
		varArgs.reserve(g.tparams.size());
		for (auto &tp : g.tparams) varArgs.push_back(tVar(tp));
		const GenInst *pat = gen::request(g.name, varArgs);
		auto fit = pat ? funcs.find(pat->name) : funcs.end();
		if (fit == funcs.end() || fit->second.empty()) {
			evalArgs();
			return tInvalid();
		}
		if (!inferGeneric(g.name, g.tparams, *fit->second[0], c->args, expected, c->line, c->col, targs, true, &g)) {
			evalArgs();
			return tInvalid();
		}
	}
	for (size_t i = 0; i < targs.size(); i++) // a union parameter's copies (src/strict_union_copies.cpp) are for the exact member types; anything else (an int for `float | str`, a smaller union) takes the union copy, which converts as the written function does
		if (g.tparams[i].compare(0, 3, "__U") == 0) {
			TypeP whole = resolveSpec(g.bounds[i].get(), ValueType::NOTYPE, false, c->line, c->col, "the parameter");
			bool member = false;
			for (TypeP m : whole->args) member = member || m->str() == targs[i]->str();
			if (!member) targs[i] = whole;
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

// Several generic functions of one name, or a generic and a plain one (generics 3): every generic whose type parameters can be inferred (or are
// written) and whose constraints hold contributes its instance; the instances and the plain functions are resolved like ordinary overloads
// (most exact argument types win, a plain function wins an exact tie, anything else is ambiguous).
std::string StrictTc::argTypes(std::vector<Expr *> &args) {
	std::string r;
	quiet++;
	for (size_t i = 0; i < args.size(); i++)
		r += (i ? ", " : "") + expr(isNamed(args[i]) ? static_cast<BinExpr *>(args[i])->right : args[i])->str();
	quiet--;
	return r;
}
TypeP StrictTc::genericOverloadCall(CallExpr *c, const std::vector<const GenericDecl *> &gds, TypeP expected) {
	auto evalArgs = [&]() {
		for (auto *a : c->args)
			expr(isNamed(a) ? static_cast<BinExpr *>(a)->right : a);
	};
	const std::string &name = c->name;
	std::vector<std::shared_ptr<FuncInfo>> fits;
	std::vector<std::string> defs;
	bool pending = false;
	for (const GenericDecl *g : gds) {
		std::vector<TypeP> varArgs;
		varArgs.reserve(g->tparams.size());
		for (auto &tp : g->tparams) varArgs.push_back(tVar(tp));
		const GenInst *pat = gen::request(g->name, varArgs);
		auto fit = pat ? funcs.find(pat->name) : funcs.end();
		if (fit == funcs.end() || fit->second.empty()) { pending = true; continue; }
		defs.push_back(describeFn(*fit->second[0])); // shown through fixText as `name[T](...)`
		if (!c->typeArgs.empty() && (c->typeArgs.size() < g->minArgs() || c->typeArgs.size() > g->tparams.size())) continue;
		std::vector<TypeP> targs;
		quiet++;
		bool ok = true;
		if (!c->typeArgs.empty()) {
			for (auto &ta : c->typeArgs) targs.push_back(resolveSpec(ta.get(), ValueType::NOTYPE, false, c->line, c->col, "a type argument of '" + name + "'"));
			ok = completeTypeArgs(*g, targs, c->line, c->col);
		} else
			ok = inferGeneric(name, g->tparams, *fit->second[0], c->args, expected, c->line, c->col, targs, false, g);
		for (TypeP t : targs) ok = ok && t->k != TK::Invalid;
		ok = ok && checkBounds(*g, targs, c->line, c->col);
		quiet--;
		if (!ok) continue;
		const GenInst *gi = gen::request(g->name, targs);
		if (!gi) { pending = true; continue; }
		auto it = funcs.find(gi->name);
		if (it == funcs.end() || it->second.empty()) { pending = true; continue; }
		fits.push_back(it->second[0]);
	}
	if (c->typeArgs.empty())
		if (VarInfo *vi = lookup(name); vi && vi->kind == VarInfo::Function)
			for (auto &f : vi->funcs) {
				fits.push_back(f);
				defs.push_back(describeFn(*f));
			}
	if (fits.empty()) {
		evalArgs();
		if (pending) return tInvalid(); // an instance is made between two passes
		std::string sigs;
		for (auto &d : defs) sigs += "  " + d + "\n";
		err("overload-resolution", "no overload of '" + name + "' takes (" + argTypes(c->args) + "): every generic one needs its type parameters inferred or written, within its constraints", c->line, c->col, name, "no matching overload")
			.helps.push_back("the overloads are:\n" + sigs.substr(0, sigs.empty() ? 0 : sigs.size() - 1));
		return tInvalid();
	}
	TypeP r = strictUserCall(*this, c, c->args, fits, "'" + name + "'", Resolved::UserFunction, &c->modes);
	if (mono) {
		if (c->res && c->res->decl && gen::instOf(c->res->decl->name)) c->name = c->res->decl->name; // the chosen instance
		c->typeArgs.clear();
	}
	return r;
}

// A call of a generic method: `s.map[str](f)` or `s.map(f)`. `cands` are the methods of that name; one of them has type parameters of its own.
// Without `mono` the call is checked against the signature with the type parameters replaced; with `mono` it calls (and is rewritten to) the
// method instance `map_str`, an ordinary method added to the class between two passes.
// generics 6: the type parameters of a method as a declaration, for the defaults (`define function map[U = str](...)`)
static GenericDecl methodDecl(const std::string &name, const FuncStmt *d) {
	GenericDecl g;
	g.name = g.userName = name;
	g.tparams = d->typeParams;
	g.bounds = d->typeBounds;
	g.defaults = d->typeDefaults;
	return g;
}
TypeP StrictTc::genericMethodCall(MethodCallExpr *m, const std::string &cls, const std::vector<std::shared_ptr<FuncInfo>> &cands, TypeP expected, const std::string &shown, int kind) {
	auto evalArgs = [&]() {
		for (auto *a : m->args)
			expr(isNamed(a) ? static_cast<BinExpr *>(a)->right : a);
	};
	std::shared_ptr<FuncInfo> gf;
	for (auto &c : cands)
		if (c->decl && !c->decl->typeParams.empty()) gf = c;
	if (!gf) { // type arguments on a method that has none
		evalArgs();
		err("generic-arity", "the method '" + m->method + "' has no type parameters: it takes no type arguments", m->line, m->col, m->method, "not generic");
		return tInvalid();
	}
	if (cands.size() > 1) { // generics 3: overloaded generic methods (and plain ones of the name): every candidate that fits contributes, then ordinary overload resolution
		std::vector<std::shared_ptr<FuncInfo>> fits;
		std::vector<std::string> defs;
		bool pending = false;
		for (auto &cand : cands) {
			defs.push_back(describeFn(*cand));
			const FuncStmt *cd = cand->decl;
			if (!cd || cd->typeParams.empty()) {
				if (m->typeArgs.empty()) fits.push_back(cand);
				continue;
			}
			GenericDecl cg = methodDecl(m->method, cd);
			if (!m->typeArgs.empty() && (m->typeArgs.size() < cg.minArgs() || m->typeArgs.size() > cd->typeParams.size())) continue;
			std::vector<TypeP> ta;
			quiet++;
			bool ok = true;
			if (!m->typeArgs.empty()) {
				for (auto &x : m->typeArgs) ta.push_back(resolveSpec(x.get(), ValueType::NOTYPE, false, m->line, m->col, "a type argument of '" + m->method + "'"));
				ok = completeTypeArgs(cg, ta, m->line, m->col);
			} else
				ok = inferGeneric(m->method, cd->typeParams, *cand, m->args, expected, m->line, m->col, ta, false, &cg);
			for (TypeP t : ta) ok = ok && t->k != TK::Invalid;
			ok = ok && checkBoundsOf(m->method, cd->typeParams, cd->typeBounds, ta, m->line, m->col);
			quiet--;
			if (!ok) continue;
			bool open = false;
			for (TypeP t : ta) open = open || gen::hasVar(t);
			if (mono && !open) {
				const MethodInst *mi = gen::requestMethod(cand->owner, cd, ta);
				if (!mi) { pending = true; continue; }
				auto *ms = findMethods(cls, mi->name);
				if (!ms || ms->empty()) { pending = true; continue; }
				fits.push_back((*ms)[0]);
				continue;
			}
			std::map<std::string, TypeP> b;
			for (size_t i = 0; i < cd->typeParams.size() && i < ta.size(); i++) b[cd->typeParams[i]] = ta[i];
			auto spec = std::make_shared<FuncInfo>(*cand);
			for (auto &p : spec->params) p.type = gen::subst(p.type, b);
			if (spec->ret) spec->ret = gen::subst(spec->ret, b);
			if (spec->type) spec->type = gen::subst(spec->type, b);
			if ((spec->ret && spec->ret->k == TK::Invalid) || (spec->type && spec->type->k == TK::Invalid)) { pending = true; continue; }
			fits.push_back(spec);
		}
		if (fits.empty()) {
			evalArgs();
			if (pending) return tInvalid();
			std::string sigs;
			for (auto &d : defs) sigs += "  " + d + "\n";
			err("overload-resolution", "no overload of " + shown + " takes (" + argTypes(m->args) + "): every generic one needs its type parameters inferred or written, within its constraints", m->line, m->col, m->method, "no matching overload")
				.helps.push_back("the overloads are:\n" + sigs.substr(0, sigs.empty() ? 0 : sigs.size() - 1));
			return tInvalid();
		}
		TypeP r = strictUserCall(*this, m, m->args, fits, shown, (Resolved::Kind)kind, nullptr);
		if (mono) {
			if (m->res && m->res->decl && !m->res->decl->genericOrigin.empty()) m->method = m->res->decl->name; // the chosen method instance
			m->typeArgs.clear();
		}
		return r;
	}
	const FuncStmt *d = gf->decl;
	GenericDecl gd = methodDecl(m->method, d);
	std::vector<TypeP> targs;
	if (!m->typeArgs.empty()) {
		if (m->typeArgs.size() < gd.minArgs() || m->typeArgs.size() > d->typeParams.size()) {
			evalArgs();
			err("generic-arity", "the method '" + m->method + "' takes " + argCountText(gd) + " type argument(s), got " + std::to_string(m->typeArgs.size()), m->line, m->col, m->method, "wrong number of type arguments");
			return tInvalid();
		}
		for (auto &ta : m->typeArgs) targs.push_back(resolveSpec(ta.get(), ValueType::NOTYPE, false, m->line, m->col, "a type argument of '" + m->method + "'"));
		if (!completeTypeArgs(gd, targs, m->line, m->col)) { evalArgs(); return tInvalid(); }
	} else if (!inferGeneric(m->method, d->typeParams, *gf, m->args, expected, m->line, m->col, targs, true, &gd)) {
		evalArgs();
		return tInvalid();
	}
	for (TypeP t : targs)
		if (t->k == TK::Invalid) { evalArgs(); return tInvalid(); }
	if (!checkBoundsOf(m->method, d->typeParams, d->typeBounds, targs, m->line, m->col)) {
		evalArgs();
		return tInvalid();
	}
	bool open = false;
	for (TypeP t : targs) open = open || gen::hasVar(t);
	if (mono && !open) {
		const MethodInst *mi = gen::requestMethod(gf->owner, d, targs);
		if (!mi) { evalArgs(); return tInvalid(); }
		std::string where;
		if (auto *ms = findMethods(cls, mi->name, &where)) {
			m->method = mi->name;
			m->typeArgs.clear();
			std::vector<std::shared_ptr<FuncInfo>> one = *ms;
			return strictUserCall(*this, m, m->args, one, shown, (Resolved::Kind)kind, nullptr);
		}
		evalArgs(); // the class does not have the instance yet: the next pass does
		return tInvalid();
	}
	std::map<std::string, TypeP> b;
	for (size_t i = 0; i < d->typeParams.size() && i < targs.size(); i++) b[d->typeParams[i]] = targs[i];
	auto spec = std::make_shared<FuncInfo>(*gf);
	for (auto &p : spec->params) p.type = gen::subst(p.type, b);
	if (spec->ret) spec->ret = gen::subst(spec->ret, b);
	if (spec->type) spec->type = gen::subst(spec->type, b);
	if ((spec->ret && spec->ret->k == TK::Invalid) || (spec->type && spec->type->k == TK::Invalid)) { evalArgs(); return tInvalid(); }
	std::vector<std::shared_ptr<FuncInfo>> one{spec};
	return strictUserCall(*this, m, m->args, one, shown, (Resolved::Kind)kind, nullptr);
}

// ------------------------------------------------------------------ generics 3: narrowing a T value by a type test
// The generic body is checked once with T opaque: `x is int` narrows x to int in the true branch (the false branch keeps T). In an instance the
// same test is decided by the concrete types (T = str: `x is int` is false, the branch is dead code and is neither checked nor emitted).
TypeP StrictTc::genericTestType(const TestInfo &ti) {
	if (!ti.cls.empty()) return tClass(ti.cls);
	if (ti.tested) return tInvalid(); // `x is list[int]` on a T value: not checked while T is opaque, every instance that reaches it checks it (as `x is list`)
	TypeP found = nullptr;
	for (TypeP c : {tNone(), tBool(), tInt(), tFloat(), tStr()})
		if (ti.pick(c)) {
			if (found) return nullptr;
			found = c;
		}
	if (found) return found;
	// list, dict, set, tuple, vector, bytes, range and the fixed-width types: the element types are not known while T is opaque. The branch is not
	// checked here (the type is Invalid, which accepts everything); every instance where the test is true checks it with the real type.
	for (TypeP c : {tList(tInt()), tDict(tStr(), tInt()), tSet(tInt()), tVector(tInt()), tBytes(), tBigInt(), tRange()})
		if (ti.pick(c)) return tInvalid();
	for (const char *fx : {"int8", "int16", "int32", "int64", "uint8", "uint16", "uint32", "uint64", "float32", "byte"})
		if (ti.pick(tFixed(fx))) return tInvalid();
	if (ti.pick(tTuple({tInt()}))) return tInvalid();
	return nullptr;
}

int StrictTc::decideTest(Expr *c) {
	if (!c || c->type != ExprType::BINARY) return -1;
	auto *b = static_cast<BinExpr *>(c);
	if (b->op == TokenType::NOT && b->right) {
		int r = decideTest(b->right);
		return r < 0 ? r : 1 - r;
	}
	if ((b->op == TokenType::AND || b->op == TokenType::OR) && b->left && b->right) {
		int l = decideTest(b->left);
		if (l == -2) return -2;
		if (b->op == TokenType::AND) return l == 0 ? 0 : l == 1 ? decideTest(b->right) : -1;
		return l == 1 ? 1 : l == 0 ? decideTest(b->right) : -1;
	}
	TestInfo ti;
	if (!parseTest(c, ti) || !ti.src || !ti.src->sty) return -1;
	TypeP t = ti.src->sty;
	if (ti.tested) { // `x is list[int]`: the elements decide, at run time (an empty collection fails): only a value of another kind is decided (false)
		if (t->k == TK::Invalid || t->k == TK::Var || t->k == TK::Any || t->k == TK::Json) return -1;
		bool can = false;
		for (TypeP a : t->k == TK::Union ? t->args : std::vector<TypeP>{t}) can = can || ti.pick(a);
		return can ? -1 : (ti.neg ? 1 : 0);
	}
	int r = -1;
	switch (t->k) {
	case TK::Invalid: case TK::Var: case TK::Any: case TK::Json: return -1;
	case TK::Union: {
		size_t n = 0;
		for (TypeP a : t->args) n += ti.pick(a) ? 1 : 0;
		if (n == 0) r = 0;
		else if (n == t->args.size() && ti.cls.empty()) r = 1;
		break;
	}
	case TK::Class:
		if (!ti.cls.empty()) {
			if (t->name == ti.cls || descends(t->name, ti.cls)) r = 1;
			else if (descends(ti.cls, t->name)) // a downcast (`T = Shape`, `x is Circle`): a run-time test, the value is narrowed like any class value
				return -1;
			else r = 0;
			break;
		}
		r = 0;
		break;
	default:
		r = ti.cls.empty() && ti.pick(t) ? 1 : 0;
		break;
	}
	if (r < 0) return r;
	return ti.neg ? 1 - r : r;
}

// `if x is int as i:` inside an instance: a branch whose test is false for the concrete types is removed, a branch that is always taken
// replaces the whole chain (so the dead code is neither checked nor emitted, and "every path returns" sees the live branch)
void StrictTc::pruneDeadBranches(IfStmt *i) {
	auto lit = [&](bool v) {
		auto *e = new BoolExpr(v);
		e->line = i->condition ? i->condition->line : i->line;
		e->col = i->condition ? i->condition->col : i->col;
		e->sty = tBool();
		return e;
	};
	for (int guard = 0; guard < 64; guard++) {
		int d = decideTest(i->condition);
		if (d == 1) {
			i->condition = lit(true);
			i->elifs.clear();
			i->elseBody.clear();
			return;
		}
		if (d != 0) return;
		if (!i->elifs.empty()) {
			i->condition = i->elifs[0].first;
			i->body = i->elifs[0].second;
			i->elifs.erase(i->elifs.begin());
			checkCondition(i->condition);
			continue;
		}
		if (!i->elseBody.empty()) {
			i->condition = lit(true);
			i->body = i->elseBody;
			i->elseBody.clear();
			return;
		}
		i->condition = lit(false);
		i->body.clear();
		return;
	}
}
