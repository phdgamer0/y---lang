// Stage S2 of `#mode=strict`: interned static types, assignability, and the built-in signature tables.
// The tables are text, one row per signature, parsed once. The method names are checked against the VM's own method
// tables by tests/strict/run.sh (ymm --dump-methods) so a method added to the VM without a row shows up as "uncovered".
#include "ylang/fixed_kinds.hpp"
#include "ylang/strict_sigs.hpp"
#include <algorithm>
#include <cstring>
#include <memory>
#include <set>
#include <sstream>

static const std::map<std::string, TypeP> *gLibNames = nullptr; // while a library's rows are parsed: its class and enum names
static std::set<std::string> &libOpaque() {
	static std::set<std::string> s;
	return s;
}
static std::map<std::string, std::string> &libParents() {
	static std::map<std::string, std::string> m;
	return m;
}
static std::map<std::string, std::map<std::string, TypeP>> &libConstants() {
	static std::map<std::string, std::map<std::string, TypeP>> m;
	return m;
}
bool (*gStrictDescends)(const std::string &, const std::string &) = nullptr;
TypeP (*gStrictClassIter)(const std::string &) = nullptr;
std::string (*gStrictClassDisplay)(const std::string &) = nullptr;
TypeP (*gStrictEnumUnder)(const std::string &) = nullptr;

// ------------------------------------------------------------------ interning
static std::map<std::string, std::unique_ptr<SType>> &pool() {
	static std::map<std::string, std::unique_ptr<SType>> p;
	return p;
}
static TypeP intern(SType t) {
	std::string key = std::to_string((int)t.k) + "|" + t.name + "|" + (t.flex ? "f" : "") + "|";
	for (TypeP a : t.args)
		key += std::to_string((size_t)a) + ",";
	key += "|" + std::to_string((size_t)t.ret);
	auto &p = pool();
	auto it = p.find(key);
	if (it != p.end())
		return it->second.get();
	auto up = std::make_unique<SType>(std::move(t));
	TypeP r = up.get();
	p[key] = std::move(up);
	return r;
}
static TypeP simple(TK k, const char *name = "") {
	SType t;
	t.k = k;
	t.name = name;
	return intern(t);
}
TypeP tInvalid() { static TypeP t = simple(TK::Invalid); return t; }
TypeP tInt() { static TypeP t = simple(TK::Int); return t; }
TypeP tFloat() { static TypeP t = simple(TK::Float); return t; }
TypeP tBool() { static TypeP t = simple(TK::Bool); return t; }
TypeP tStr() { static TypeP t = simple(TK::Str); return t; }
TypeP tBigInt() { static TypeP t = simple(TK::BigInt); return t; }
TypeP tFixed(const std::string &n) { return simple(TK::Fixed, n.c_str()); }
TypeP tNone() { static TypeP t = simple(TK::None); return t; }
TypeP tBytes() { static TypeP t = simple(TK::Bytes); return t; }
TypeP tJson() { static TypeP t = simple(TK::Json); return t; }
TypeP tSlice() { static TypeP t = simple(TK::Slice); return t; }
TypeP tRange() { static TypeP t = simple(TK::Range); return t; } // element type unknown (a declared `range`)
TypeP tRangeOf(TypeP elem) { // S22: element type follows the bounds and step (int, or float when any is float)
	SType t;
	t.k = TK::Range;
	t.args = {elem};
	return intern(t);
}
TypeP tAny(const std::string &name) {
	SType t;
	t.k = TK::Any;
	t.name = name;
	return intern(t);
}
static TypeP cont(TK k, std::vector<TypeP> a) {
	SType t;
	t.k = k;
	t.args = std::move(a);
	for (TypeP x : t.args)
		if (x->k == TK::Invalid)
			return tInvalid();
	return intern(t);
}
TypeP tList(TypeP e) { return cont(TK::List, {e}); }
static TypeP tagged(TK k, std::vector<TypeP> a, const std::string &name) {
	for (TypeP x : a)
		if (x->k == TK::Invalid)
			return tInvalid();
	SType t;
	t.k = k;
	t.args = std::move(a);
	t.name = name;
	return intern(t);
}
TypeP tStack(TypeP e, long long n) { return tagged(TK::List, {e}, "stack_array:" + std::to_string(n)); }
TypeP tSpan(TypeP e) { return tagged(TK::List, {e}, "span"); }
TypeP tBitset(long long n) { return tagged(TK::List, {tBool()}, "bitset:" + std::to_string(n)); }
TypeP tOrdered(TypeP k, TypeP v) { return tagged(TK::Dict, {k, v}, "ordered"); }
bool isStackArray(TypeP t) { return t && t->k == TK::List && t->name.compare(0, 12, "stack_array:") == 0; }
bool isSpan(TypeP t) { return t && t->k == TK::List && t->name == "span"; }
bool isBitset(TypeP t) { return t && t->k == TK::List && t->name.compare(0, 7, "bitset:") == 0; }
bool isOrdered(TypeP t) { return t && t->k == TK::Dict && t->name == "ordered"; }
long long nativeSize(TypeP t) { return t ? atoll(t->name.c_str() + t->name.find(':') + 1) : 0; }
TypeP tSet(TypeP e) { return cont(TK::Set, {e}); }
TypeP tVector(TypeP e) { return cont(TK::Vector, {e}); }
TypeP tDict(TypeP k, TypeP v) { return cont(TK::Dict, {k, v}); }
TypeP tTuple(const std::vector<TypeP> &e) { return cont(TK::Tuple, e); }
TypeP tPair(TypeP k, TypeP v) { return cont(TK::Pair, {k, v}); }
// the value of a variadic parameter `*xs: T`: a tuple of any length, every element a T
TypeP tVarTuple(TypeP e) {
	if (e->k == TK::Invalid) return e;
	SType t;
	t.k = TK::Tuple;
	t.args = {e};
	t.flex = true;
	return intern(t);
}
TypeP tVar(const std::string &n) { return simple(TK::Var, n.c_str()); }
// a constrained type parameter (`[T: int | float]`): args are the allowed types
TypeP tVarBound(const std::string &n, const std::vector<TypeP> &allowed) {
	if (allowed.empty()) return tVar(n);
	SType t;
	t.k = TK::Var;
	t.name = n;
	t.args = allowed;
	return intern(t);
}
// generics 4: `[T: has __plus__ and __less__]`: the operator methods are kept as marker types `has:__plus__` in the args of the type parameter
TypeP tVarHas(const std::string &n, const std::vector<std::string> &names, const std::vector<std::pair<std::string, TypeP>> &methods) {
	if (names.empty()) return tVar(n);
	SType t;
	t.k = TK::Var;
	t.name = n;
	for (auto &m : names) {
		const std::pair<std::string, TypeP> *sig = nullptr;
		for (auto &mm : methods)
			if (mm.first == m) sig = &mm;
		if (!sig) {
			t.args.push_back(tAny("has:" + m));
			continue;
		}
		SType mk; // generics 6: the method marker keeps the signature: args = parameters, ret = result
		mk.k = TK::Any;
		mk.name = "has:" + m;
		mk.args = sig->second->args;
		mk.ret = sig->second->ret;
		t.args.push_back(intern(mk));
	}
	return intern(t);
}
std::vector<std::string> varHas(TypeP v) {
	std::vector<std::string> r;
	if (v && v->k == TK::Var)
		for (TypeP a : v->args)
			if (a->k == TK::Any && a->name.compare(0, 4, "has:") == 0) r.push_back(a->name.substr(4));
	return r;
}
std::vector<std::pair<std::string, TypeP>> varHasMethods(TypeP v) {
	std::vector<std::pair<std::string, TypeP>> r;
	if (v && v->k == TK::Var)
		for (TypeP a : v->args)
			if (a->k == TK::Any && a->name.compare(0, 4, "has:") == 0 && a->ret) r.push_back({a->name.substr(4), tFunc(a->args, a->ret)});
	return r;
}
TypeP varBound(TypeP v) { // the type every value of a constrained type parameter has (null when there is no constraint)
	if (!v || v->k != TK::Var || v->args.empty()) return nullptr;
	if (v->args[0]->k == TK::Any && v->args[0]->name.compare(0, 4, "has:") == 0) return nullptr; // an operator constraint is no type
	return v->args.size() == 1 ? v->args[0] : tUnion(v->args);
}
TypeP tClass(const std::string &n) {
	SType t;
	t.k = TK::Class;
	t.name = n;
	return intern(t);
}
TypeP tClassArgs(const std::string &n, const std::vector<TypeP> &args) { // Task[R], Channel[T], Mutex[T], Atomic[T]
	SType t;
	t.k = TK::Class;
	t.name = n;
	t.args = args;
	return intern(t);
}
TypeP tClassObj(const std::string &n) {
	SType t;
	t.k = TK::ClassObj;
	t.name = n;
	return intern(t);
}
TypeP tEnum(const std::string &n) {
	SType t;
	t.k = TK::Enum;
	t.name = n;
	return intern(t);
}
TypeP strictEnumUnder(TypeP t) {
	if (t->k != TK::Enum)
		return t;
	TypeP u = gStrictEnumUnder ? gStrictEnumUnder(t->name) : nullptr;
	return u ? u : tInt();
}
TypeP tModule(const std::string &n) {
	SType t;
	t.k = TK::Module;
	t.name = n;
	return intern(t);
}
TypeP tFunc(const std::vector<TypeP> &params, TypeP ret) {
	SType t;
	t.k = TK::Func;
	t.args = params;
	t.ret = ret;
	for (TypeP x : params)
		if (x->k == TK::Invalid)
			return tInvalid();
	if (ret->k == TK::Invalid)
		return tInvalid();
	return intern(t);
}
static std::string sortKey(TypeP t) { return t->k == TK::None ? "\x7f" : std::to_string((int)t->k) + t->str(); }
TypeP tUnion(const std::vector<TypeP> &alts, bool flex) {
	std::vector<TypeP> flat;
	for (TypeP a : alts) {
		if (a->k == TK::Invalid)
			return tInvalid();
		if (a->k == TK::Union)
			for (TypeP b : a->args)
				flat.push_back(b);
		else
			flat.push_back(a);
	}
	std::sort(flat.begin(), flat.end(), [](TypeP x, TypeP y) { return sortKey(x) < sortKey(y); });
	flat.erase(std::unique(flat.begin(), flat.end()), flat.end());
	if (flat.size() == 1)
		return flat[0];
	SType t;
	t.k = TK::Union;
	t.args = std::move(flat);
	t.flex = flex;
	return intern(t);
}
TypeP strictMapType(TypeP t, const std::function<TypeP(TypeP)> &to) {
	if (!t)
		return t;
	if (TypeP r = to(t))
		return r;
	SType n = *t;
	for (TypeP &a : n.args)
		a = strictMapType(a, to);
	n.ret = strictMapType(t->ret, to);
	if (n.args == t->args && n.ret == t->ret)
		return t;
	return t->k == TK::Union ? tUnion(n.args, t->flex) : intern(std::move(n));
}
TypeP tOptional(TypeP t) { return t->k == TK::Invalid ? t : tUnion({t, tNone()}); }
TypeP tWithoutNone(TypeP t) {
	if (t->k != TK::Union)
		return t;
	std::vector<TypeP> r;
	for (TypeP a : t->args)
		if (a->k != TK::None)
			r.push_back(a);
	return r.empty() ? tInvalid() : tUnion(r, t->flex);
}
bool SType::hasNone() const {
	if (k == TK::None)
		return true;
	if (k == TK::Union)
		for (TypeP a : args)
			if (a->k == TK::None)
				return true;
	return false;
}
std::string SType::str() const {
	auto list = [&](const char *open) {
		std::string s = open;
		for (size_t i = 0; i < args.size(); i++)
			s += (i ? ", " : "") + args[i]->str();
		return s + "]";
	};
	switch (k) {
	case TK::Invalid: return "<error>";
	case TK::Int: return "int";
	case TK::Float: return "float";
	case TK::Bool: return "bool";
	case TK::Str: return "str";
	case TK::BigInt: return "bigint";
	case TK::Fixed: return name;
	case TK::None: return "None";
	case TK::Bytes: return "bytes";
	case TK::Json: return "json";
	case TK::Slice: return "slice";
	case TK::Range: return args.empty() ? "range" : list("range[");
	case TK::List:
		if (name.compare(0, 12, "stack_array:") == 0) return "stack_array[" + args[0]->str() + ", " + name.substr(12) + "]";
		if (name == "span") return "span[" + args[0]->str() + "]";
		if (name.compare(0, 7, "bitset:") == 0) return "bitset[" + name.substr(7) + "]";
		return list("list[");
	case TK::Set: return list("set[");
	case TK::Vector: return list("vector[");
	case TK::Dict: return name == "ordered" ? list("ordered_map[") : list("dict[");
	case TK::Pair: return list("pair[");
	case TK::Tuple: return flex ? "tuple[" + args[0]->str() + ", ...]" : list("tuple[");
	case TK::Class:
		if (!args.empty() && (name == "task" || name == "thread" || name == "channel" || name == "mutex" || name == "rwlock" || name == "atomic")) return (name == "rwlock" ? std::string("RwLock") : std::string(1, (char)(name[0] - 32)) + name.substr(1)) + "[" + args[0]->str() + "]";
		return name == "path" ? "Path" : name == "permission" ? "Permission" : name == "serial" ? "Serial" : name == "outstream" ? "OutStream" : name == "instream" ? "InStream" : gStrictClassDisplay ? gStrictClassDisplay(name) : name; // the FileStream types are written with a capital
	case TK::ClassObj: return name.empty() ? "class" : "class[" + name + "]";
	case TK::Enum: return name;
	case TK::Var: return name;
	case TK::Module: return "module " + name;
	case TK::Any: {
		std::string s = name.empty() ? "any" : name;
		return args.empty() ? s : s + list("[");
	}
	case TK::Union: {
		std::string s;
		for (size_t i = 0; i < args.size(); i++)
			s += (i ? " | " : "") + args[i]->str();
		return s;
	}
	case TK::Func: {
		std::string s = "function[(";
		for (size_t i = 0; i < args.size(); i++)
			s += (i ? ", " : "") + args[i]->str();
		return s + ") -> " + ret->str() + "]";
	}
	}
	return "?";
}

// ------------------------------------------------------------------ relations
static bool classAssignable(const std::string &from, const std::string &to) {
	if (from == to)
		return true;
	for (auto p = libParents().find(from); p != libParents().end(); p = libParents().find(p->second)) // a library class and its parents
		if (p->second == to)
			return true;
	return gStrictDescends && gStrictDescends(from, to);
}
bool strictJsonFits(TypeP t) {
	switch (t->k) {
	case TK::Invalid: case TK::Json: case TK::None: case TK::Bool: case TK::Int: case TK::BigInt: case TK::Float: case TK::Str: return true;
	case TK::Fixed: return t->name != "ptr"; // int8 .. uint64, float32, float64: written as the int / float with the same value
	case TK::List: return strictJsonFits(t->args[0]);
	case TK::Dict: return t->args[0]->k == TK::Str && strictJsonFits(t->args[1]);
	case TK::Union:
		for (TypeP a : t->args)
			if (!strictJsonFits(a))
				return false;
		return true;
	case TK::Enum: return strictJsonFits(strictEnumUnder(t));
	default: return false;
	}
}
bool strictAssignable(TypeP from, TypeP to) {
	if (from == to || from->k == TK::Invalid || to->k == TK::Invalid)
		return true;
	if (to->k == TK::Any)
		return true;
	if (from->k == TK::Var && to->k != TK::Var) { // a constrained T fits where its constraint fits
		TypeP b = varBound(from);
		return b && strictAssignable(b, to);
	}
	if (to->k == TK::Json)
		return strictJsonFits(from);
	if (to->k == TK::Union) {
		if (from->k == TK::Union) {
			if (from->flex)
				for (TypeP a : to->args)
					if (a->k == TK::Int || a->k == TK::Float)
						return true;
			for (TypeP a : from->args)
				if (!strictAssignable(a, to))
					return false;
			return true;
		}
		for (TypeP a : to->args)
			if (strictAssignable(from, a))
				return true;
		return false;
	}
	if (from->k == TK::Union) {
		if (from->flex && (to->k == TK::Int || to->k == TK::Float))
			return true;
		for (TypeP a : from->args)
			if (!strictAssignable(a, to))
				return false;
		return true;
	}
	if (from->k == TK::Int && (to->k == TK::Float || to->k == TK::BigInt))
		return true;
	if (isSpan(to) && from->k == TK::List && (from->name.empty() || isStackArray(from) || isSpan(from)) && from->args[0] == to->args[0]) // a list, a stack_array or a span goes where a span is wanted
		return true;
	if ((to->k == TK::Vector || to->k == TK::List) && from->k == to->k && to->args.size() == 1 && from->args.size() == 1 && to->args[0]->k == TK::Any && to->args[0]->name == "num" && from->name == to->name && from->args[0]->isNum()) // `vector[num]` of a library's parameter, inside a list or a union: a vector of any numbers
		return true;
	if (from->k == TK::Range && to->k == TK::Range)
		return to->args.empty() || (!from->args.empty() && from->args[0] == to->args[0]);
	if (from->k == TK::Class && to->k == TK::Class) {
		if (!from->args.empty() && !to->args.empty()) // Channel[int] is not a Channel[float]: invariant (a bare `task` from current_task() fits any Task[R])
			return from->name == to->name && from->args.size() == to->args.size() && (from->args[0]->k == TK::Any || to->args[0]->k == TK::Any || (strictAssignable(from->args[0], to->args[0]) && strictAssignable(to->args[0], from->args[0])));
		return classAssignable(from->name, to->name);
	}
	if (from->k == TK::ClassObj && to->k == TK::ClassObj) // class[Dog] goes where class[Animal] (or any class) is wanted
		return to->name.empty() || (!from->name.empty() && classAssignable(from->name, to->name));
	if (from->k == TK::Tuple && to->k == TK::Tuple && to->flex) { // tuple[int, str] / tuple[int, ...] into tuple[T, ...]
		for (TypeP e : from->args)
			if (!strictAssignable(e, to->args[0]))
				return false;
		return true;
	}
	// an enum member is its int / str at run time: it goes where that is wanted. Into an enum only an enum fits, and only
	// one whose members are all members of `to` (a derived enum adds members, so the parent's members fit the child, not the reverse).
	if (from->k == TK::Enum && to->k == TK::Enum)
		return gStrictDescends && gStrictDescends(to->name, from->name);
	if (from->k == TK::Enum)
		return strictAssignable(strictEnumUnder(from), to);
	return false;
}
// generics 7: is the type `m` the excluded type `et` itself, or a subclass of it (`not Shape` excludes Circle)? int is not float here (no widening), an enum is not its int
bool strictExcludedBy(TypeP m, TypeP et) {
	if (et->k == TK::Union) {
		for (TypeP a : et->args)
			if (strictExcludedBy(m, a)) return true;
		return false;
	}
	if (m == et) return true;
	if (m->k == TK::Int && et->k != TK::Int) return false;
	if (m->k == TK::Enum && et->k != TK::Enum) return false;
	return m->k != TK::Var && strictAssignable(m, et);
}
TypeP strictJoin(TypeP a, TypeP b) {
	if (a == b)
		return a;
	if (a->k == TK::Invalid)
		return b;
	if (b->k == TK::Invalid)
		return a;
	if (strictAssignable(a, b) && a->k != TK::Int)
		return b;
	if (strictAssignable(b, a) && b->k != TK::Int)
		return a;
	return nullptr;
}
TypeP strictIterElem(TypeP c) {
	switch (c->k) {
	case TK::List:
	case TK::Set:
	case TK::Vector:
		return c->args[0];
	case TK::Dict:
		return c->args[0];
	case TK::Range:
		return c->args.empty() ? tUnion({tInt(), tFloat()}) : c->args[0];
	case TK::Str:
		return tStr();
	case TK::Bytes:
		return tFixed("uint8");
	case TK::Tuple: {
		if (c->args.empty())
			return tInvalid();
		TypeP r = c->args[0];
		bool same = true;
		for (TypeP a : c->args)
			same &= a == r;
		return same ? r : tUnion(c->args);
	}
	case TK::Class:
		if (c->name == "file")
			return tStr(); // `for line in f`
		if (c->name == "channel")
			return c->args.empty() ? tAny("") : c->args[0]; // `for v in ch`
		return gStrictClassIter ? gStrictClassIter(c->name) : nullptr;
	default:
		return nullptr;
	}
}

// ------------------------------------------------------------------ patterns
bool strictUnify(TypeP p, TypeP a, Bindings &b) {
	if (a->k == TK::Invalid || p->k == TK::Invalid)
		return true;
	if (p->k == TK::Any) {
		const std::string &n = p->name;
		if (n.empty())
			return true;
		if (n == "function") // a library parameter typed `function`
			return a->k == TK::Func;
		if (n == "num")
			return a->isNum() || (a->k == TK::Union && !a->args.empty() && std::all_of(a->args.begin(), a->args.end(), [](TypeP x) { return x->isNum(); })); // `[1, 2.5]` is int | float
		if (n == "xnum") // an int, float, bigint or fixed-width number (range bounds)
			return a->isNum() || a->k == TK::Fixed;
		if (n == "sized")
			return a->k == TK::List || a->k == TK::Set || a->k == TK::Dict || a->k == TK::Tuple || a->k == TK::Str || a->k == TK::Range || a->k == TK::Vector || a->k == TK::Bytes || a->k == TK::Pair || (a->k == TK::Class && a->name == "file");
		if (n == "iter" || n == "seq" || n == "cont") {
			if (isStackArray(a) || isBitset(a) || isSpan(a) || isOrdered(a)) // the library functions want a list: `a.to_list()` (docs/native-types.md)
				return false;
			if (n == "seq" && a->k != TK::List && a->k != TK::Tuple)
				return false;
			if (n == "iter" && a->k == TK::Dict) // list, tuple, set, min and max have a row for a dict (its keys); the others raise TypeError in the VM
				return false;
			if (n == "cont" && a->k != TK::List && a->k != TK::Tuple && a->k != TK::Set && a->k != TK::Range) // `pair(...)` takes containers, not a str or a dict (TypeError in the VM)
				return false;
			TypeP e = strictIterElem(a);
			if (!e)
				return false;
			return strictUnify(p->args[0], e, b);
		}
		if (n == "self") { // a parameter of the receiver's own type (`clamp`): the caller stored it under "$self"
			auto self = b.v.find("$self");
			return self == b.v.end() || strictAssignable(a, self->second);
		}
		if (n == "fx" && a->k != TK::Fixed) // a fixed-width number: the result has the same type
			return false;
		// a type variable
		auto it = b.v.find(n);
		if (it == b.v.end()) {
			b.v[n] = a;
			return true;
		}
		if (it->second == a || strictAssignable(a, it->second))
			return true;
		if (strictAssignable(it->second, a)) {
			it->second = a;
			return true;
		}
		return false;
	}
	if (p->k == TK::Union) {
		for (TypeP alt : p->args) {
			Bindings copy = b;
			if (strictUnify(alt, a, copy)) {
				b = std::move(copy);
				return true;
			}
		}
		if (a->k == TK::Union) { // every member of the argument's union fits some member of the parameter's
			Bindings copy = b;
			if (!std::all_of(a->args.begin(), a->args.end(), [&](TypeP m) { return strictUnify(p, m, copy); }))
				return false;
			b = std::move(copy);
			return true;
		}
		return false;
	}
	switch (p->k) {
	case TK::List:
	case TK::Set:
	case TK::Vector:
	case TK::Dict:
	case TK::Pair:
	case TK::Tuple:
		if (a->k != p->k)
			return false;
		if ((p->k == TK::List || p->k == TK::Dict) && a->name != p->name) // stack_array / span / bitset / ordered_map are not the plain list / dict of a signature
			return false;
		if (p->k == TK::Tuple && p->flex) { // tuple[T, ...]: a tuple of any length whose elements all fit T
			for (TypeP e : a->args)
				if (!strictUnify(p->args[0], e, b))
					return false;
			return true;
		}
		if (a->args.size() != p->args.size() || (p->k == TK::Tuple && a->flex != p->flex))
			return false;
		for (size_t i = 0; i < p->args.size(); i++)
			if (!strictUnify(p->args[i], a->args[i], b))
				return false;
		return true;
	case TK::Class:
		if (p->args.empty())
			return strictAssignable(a, p);
		if (a->k != TK::Class || a->name != p->name || a->args.empty())
			return false;
		return strictUnify(p->args[0], a->args[0], b);
	case TK::Func:
		if (a->k != TK::Func || a->args.size() != p->args.size())
			return false;
		for (size_t i = 0; i < p->args.size(); i++)
			if (!strictUnify(p->args[i], a->args[i], b) && !(b.lib && strictAssignable(p->args[i], a->args[i])))
				return false;
		return (b.lib && p->ret->k == TK::None) || strictUnify(p->ret, a->ret, b);
	default:
		return strictAssignable(a, p);
	}
}
TypeP strictSubst(TypeP p, const Bindings &b, TypeP self) {
	switch (p->k) {
	case TK::Any: {
		if (p->name == "self")
			return self;
		auto it = b.v.find(p->name);
		return it == b.v.end() ? tInvalid() : it->second;
	}
	case TK::List: return tList(strictSubst(p->args[0], b, self));
	case TK::Set: return tSet(strictSubst(p->args[0], b, self));
	case TK::Vector: return tVector(strictSubst(p->args[0], b, self));
	case TK::Dict: return tDict(strictSubst(p->args[0], b, self), strictSubst(p->args[1], b, self));
	case TK::Pair: return tPair(strictSubst(p->args[0], b, self), strictSubst(p->args[1], b, self));
	case TK::Tuple: {
		std::vector<TypeP> e;
		e.reserve(p->args.size());
		for (TypeP x : p->args)
			e.push_back(strictSubst(x, b, self));
		return p->flex ? tVarTuple(e[0]) : tTuple(e);
	}
	case TK::Union: {
		std::vector<TypeP> e;
		e.reserve(p->args.size());
		for (TypeP x : p->args)
			e.push_back(strictSubst(x, b, self));
		return tUnion(e);
	}
	case TK::Func: {
		std::vector<TypeP> e;
		e.reserve(p->args.size());
		for (TypeP x : p->args)
			e.push_back(strictSubst(x, b, self));
		return tFunc(e, strictSubst(p->ret, b, self));
	}
	case TK::Class:
		return p->args.empty() ? p : tClassArgs(p->name, {strictSubst(p->args[0], b, self)});
	default:
		return p;
	}
}

// ------------------------------------------------------------------ the tables
// Row grammar:  [!]scope.name(param, ...) -> result      `!` mutates the receiver; `T?` optional; `*T` repeats
// scope: empty = global function, `@Mod` = module function, otherwise a receiver pattern.
// `seq[T]` is a list or a tuple. Types: int float bool str bigint None range any num sized iter[T] seq[T] self
// list[T] set[T] dict[K,V] tuple[A,B] function[(A) -> R] and unions `A | B`; T K V U W are variables.
// Several strings side by side: before MSVC 14.51 (Visual Studio 2022) one of more than 16,380 bytes is an error (C2026).
static const char *kRows = R"ROWS(
# ---- global functions
# concurrency (VM only, docs/concurrency.md): handles are opaque classes, the element types of Channel[T] / Task / Mutex / Atomic are erased to any
.__spawn(fn: any, *args: any) -> task[any]
.__spawn_block(fn: any) -> task[any]
.__spawn_detached(fn: any, *args: any) -> None
.__spawn_block_detached(fn: any) -> None
.current_task() -> task[any]
.yield() -> None
.sleep(seconds: num) -> None
.__shield_end() -> None
.Channel(*args: any) -> channel[any]
.Mutex(*args: any) -> mutex[any]
.RwLock(*args: any) -> rwlock[any]
.__spawn_at(worker: int, fn: any, *args: any) -> task[any]
.__spawn_block_at(worker: int, fn: any) -> task[any]
.__thread_block(fn: any) -> thread[any]
.Atomic(*args: any) -> atomic[any]
.__select_new(flag: bool, arms: any) -> selecth
.__ffi_bind(id: int, spec: str) -> int
.__ffi_struct(id: int, name: str, spec: any) -> int
.println(*values: any, sep: str = " ") -> None
.print(*values: any, sep: str = " ") -> None
.eprintln(*values: any, sep: str = " ") -> None
.eprint(*values: any, sep: str = " ") -> None
.length(value: sized) -> int
.input() -> str
.input(prompt: any) -> str
.input(prompt: any, kind: bool) -> bool
.input(prompt: any, kind: int) -> int
.input(prompt: any, kind: float) -> float
.input(prompt: any, kind: any) -> str
.int() -> int
.int(value: any) -> int
.float() -> float
.float(value: any) -> float
.bool(value: any) -> bool
.bigint(value: any) -> bigint
.int8(value: any) -> int8
.c_char(value: any) -> int8
.int16(value: any) -> int16
.int32(value: any) -> int32
.int64(value: any) -> int64
.uint8(value: any) -> uint8
.uint16(value: any) -> uint16
.uint32(value: any) -> uint32
.uint64(value: any) -> uint64
.byte(value: any) -> uint8
.float32(value: any) -> float32
.float64(value: any) -> float64
.string() -> str
.string(value: any) -> str
.list(items: iter[T]) -> list[T]
.list(items: dict[K, V]) -> list[K]
.list(items: int) -> list[int]
.list(items: float) -> list[float]
.list(items: bool) -> list[bool]
.list(a: T, b: T, *rest: T) -> list[T]
.bytes() -> bytes
.bytes(source: int) -> bytes
.bytes(source: str) -> bytes
.bytes(source: bytes) -> bytes
.bytes(source: iter[uint8]) -> bytes
.bytes(source: iter[int]) -> bytes
.set(items: iter[T]) -> set[T]
.set(items: dict[K, V]) -> set[K]
.set(a: T, b: T, *rest: T) -> set[T]
.pair(key: cont[K], value: cont[V]) -> pair[K, V]
.dict(pair: pair[K, V], *pairs: pair[K, V]) -> dict[K, V]
.typeof(value: any) -> str
.isConst(value: any) -> bool
.isLocked(value: any) -> bool
.repr(value: any) -> str
.exit() -> None
.exit(code: int) -> None
.range(stop: num) -> range
.range(start: num, stop: num) -> range
.range(start: num, stop: num, step: num) -> range
.range(stop: xnum) -> range
.range(start: xnum, stop: xnum) -> range
.range(start: xnum, stop: xnum, step: xnum) -> range
.max(a: int, b: int, c: int?) -> int
.max(a: int | float, b: int | float) -> int | float
.max(a: int | float, b: int | float, c: int | float) -> int | float
.max(a: float, b: float, c: float?) -> float
.max(a: str, b: str) -> str
.max(items: iter[int]) -> int
.max(items: iter[int | float]) -> int | float
.max(items: iter[float]) -> float
.max(items: iter[str]) -> str
.max(items: dict[K, V]) -> K
.min(a: int, b: int, c: int?) -> int
.min(a: int | float, b: int | float) -> int | float
.min(a: int | float, b: int | float, c: int | float) -> int | float
.min(a: float, b: float, c: float?) -> float
.min(a: str, b: str) -> str
.min(items: iter[int]) -> int
.min(items: iter[int | float]) -> int | float
.min(items: iter[float]) -> float
.min(items: iter[str]) -> str
.min(items: dict[K, V]) -> K
.sum(items: iter[int]) -> int
.sum(items: iter[int], *more: iter[int]) -> int
.sum(items: iter[list[T]]) -> list[T]
.sum(items: bytes) -> int
.min(items: bytes) -> uint8
.max(items: bytes) -> uint8
.sum(items: iter[int | float]) -> int | float
.sum(items: iter[float]) -> float
.sum(items: iter[float], *more: iter[float]) -> float
.abs(x: int) -> int
.abs(x: int | float) -> int | float
.abs(x: float) -> float
.abs(x: bigint) -> bigint
.abs(x: fx) -> fx
.max(a: fx, b: fx, c: fx?) -> fx
.min(a: fx, b: fx, c: fx?) -> fx
.max(items: iter[fx]) -> fx
.min(items: iter[fx]) -> fx
.sum(items: iter[fx]) -> fx
.round(x: num) -> int
.round(x: float, digits: int) -> int | float
.round(x: int, digits: int) -> int | float
.chr(code: int) -> str
.ord(char: str) -> int
.divmod(a: int, b: int) -> tuple[int, int]
.divmod(a: bigint, b: bigint) -> tuple[bigint, bigint]
.divmod(a: num, b: num) -> tuple[float, float]
.clamp(x: int, lo: int, hi: int) -> int
.clamp(x: float, lo: float, hi: float) -> float
.tuple(items: iter[T]) -> tuple[T, ...]
.tuple(items: dict[K, V]) -> tuple[K, ...]
.tuple(a: T, b: T, *rest: T) -> tuple[T, ...]
.sorted(items: iter[T]) -> list[T]
.sorted(items: iter[T], reverse: bool = false) -> list[T]
.reversed(items: iter[T]) -> list[T]
.enumerate(items: iter[T]) -> list[tuple[int, T]]
.enumerate(items: iter[T], start: int) -> list[tuple[int, T]]
.any(items: iter[T]) -> bool
.all(items: iter[T]) -> bool
.zip(a: iter[A], b: iter[B]) -> list[tuple[A, B]]
.zip(a: iter[A], b: iter[B], c: iter[C]) -> list[tuple[A, B, C]]
.swap(a: T, b: T) -> None
.__format__(value: any, spec: str) -> str

# ---- sequences (list and tuple)
list[T].get(index: int) -> T | None
list[T].get(index: int, default: T) -> T
seq[T].count(value: T) -> int
seq[T].index(value: T) -> int
seq[T].sum() -> T
seq[T].min() -> T
seq[T].max() -> T
seq[T].average() -> float
seq[T].median() -> T | float
seq[T].mode() -> T
seq[T].stddev() -> float
seq[T].variance() -> float
seq[T].product() -> T
seq[T].minmax() -> tuple[T, T]
seq[T].sorted() -> self
seq[T].sorted(reverse: bool = false) -> self
seq[T].join() -> str
seq[T].join(sep: str) -> str
seq[T].first() -> T
seq[T].last() -> T
seq[T].is_empty() -> bool
seq[T].is_sorted() -> bool
seq[T].contains(value: T) -> bool
seq[T].contains_all(items: iter[T]) -> bool
seq[T].contains_any(items: iter[T]) -> bool
seq[T].starts_with(prefix: iter[T]) -> bool
seq[T].ends_with(suffix: iter[T]) -> bool
seq[T].all() -> bool
seq[T].any() -> bool
seq[T].none() -> bool
seq[T].all(fn: function[(T) -> bool]) -> bool
seq[T].any(fn: function[(T) -> bool]) -> bool
seq[T].none(fn: function[(T) -> bool]) -> bool
seq[T].All_Of(fn: function[(T) -> bool]) -> bool
seq[T].Any_Of(fn: function[(T) -> bool]) -> bool
seq[T].None_Of(fn: function[(T) -> bool]) -> bool
seq[T].One_Of(fn: function[(T) -> bool]) -> bool
seq[T].binary_search(value: T) -> int
seq[T].find(fn: function[(T) -> bool]) -> T | None
seq[T].find_index(fn: function[(T) -> bool]) -> int
seq[T].find_last(fn: function[(T) -> bool]) -> T | None
seq[T].index_of_all(value: T) -> list[int]
seq[T].max_by(fn: function[(T) -> U]) -> T
seq[T].min_by(fn: function[(T) -> U]) -> T
seq[T].sum_by(fn: function[(T) -> U]) -> U
seq[T].count_by(fn: function[(T) -> U]) -> dict[U, int]
seq[T].group_by(fn: function[(T) -> U]) -> dict[U, list[T]]
seq[T].fold(init: U, fn: function[(U, T) -> U]) -> U
seq[T].reduce(fn: function[(T, T) -> T]) -> T
seq[T].reduce(fn: function[(U, T) -> U], init: U) -> U
list[T].scan(fn: function[(U, T) -> U], init: U) -> list[U]
seq[T].each(fn: function[(T) -> None]) -> self
seq[T].to_list() -> list[T]
seq[T].to_set() -> set[T]
seq[tuple[K, V]].to_dict() -> dict[K, V]
list[T].chunk(size: int) -> list[list[T]]
list[T].partition(fn: function[(T) -> bool]) -> list[list[T]]
seq[T].copy() -> self
seq[list[U]].transpose() -> list[list[U]]
# ---- tuples: the methods that change the length give a tuple of any length (probed on the VM: they return a tuple)
tuple[T, ...].take(n: int) -> tuple[T, ...]
tuple[T, ...].drop(n: int) -> tuple[T, ...]
tuple[T, ...].sample(n: int) -> tuple[T, ...]
tuple[T, ...].reversed() -> tuple[T, ...]
tuple[T, ...].reverse() -> tuple[T, ...]
tuple[T, ...].map(fn: function[(T) -> U]) -> tuple[U, ...]
tuple[T, ...].select(fn: function[(T) -> bool]) -> tuple[T, ...]
tuple[T, ...].reject(fn: function[(T) -> bool]) -> tuple[T, ...]
tuple[T, ...].filter(fn: function[(T) -> bool]) -> tuple[T, ...]
tuple[T, ...].take_while(fn: function[(T) -> bool]) -> tuple[T, ...]
tuple[T, ...].drop_while(fn: function[(T) -> bool]) -> tuple[T, ...]
tuple[T, ...].sorted_by(fn: function[(T) -> U]) -> tuple[T, ...]
tuple[T, ...].cumsum() -> tuple[T, ...]
tuple[T, ...].diff() -> tuple[T, ...]
tuple[T, ...].scan(fn: function[(U, T) -> U], init: U) -> tuple[U, ...]
tuple[T, ...].flat_map(fn: function[(T) -> list[U]]) -> tuple[U, ...]
tuple[T, ...].windows(size: int) -> tuple[tuple[T, ...], ...]
tuple[T, ...].pairs() -> tuple[tuple[T, T], ...]
tuple[T, ...].enumerate() -> tuple[tuple[int, T], ...]
tuple[T, ...].enumerate(start: int) -> tuple[tuple[int, T], ...]
tuple[T, ...].zip(other: iter[U]) -> tuple[tuple[T, U], ...]
tuple[T, ...].partition(fn: function[(T) -> bool]) -> list[tuple[T, ...]]

# ---- list only (the length of a tuple is part of its type, so these have no tuple row)
list[T].enumerate() -> list[tuple[int, T]]
list[T].enumerate(start: int) -> list[tuple[int, T]]
list[T].pairs() -> list[tuple[T, T]]
list[T].windows(size: int) -> list[list[T]]
list[T].sample(n: int) -> list[T]
list[T].cumsum() -> list[T]
list[T].diff() -> list[T]
list[T].zip(other: iter[U]) -> list[tuple[T, U]]
list[list[U]].flatten() -> list[U]
list[T].flatten() -> list[T]
list[T].sorted_by(fn: function[(T) -> U]) -> list[T]
list[T].reversed() -> list[T]
list[T].map(fn: function[(T) -> U]) -> list[U]
list[T].flat_map(fn: function[(T) -> list[U]]) -> list[U]
list[T].select(fn: function[(T) -> bool]) -> list[T]
list[T].reject(fn: function[(T) -> bool]) -> list[T]
list[T].filter(fn: function[(T) -> bool]) -> list[T]
list[T].take(n: int) -> list[T]
list[T].drop(n: int) -> list[T]
list[T].take_while(fn: function[(T) -> bool]) -> list[T]
list[T].drop_while(fn: function[(T) -> bool]) -> list[T]
!list[T].compact() -> self
!list[T].insert(index: int, value: T) -> self
!list[T].remove(value: T) -> self
!list[T].clear() -> self
!list[T].extend(items: cont[T]) -> self
!list[T].extend(items: vector[T]) -> self
!list[T].shuffle() -> self
!list[T].rotate(n: int) -> self
!list[T].unique() -> self
!list[T].fill(value: T) -> self
!list[T].reverse() -> self
!list[T].reverse(mutate: bool = true) -> self
!list[T].reverse(mutate: bool = true, fn: function[(T) -> U]) -> list[U]
!list[T].append(value: T) -> self
!list[T].sort() -> self
!list[T].sort(reverse: bool = false) -> self
!list[T].sort(reverse: bool = false, mutate: bool = true) -> self
!list[T].sort(reverse: bool = false, mutate: bool = true, fn: function[(T, T) -> bool]) -> self
!list[T].sort_by(fn: function[(T) -> U]) -> self
!list[T].dedup() -> self
!list[T].insert_sorted(value: T) -> self
!list[T].interleave(items: iter[T]) -> self
!list[T].intersperse(value: T) -> self
!list[T].remove_all(value: T) -> self
!list[T].remove_if(fn: function[(T) -> bool]) -> self
!list[T].repeat(times: int) -> self
!list[T].retain(fn: function[(T) -> bool]) -> self
!list[T].swap(i: int, j: int) -> self
!list[T].resize(size: int) -> self
!list[T].reserve(size: int) -> self
!list[T].pop() -> T
!list[T].pop(index: int) -> T
!list[T].MaxHeapify() -> self
!list[T].MinHeapify() -> self
!list[T].MaxHeapPop() -> T
!list[T].MinHeapPop() -> T
!list[T].MaxHeapPush(value: T) -> self
!list[T].MinHeapPush(value: T) -> self

)ROWS" R"ROWS(
# ---- strings
str.capitalize(mutate: bool? = true) -> str
str.casefold(mutate: bool? = true) -> str
str.lower(mutate: bool? = true) -> str
str.upper(mutate: bool? = true) -> str
str.swapcase() -> str
str.title() -> str
str.reverse(mutate: bool? = true) -> str
str.sort(reverse: bool? = false, mutate: bool? = true) -> str
str.camel_case() -> str
str.snake_case() -> str
str.kebab_case() -> str
str.slug() -> str
str.squeeze() -> str
str.dedent() -> str
str.escape() -> str
str.unescape() -> str
str.trim(chars: str? = " \t\n\r\v\f") -> str
str.trim_left(chars: str? = " \t\n\r\v\f") -> str
str.trim_right(chars: str? = " \t\n\r\v\f") -> str
str.strip(chars: str? = " \t\n\r\v\f", mutate: bool? = true) -> str
str.lstrip(chars: str? = " \t\n\r\v\f", mutate: bool? = true) -> str
str.rstrip(chars: str? = " \t\n\r\v\f", mutate: bool? = true) -> str
str.center(width: int, fill: str? = " ", mutate: bool? = true) -> str
str.ljust(width: int, fill: str? = " ", mutate: bool? = true) -> str
str.rjust(width: int, fill: str? = " ", mutate: bool? = true) -> str
str.pad_left(width: int, fill: str? = " ") -> str
str.pad_right(width: int, fill: str? = " ") -> str
str.zfill(width: int) -> str
str.replace(old: str, new: str) -> str
str.replace_first(old: str, new: str) -> str
str.replace_last(old: str, new: str) -> str
str.remove(sub: str) -> str
str.remove_prefix(prefix: str) -> str
str.remove_suffix(suffix: str) -> str
str.insert(index: int, text: str) -> str
str.append(text: str) -> str
str.indent(width: int) -> str
str.indent(width: int, fill: str = " ") -> str
str.wrap(width: int) -> str
str.truncate(width: int) -> str
str.truncate(width: int, ellipsis: str) -> str
str.ascii() -> int
str.repeat(times: int) -> str
str.reserve(size: int) -> str
str.resize(size: int) -> str
# non-mutating twins of the methods above (include/ylang/str_twins.hpp): a new string, the receiver stays
str.uppered() -> str
str.lowered() -> str
str.capitalized() -> str
str.casefolded() -> str
str.swapcased() -> str
str.titled() -> str
str.reversed() -> str
str.sorted() -> str
str.sorted(reverse: bool = false) -> str
str.stripped(chars: str? = " \t\n\r\v\f") -> str
str.lstripped(chars: str? = " \t\n\r\v\f") -> str
str.rstripped(chars: str? = " \t\n\r\v\f") -> str
str.trimmed(chars: str? = " \t\n\r\v\f") -> str
str.trimmed_left(chars: str? = " \t\n\r\v\f") -> str
str.trimmed_right(chars: str? = " \t\n\r\v\f") -> str
str.centered(width: int, fill: str? = " ") -> str
str.ljusted(width: int, fill: str? = " ") -> str
str.rjusted(width: int, fill: str? = " ") -> str
str.padded_left(width: int, fill: str? = " ") -> str
str.padded_right(width: int, fill: str? = " ") -> str
str.zfilled(width: int) -> str
str.replaced(old: str, new: str) -> str
str.replaced_first(old: str, new: str) -> str
str.replaced_last(old: str, new: str) -> str
str.removed(sub: str) -> str
str.removed_prefix(prefix: str) -> str
str.removed_suffix(suffix: str) -> str
str.inserted(index: int, text: str) -> str
str.appended(text: str) -> str
str.indented(width: int) -> str
str.indented(width: int, fill: str = " ") -> str
str.dedented() -> str
str.wrapped(width: int) -> str
str.truncated(width: int) -> str
str.truncated(width: int, ellipsis: str) -> str
str.repeated(times: int) -> str
str.squeezed() -> str
str.snake_cased() -> str
str.kebab_cased() -> str
str.camel_cased() -> str
str.slugged() -> str
str.escaped() -> str
str.unescaped() -> str
str.resized(size: int) -> str
str.count(sub: str) -> int
str.count(sub: str, start: int, end: int) -> int
str.index(sub: str) -> int
str.find(sub: str) -> int
str.find(sub: str, start: int) -> int
str.rfind(sub: str) -> int
str.endswith(suffix: str) -> bool
str.startswith(prefix: str) -> bool
str.starts_with(prefix: str) -> bool
str.ends_with(suffix: str) -> bool
str.contains(sub: str) -> bool
str.isalnum() -> bool
str.isalpha() -> bool
str.isdecimal() -> bool
str.islower() -> bool
str.isupper() -> bool
str.isdigit() -> bool
str.isnumeric() -> bool
str.isspace() -> bool
str.is_alnum() -> bool
str.is_alpha() -> bool
str.is_digit() -> bool
str.is_lower() -> bool
str.is_numeric() -> bool
str.is_palindrome() -> bool
str.is_space() -> bool
str.is_upper() -> bool
str.chars() -> list[str]
str.chars(start: int) -> list[str]
str.chars(start: int, end: int) -> list[str]
str.split() -> list[str]
str.split(sep: str) -> list[str]
str.words() -> list[str]
str.lines() -> list[str]
str.bytes() -> list[int]
str.char_codes() -> list[int]
str.partition(sep: str) -> tuple[str, str, str]
str.rpartition(sep: str) -> tuple[str, str, str]
str.split_at(index: int) -> tuple[str, str]
str.after(sub: str) -> str | None
str.before(sub: str) -> str | None
str.between(start: str, end: str) -> str | None
str.common_prefix(other: str) -> str
str.levenshtein(other: str) -> int
str.to_int() -> int
str.to_int(base: int) -> int
str.to_float() -> float
str.All_Of(fn: function[(str) -> bool]) -> bool
str.Any_Of(fn: function[(str) -> bool]) -> bool
str.None_Of(fn: function[(str) -> bool]) -> bool
str.One_Of(fn: function[(str) -> bool]) -> bool
str.select(fn: function[(str) -> bool]) -> str
str.reject(fn: function[(str) -> bool]) -> str
str.map(fn: function[(str) -> str]) -> str
str.map(fn: function[(str) -> U]) -> list[U]
str.find(sub: function[(str) -> bool]) -> str | None
str.partition(sep: function[(str) -> bool]) -> list[str]

# ---- dict
dict[K, V].select(fn: function[(K) -> bool]) -> dict[K, V]
dict[K, V].reject(fn: function[(K) -> bool]) -> dict[K, V]
dict[K, V].partition(fn: function[(K) -> bool]) -> list[dict[K, V]]
dict[K, V].map(fn: function[(K) -> U]) -> list[U]
dict[K, V].find(fn: function[(K) -> bool]) -> K | None
dict[K, V].All_Of(fn: function[(K) -> bool]) -> bool
dict[K, V].Any_Of(fn: function[(K) -> bool]) -> bool
dict[K, V].None_Of(fn: function[(K) -> bool]) -> bool
dict[K, V].One_Of(fn: function[(K) -> bool]) -> bool
dict[K, V].get(key: K) -> V | None
dict[K, V].get(key: K, default: V) -> V
!dict[K, V].get_default(key: K, default: V) -> V
!dict[K, V].clear() -> self
!dict[K, V].update(other: dict[K, V]) -> self
!dict[K, V].pop(key: K) -> V
!dict[K, V].pop() -> V
!dict[K, V].merge(other: dict[K, V]) -> self
!dict[K, V].get_or_insert(key: K, default: V) -> V
dict[K, V].keys() -> list[K]
dict[K, V].values() -> list[V]
dict[K, V].items() -> list[tuple[K, V]]
dict[K, V].copy() -> self
dict[K, V].count(fn: function[(K, V) -> bool]) -> int
dict[K, V].all(fn: function[(K, V) -> bool]) -> bool
dict[K, V].any(fn: function[(K, V) -> bool]) -> bool
dict[K, V].filter_keys(fn: function[(K) -> bool]) -> dict[K, V]
dict[K, V].filter_values(fn: function[(V) -> bool]) -> dict[K, V]
dict[K, V].find_key(value: V) -> K | None
dict[K, V].has_key(key: K) -> bool
dict[K, V].has_value(value: V) -> bool
dict[K, V].invert() -> dict[V, K]
dict[K, V].is_empty() -> bool
dict[K, V].key_of_max() -> K
dict[K, V].key_of_min() -> K
dict[K, V].map_keys(fn: function[(K) -> U]) -> dict[U, V]
dict[K, V].map_values(fn: function[(V) -> U]) -> dict[K, U]
!dict[K, V].merge_with(other: dict[K, V], fn: function[(V, V) -> V]) -> self
dict[K, V].sorted_by_value() -> list[tuple[K, V]]
dict[K, V].sorted_by_value(reverse: bool = false) -> list[tuple[K, V]]
dict[K, V].sorted_keys() -> list[K]
dict[K, V].sorted_keys(reverse: bool = false) -> list[K]
dict[K, V].to_list() -> list[tuple[K, V]]

# ---- set
set[T].select(fn: function[(T) -> bool]) -> set[T]
set[T].reject(fn: function[(T) -> bool]) -> set[T]
set[T].map(fn: function[(T) -> U]) -> set[U]
set[T].partition(fn: function[(T) -> bool]) -> list[set[T]]
set[T].find(fn: function[(T) -> bool]) -> T | None
set[T].All_Of(fn: function[(T) -> bool]) -> bool
set[T].Any_Of(fn: function[(T) -> bool]) -> bool
set[T].None_Of(fn: function[(T) -> bool]) -> bool
set[T].One_Of(fn: function[(T) -> bool]) -> bool
!set[T].add(value: T) -> self
!set[T].remove(value: T) -> self
!set[T].discard(value: T) -> self
!set[T].pop() -> T
!set[T].clear() -> self
!set[T].add_all(items: iter[T]) -> self
!set[T].remove_all(items: iter[T]) -> self
set[T].union(other: set[T]) -> set[T]
set[T].intersection(other: set[T]) -> set[T]
set[T].difference(other: set[T]) -> set[T]
set[T].symmetric_difference(other: set[T]) -> set[T]
set[T].issubset(other: set[T]) -> bool
set[T].issuperset(other: set[T]) -> bool
set[T].isdisjoint(other: set[T]) -> bool
set[T].is_subset(other: set[T]) -> bool
set[T].is_superset(other: set[T]) -> bool
set[T].is_disjoint(other: set[T]) -> bool
set[T].join(sep: str) -> str
set[T].all() -> bool
set[T].any() -> bool
set[T].copy() -> self
set[T].filter(fn: function[(T) -> bool]) -> set[T]
set[T].is_empty() -> bool
set[T].max() -> T
set[T].min() -> T
set[T].sum() -> T
set[T].to_list() -> list[T]

# ---- numbers
fixed.wrapping_add(other: self) -> self
fixed.checked_add(other: self) -> self | None
fixed.saturating_add(other: self) -> self
fixed.overflowing_add(other: self) -> tuple[self, bool]
fixed.wrapping_sub(other: self) -> self
fixed.checked_sub(other: self) -> self | None
fixed.saturating_sub(other: self) -> self
fixed.overflowing_sub(other: self) -> tuple[self, bool]
fixed.wrapping_mul(other: self) -> self
fixed.checked_mul(other: self) -> self | None
fixed.saturating_mul(other: self) -> self
fixed.overflowing_mul(other: self) -> tuple[self, bool]
fixed.wrapping_neg() -> self
fixed.checked_neg() -> self | None
fixed.saturating_neg() -> self
fixed.overflowing_neg() -> tuple[self, bool]
fixed.wrapping_shl(bits: any) -> self
fixed.checked_shl(bits: any) -> self | None
fixed.overflowing_shl(bits: any) -> tuple[self, bool]
fixed.abs() -> self
fixed.to_string() -> str
num.abs() -> self
int.bit_count() -> int
int.bit_length() -> int
num.ceil() -> int
num.floor() -> int
num.trunc() -> int
float.round() -> int
float.round(digits: int) -> float
int.round() -> int
int.round(digits: int) -> int
bigint.round() -> bigint
num.clamp(lo: self, hi: self) -> self
num.degrees() -> float
num.radians() -> float
int.digit_sum() -> int
bigint.digit_sum() -> int
int.digits() -> list[int]
bigint.digits() -> list[int]
int.base(base: int) -> str
float.base(base: int) -> str
int.divmod(other: int) -> tuple[int, int]
int.factorial() -> int
int.gcd(other: int) -> int
int.lcm(other: int) -> int
num.is_between(lo: num, hi: num) -> bool
int.is_even() -> bool
bigint.is_even() -> bool
int.is_odd() -> bool
bigint.is_odd() -> bool
int.is_prime() -> bool
num.is_integer() -> bool
num.is_inf() -> bool
num.is_nan() -> bool
num.lerp(a: num, b: num) -> float
num.percent_of(total: num) -> float
int.pow(exp: int) -> int
float.pow(exp: num) -> float
num.sign() -> int
num.sqrt() -> float
int.times(fn: function[(int) -> None]) -> int
int.to_base(base: int) -> str
int.to_binary() -> str
int.to_hex() -> str
int.to_octal() -> str
num.to_string() -> str
num.to_string(base: int) -> str

# ---- range
# ---- bytes (docs/bytes-type.md): one uint8 per element; stores take a uint8 or a plain int literal
!bytes.append(value: uint8) -> self
!bytes.extend(items: bytes) -> self
!bytes.extend(items: iter[uint8]) -> self
!bytes.insert(index: int, value: uint8) -> self
!bytes.remove(value: uint8) -> self
!bytes.pop() -> uint8
!bytes.pop(index: int) -> uint8
!bytes.clear() -> self
!bytes.reverse() -> self
!bytes.reverse(mutate: bool = true) -> self
!bytes.sort() -> self
!bytes.sort(reverse: bool = false) -> self
!bytes.sort(reverse: bool = false, mutate: bool = true) -> self
bytes.find(value: uint8) -> int
bytes.find(value: bytes) -> int
bytes.index(value: uint8) -> int
bytes.index(value: bytes) -> int
bytes.count(value: uint8) -> int
bytes.count(value: bytes) -> int
bytes.hex() -> str
bytes.to_str() -> str
bytes.decode() -> str
range.min() -> int | float
range.max() -> int | float
range.step() -> int | float
range.reverse() -> range
range.reverse(mutate: bool = true) -> range

)ROWS" R"ROWS(
# ---- module Math (see strict_sigs.cpp for what is not covered)
@Math.Abs(x: int) -> int
@Math.Abs(x: float) -> float
@Math.Abs(x: bigint) -> bigint
@Math.Floor(x: num) -> int
@Math.Ceil(x: num) -> int
@Math.Trunc(x: num) -> int
@Math.Sqrt(x: num) -> float
@Math.Cbrt(x: num) -> float
@Math.Sgn(x: num) -> int
@Math.Sign(x: num) -> int
@Math.RadToDeg(x: num) -> float
@Math.DegToRad(x: num) -> float
@Math.MapRange(x: num, in_lo: num, in_hi: num, out_lo: num, out_hi: num) -> float
@Math.Sin(x: num) -> float
@Math.Cos(x: num) -> float
@Math.Tan(x: num) -> float
@Math.Sinh(x: num) -> float
@Math.Cosh(x: num) -> float
@Math.Tanh(x: num) -> float
@Math.Arcsin(x: num) -> float
@Math.Arccos(x: num) -> float
@Math.Arctan(x: num) -> float
@Math.Atan2(y: num, x: num) -> float
@Math.Log(x: num) -> float
@Math.Log2(x: num) -> float
@Math.Log10(x: num) -> float
@Math.Exp(x: num) -> float
@Math.Hypot(a: num, b: num) -> float
@Math.Lerp(a: num, b: num, t: num) -> float
@Math.Isqrt(n: int) -> int
@Math.Gcd(a: int, b: int) -> int
@Math.Gcd(a: bigint, b: bigint) -> bigint
@Math.Lcm(a: int, b: int) -> int
@Math.Lcm(a: bigint, b: bigint) -> bigint
@Math.Factorial(n: int) -> int
@Math.IsPrime(n: int) -> bool
@Math.Fib(n: int) -> int
@Math.Comb(n: int, k: int) -> int
@Math.Perm(n: int, k: int) -> int
@Math.Clamp(x: int, lo: int, hi: int) -> int
@Math.Clamp(x: float, lo: float, hi: float) -> float
@Math.Mean(items: iter[num]) -> float
@Math.Median(items: iter[num]) -> float
@Math.Variance(items: iter[num]) -> float
@Math.StdDev(items: iter[num]) -> float
@Math.Product(items: iter[int]) -> int
@Math.Product(items: iter[float]) -> float
@Math.ConvertToBase(text: str, from_base: int, to_base: int) -> str
# ---- module Random
@Random.RandFloat() -> float
@Random.RandChoice(items: cont[T]) -> T
@Random.RandChoice(items: str) -> str
@Random.Sample(items: set[T], k: int) -> set[T]
@Random.Sample(items: str, k: int) -> str
@Random.Sample(items: tuple[T, ...], k: int) -> tuple[T, ...]
@Random.Sample(items: list[T], k: int) -> list[T]
@Random.Sample(items: set[T], k: int) -> set[T]
@Random.Sample(items: tuple[T, ...], k: int) -> tuple[T, ...]
@Random.Sample(items: cont[T], k: int) -> list[T]
@Random.Sample(items: str, k: int) -> str
# ---- module Time
@Time.Sleep(ms: num) -> None
@Time.Now() -> float
@Time.Clock() -> float
# ---- module Os
@Os.Exists(path: str, name: str) -> bool
@Os.Exists(path: str) -> bool
@Os.IsDir(path: str) -> bool
@Os.IsFile(path: str) -> bool
@Os.FileSize(path: str) -> int
@Os.Cwd() -> str
@Os.ListNames(path: str) -> list[str]
@Os.Walk(path: str) -> list[str]
@Os.Glob(pattern: str) -> list[str]
@Os.MTime(path: str) -> float
# ---- vector (library Vector)
vector[T].dimension() -> int
vector[T].magnitude() -> float
vector[T].unitVec() -> vector[float]
!vector[T].vector_reversal() -> self
!vector[T].expand(n: int) -> self
!vector[T].shrink(n: int) -> self
vector[int].dot(other: vector[int]) -> int
vector[T].dot(other: vector[U]) -> float
vector[int].cross(other: vector[int]) -> float | vector[int]
vector[T].cross(other: vector[U]) -> float | vector[float]
vector[T].projectOnto(other: vector[U]) -> vector[float]
vector[T].All_Of(fn: function[(T) -> bool]) -> bool
vector[T].Any_Of(fn: function[(T) -> bool]) -> bool
vector[T].None_Of(fn: function[(T) -> bool]) -> bool
vector[T].One_Of(fn: function[(T) -> bool]) -> bool
vector[T].find(fn: function[(T) -> bool]) -> T | None
vector[T].select(fn: function[(T) -> bool]) -> vector[T]
vector[T].reject(fn: function[(T) -> bool]) -> vector[T]
vector[T].partition(fn: function[(T) -> bool]) -> list[vector[T]]
vector[T].map(fn: function[(T) -> int]) -> vector[int]
vector[T].map(fn: function[(T) -> float]) -> vector[float]
vector[T].map(fn: function[(T) -> U]) -> list[U]
# ---- module Math, rest
@Math.Arcsinh(x: num) -> float
@Math.Arccosh(x: num) -> float
@Math.Arctanh(x: num) -> float
@Math.RoundToPower(x: int, power: num) -> int | float
@Math.RoundToPower(x: float, power: num) -> float
# ---- module Random, rest
@Random.Seed(seed: int) -> None
@Random.Shuffle(items: list[T]) -> list[T]
@Random.Shuffle(items: str) -> str
@Random.Shuffle(items: tuple[T, ...]) -> tuple[T, ...]
# ---- module Time, rest
@Time.Format(time: num, pattern: str) -> str
@Time.Local(time: num) -> dict[str, int]
@Time.Parse(text: str, pattern: str) -> float
@Time.UtcOffset(time: num) -> int
# ---- module Os, rest
@Os.Make(path: str, name: str) -> None
@Os.Remove(path: str, missing_ok: bool? = false) -> None
@Os.MkDir(path: str) -> None
@Os.RmDir(path: str, recursive: bool? = false) -> None
@Os.Cd(path: str) -> None
@Os.Rename(src: str, dst: str) -> None
@Os.Env(name: str) -> str | None
@Os.SetEnv(name: str, value: str) -> None
@Os.Copy(src: str, dst: str) -> None
@Os.Direct(command: str, file: str) -> int
@Os.Console(command: str) -> int
@Os.Exec(command: str) -> str
# ---- module System
@System.Exit(code: int?) -> None
@System.Args() -> list[str]
@System.Argv() -> list[str]
@System.ProcessId() -> int
@System.Platform() -> str
@System.Color(text: str, color: str) -> str
@System.Beep(freq: num, ms: num) -> None
@System.ReadKey() -> str
# the standard streams (D172): System.stdout / System.stderr are an OutStream, System.stdin an InStream
outstream.write(text: str) -> None
outstream.write_line(text: str) -> None
outstream.write_line() -> None
outstream.flush() -> None
instream.read_line() -> str
instream.read() -> str
instream.lines() -> list[str]
@Os.Run(command: str) -> tuple[str, str, int]
# ---- module Events (synthetic keyboard and mouse input; a no-op without X11/XTest)
@Events.key_down(code: int) -> None
@Events.key_up(code: int) -> None
@Events.key_press(code: int) -> None
@Events.mouse_move(x: int, y: int) -> None
@Events.mouse_down(button: int) -> None
@Events.mouse_up(button: int) -> None
@Events.mouse_click(button: int) -> None
@Events.mouse_click_every(button: int, interval: int, escape_key: int) -> None
# ---- module Serial and the port it opens
@Serial.open(port: str, baud: int) -> serial
serial.read(n: int) -> str
serial.write(text: str) -> int
serial.close() -> None
# ---- module Regex
@Regex.match(pattern: str, subject: str | file) -> bool
@Regex.search(pattern: str, subject: str | file) -> list[str]
@Regex.find_all(pattern: str, subject: str | file) -> list[str]
@Regex.replace(pattern: str, subject: str | file, repl: str) -> str
@Regex.span(pattern: str, subject: str | file, start: int? = 0) -> list[int]
@Regex.spans(pattern: str, subject: str | file) -> list[list[int]]
@Regex.find_iter(pattern: str, subject: str | file) -> list[list[str]]
@Regex.named(pattern: str, subject: str | file) -> dict[str, str]
@Regex.count(pattern: str, subject: str | file) -> int
@Regex.split(pattern: str, subject: str | file, max_splits: int?) -> list[str]
@Regex.escape(text: str) -> str
@Regex.replace_with(pattern: str, subject: str | file, fn: function[(list[str]) -> str]) -> str
# ---- Stdlib 2 (D176): Process, Hash, Encoding, Csv, Itertools, Collections
@Process.run(args: list[str], input: str? = "", cwd: str? = "", timeout: num? = 0.0, env: list[str]?) -> tuple[str, str, int]
@Process.which(name: str) -> str | None
@Process.spawn(args: list[str], cwd: str? = "", env: list[str]?) -> int
@Process.pid(handle: int) -> int
@Process.poll(handle: int) -> int | None
@Process.wait(handle: int, timeout: num? = 0.0) -> int
@Process.kill(handle: int, signal: int? = 15) -> None
@Process.write(handle: int, text: str) -> None
@Process.close_stdin(handle: int) -> None
@Process.read(handle: int, stream: int, block: bool? = false) -> str
@Process.stream_open(handle: int, stream: int) -> bool
@Process.free(handle: int, grace: float? = 0.5) -> None
@Hash.sha256(text: str | bytes) -> str
@Hash.sha1(text: str | bytes) -> str
@Hash.md5(text: str | bytes) -> str
@Hash.fast(text: str | bytes) -> int
@Hash.crc32(text: str | bytes) -> int
@Hash.sha256_file(path: str) -> str
@Hash.md5_file(path: str) -> str
@Encoding.base64_encode(text: str, url_safe: bool? = false) -> str
@Encoding.base64_decode(text: str) -> str
@Encoding.hex_encode(text: str) -> str
@Encoding.hex_decode(text: str) -> str
@Encoding.url_encode(text: str) -> str
@Encoding.url_decode(text: str) -> str
@Json.parse(text: str) -> json
@Json.stringify(data: json, indent: int?) -> str
@Csv.parse(text: str, separator: str? = ",") -> list[list[str]]
@Csv.stringify(rows: list[list[str]], separator: str? = ",") -> str
@Itertools.chain(lists: list[list[T]]) -> list[T]
@Itertools.product(a: list[T], b: list[U]) -> list[tuple[T, U]]
@Itertools.zip_longest(a: list[T], b: list[T], fill: T = " ") -> list[tuple[T, T]]
@Itertools.combinations(items: list[T], k: int) -> list[list[T]]
@Itertools.permutations(items: list[T], k: int?) -> list[list[T]]
@Itertools.windows(items: list[T], n: int) -> list[list[T]]
@Itertools.group_runs(items: list[T]) -> list[list[T]]
@Collections.counter(items: list[T]) -> dict[T, int]
@Collections.most_common(counts: dict[T, int], n: int?) -> list[tuple[T, int]]
@Collections.bisect_left(items: list[T], value: T) -> int
@Collections.bisect_right(items: list[T], value: T) -> int
)ROWS" R"ROWS(
# ---- module FileStream and the file handle it returns
@FileStream.open(path: str | path, *flags: int) -> file
@FileStream.safe_open(path: str | path) -> file | None
@FileStream.safe_open(path: str | path, default: T, *flags: int) -> file | T
@FileStream.Path(*parts: str | path) -> path
@FileStream.Permission() -> permission
@FileStream.Permission(bits: int) -> permission
@FileStream.Mode.name(value: int) -> str
@FileStream.Direction.name(value: int) -> str
@FileStream.PathOption.name(value: int) -> str
@FileStream.Whence.name(value: int) -> str
task[U].join() -> U
task.done() -> bool
task.cancel() -> None
task.cancelled() -> bool
task.cancel_after(seconds: num | None) -> None
task.timed_out() -> bool
thread[U].join() -> U
thread.done() -> bool
thread.cancel() -> None
thread.cancelled() -> bool
thread.cancel_after(seconds: num | None) -> None
thread.timed_out() -> bool
@Task.each(items: seq[T], fn: function[(T) -> None]) -> None
@Task.map(items: seq[T], fn: function[(T) -> U]) -> list[U]
@Task.fold(items: seq[T], init: U, fn: function[(U, T) -> U], combine: function[(U, U) -> U]) -> U
channel[T].send(value: T, timeout: num?) -> None
channel[T].recv(timeout: num?) -> T
channel[T].try_send(value: T) -> bool
channel[T].try_recv() -> T
channel.close() -> None
channel.is_closed() -> bool
channel.len() -> int
channel.capacity() -> int
mutex[T].lock() -> T
mutex[T].try_lock() -> T | None
rwlock[T].read() -> T
rwlock[T].write() -> T
rwlock[T].try_read() -> T | None
rwlock[T].try_write() -> T | None
atomic[T].load() -> T
atomic[T].store(value: T) -> None
atomic[T].exchange(value: T) -> T
atomic[T].compare_exchange(expected: T, desired: T) -> bool
atomic[T].add(value: T) -> T
atomic[T].sub(value: T) -> T
atomic[T].wrapping_add(other: T) -> T
atomic[T].wrapping_sub(other: T) -> T
atomic[T].fetch_add(value: T) -> T
atomic[T].fetch_sub(value: T) -> T
selecth.recv(channel: any) -> None
selecth.send(channel: any, value: any) -> None
selecth.wait() -> int
selecth.value(*indices: int) -> any
file.is_open() -> bool
file.write(data: any) -> None
file.write(data: any, replace: bool) -> None
file.clear() -> None
file.read() -> str
file.read_lines() -> list[str]
file.read_lines(keep_ends: bool = false) -> list[str]
file.close() -> None
file.size() -> int
file.seek(offset: int) -> int
file.seek(offset: int, whence: int) -> int
file.tell() -> int
file.rewind() -> None
file.eof() -> bool
file.flush() -> None
file.read_line() -> str | None
file.read_line(keep_end: bool = false) -> str | None
file.read_bytes() -> bytes
file.read_bytes(n: int) -> bytes
file.read_raw() -> str
file.read_raw(n: int) -> str
file.write_bytes(data: str) -> int
file.write_bytes(data: list[int]) -> int
file.write_bytes(data: bytes) -> int
file.truncate() -> None
file.truncate(size: int) -> None
file.is_binary() -> bool
file.flags() -> int
file.path() -> path
file.permissions() -> permission
file.set_permissions(*flags: int | permission) -> None
file.add_permissions(*flags: int | permission) -> None
file.remove_permissions(*flags: int | permission) -> None
file.owner_id() -> int
file.group_id() -> int
file.set_owner(user: int) -> None
file.set_owner(user: int, group: int) -> None
file.modified_time() -> float
file.set_modified_time(time: num) -> None
file.copy_to(dest: str | path) -> path
file.copy_to(dest: str | path, overwrite: bool = false) -> path
file.move_to(dest: str | path) -> path
file.remove() -> None
path.text() -> str
path.parent() -> path
path.name() -> str
path.stem() -> str
path.extension() -> str
path.is_absolute() -> bool
path.parts() -> list[str]
path.join(*parts: str | path) -> path
path.absolute() -> path
path.normalize() -> path
path.canonical() -> path
path.relative(base: str | path) -> path
path.with_name(name: str | path) -> path
path.with_extension(ext: str | path) -> path
path.exists() -> bool
path.is_file() -> bool
path.is_dir() -> bool
path.is_symlink() -> bool
path.list() -> list[path]
path.make_dir() -> None
path.open(*flags: int) -> file
path.safe_open() -> file | None
path.safe_open(default: T, *flags: int) -> file | T
path.size() -> int
path.permissions() -> permission
path.set_permissions(*flags: int | permission) -> None
path.add_permissions(*flags: int | permission) -> None
path.remove_permissions(*flags: int | permission) -> None
path.owner_id() -> int
path.group_id() -> int
path.set_owner(user: int) -> None
path.set_owner(user: int, group: int) -> None
path.modified_time() -> float
path.set_modified_time(time: num) -> None
path.copy_to(dest: str | path) -> path
path.copy_to(dest: str | path, overwrite: bool = false) -> path
path.move_to(dest: str | path) -> path
path.remove() -> None
permission.owner_can_read() -> bool
permission.owner_can_write() -> bool
permission.owner_can_exec() -> bool
permission.group_can_read() -> bool
permission.group_can_write() -> bool
permission.group_can_exec() -> bool
permission.others_can_read() -> bool
permission.others_can_write() -> bool
permission.others_can_exec() -> bool
permission.has(*flags: int | permission) -> bool
permission.add(*flags: int | permission) -> permission
permission.remove(*flags: int | permission) -> permission
permission.to_int() -> int
permission.to_octal() -> str
permission.to_string() -> str
# ---- module Ffi (docs/ffi.md): raw memory and the last errno
@Ffi.alloc(size: int) -> ptr
@Ffi.free(ptr: ptr) -> None
@Ffi.offset(ptr: ptr, n: int) -> ptr
@Ffi.sizeof(type: str) -> uint64
@Ffi.read_bytes(ptr: ptr, n: int) -> bytes
@Ffi.write_bytes(ptr: ptr, offset: int, data: bytes) -> None
@Ffi.cstr(ptr: ptr) -> str
@Ffi.errno() -> int32
@Ffi.strerror(code: int) -> str
@Ffi.read_int8(ptr: ptr, offset: int) -> int8
@Ffi.write_int8(ptr: ptr, offset: int, value: int8) -> None
@Ffi.read_int16(ptr: ptr, offset: int) -> int16
@Ffi.write_int16(ptr: ptr, offset: int, value: int16) -> None
@Ffi.read_int32(ptr: ptr, offset: int) -> int32
@Ffi.write_int32(ptr: ptr, offset: int, value: int32) -> None
@Ffi.read_int64(ptr: ptr, offset: int) -> int64
@Ffi.write_int64(ptr: ptr, offset: int, value: int64) -> None
@Ffi.read_uint8(ptr: ptr, offset: int) -> uint8
@Ffi.write_uint8(ptr: ptr, offset: int, value: uint8) -> None
@Ffi.read_uint16(ptr: ptr, offset: int) -> uint16
@Ffi.write_uint16(ptr: ptr, offset: int, value: uint16) -> None
@Ffi.read_uint32(ptr: ptr, offset: int) -> uint32
@Ffi.write_uint32(ptr: ptr, offset: int, value: uint32) -> None
@Ffi.read_uint64(ptr: ptr, offset: int) -> uint64
@Ffi.write_uint64(ptr: ptr, offset: int, value: uint64) -> None
@Ffi.read_float32(ptr: ptr, offset: int) -> float32
@Ffi.write_float32(ptr: ptr, offset: int, value: float32) -> None
@Ffi.read_float64(ptr: ptr, offset: int) -> float64
@Ffi.write_float64(ptr: ptr, offset: int, value: float64) -> None
@Ffi.read_ptr(ptr: ptr, offset: int) -> ptr
@Ffi.write_ptr(ptr: ptr, offset: int, value: ptr) -> None
)ROWS";

static const std::map<std::string, std::map<std::string, TypeP>> &moduleConstants() {
	static const std::map<std::string, std::map<std::string, TypeP>> m = {
		{"FileStream", {{"Mode", tModule("FileStream.Mode")}, {"Direction", tModule("FileStream.Direction")}, {"PathOption", tModule("FileStream.PathOption")}, {"Whence", tModule("FileStream.Whence")}, {"Permission", tModule("FileStream.Permission")}}},
		{"Events", {{"Key", tModule("Events.Key")}}},
		{"Events.Key", {{"A", tInt()}, {"B", tInt()}, {"C", tInt()}, {"D", tInt()}, {"E", tInt()}, {"F", tInt()}, {"G", tInt()}, {"H", tInt()}, {"I", tInt()}, {"J", tInt()}, {"K", tInt()}, {"L", tInt()}, {"M", tInt()}, {"N", tInt()}, {"O", tInt()}, {"P", tInt()}, {"Q", tInt()}, {"R", tInt()}, {"S", tInt()}, {"T", tInt()}, {"U", tInt()}, {"V", tInt()}, {"W", tInt()}, {"X", tInt()}, {"Y", tInt()}, {"Z", tInt()}, {"NUM_0", tInt()}, {"NUM_1", tInt()}, {"NUM_2", tInt()}, {"NUM_3", tInt()}, {"NUM_4", tInt()}, {"NUM_5", tInt()}, {"NUM_6", tInt()}, {"NUM_7", tInt()}, {"NUM_8", tInt()}, {"NUM_9", tInt()}, {"F1", tInt()}, {"F2", tInt()}, {"F3", tInt()}, {"F4", tInt()}, {"F5", tInt()}, {"F6", tInt()}, {"F7", tInt()}, {"F8", tInt()}, {"F9", tInt()}, {"F10", tInt()}, {"F11", tInt()}, {"F12", tInt()}, {"ESCAPE", tInt()}, {"ENTER", tInt()}, {"TAB", tInt()}, {"SPACE", tInt()}, {"BACKSPACE", tInt()}, {"DELETE", tInt()}, {"INSERT", tInt()}, {"HOME", tInt()}, {"END", tInt()}, {"PAGE_UP", tInt()}, {"PAGE_DOWN", tInt()}, {"LEFT", tInt()}, {"UP", tInt()}, {"RIGHT", tInt()}, {"DOWN", tInt()}, {"SHIFT", tInt()}, {"CTRL", tInt()}, {"ALT", tInt()}, {"CAPS_LOCK", tInt()}}},
		{"FileStream.Mode", {{"TEXT", tInt()}, {"BINARY", tInt()}, {"BUFFERED", tInt()}}},
		{"FileStream.Direction", {{"READ", tInt()}, {"WRITE", tInt()}, {"READ_WRITE", tInt()}, {"APPEND", tInt()}, {"CREATE", tInt()}, {"TRUNCATE", tInt()}, {"EXCLUSIVE", tInt()}}},
		{"FileStream.PathOption", {{"FOLLOW_SYMLINKS", tInt()}, {"NO_FOLLOW", tInt()}, {"CREATE_PARENTS", tInt()}}},
		{"FileStream.Whence", {{"START", tInt()}, {"CURRENT", tInt()}, {"END", tInt()}}},
		{"FileStream.Permission", {{"OWNER_READ", tClass("permission")}, {"OWNER_WRITE", tClass("permission")}, {"OWNER_EXEC", tClass("permission")}, {"OWNER_ALL", tClass("permission")}, {"GROUP_READ", tClass("permission")}, {"GROUP_WRITE", tClass("permission")}, {"GROUP_EXEC", tClass("permission")}, {"GROUP_ALL", tClass("permission")}, {"OTHERS_READ", tClass("permission")}, {"OTHERS_WRITE", tClass("permission")}, {"OTHERS_EXEC", tClass("permission")}, {"OTHERS_ALL", tClass("permission")}, {"ALL", tClass("permission")}, {"SETUID", tClass("permission")}, {"SETGID", tClass("permission")}, {"STICKY", tClass("permission")}, {"NONE", tClass("permission")}}},
		{"Ffi", {{"null", tFixed("ptr")}}},
		{"System", {{"stdin", tClass("instream")}, {"stdout", tClass("outstream")}, {"stderr", tClass("outstream")}}},
		{"Math", {{"PI", tFloat()}, {"E", tFloat()}, {"PHI", tFloat()}, {"G", tFloat()}, {"G_EARTH", tFloat()}, {"EPSILON_0", tFloat()}, {"PLANCK_H", tFloat()}, {"TAU", tFloat()}, {"NAN", tFloat()}, {"INF", tFloat()}}},
	};
	return m;
}
const std::map<std::string, TypeP> &strictModuleConstants(const std::string &module) {
	static const std::map<std::string, TypeP> none;
	if (!libConstants().empty()) {
		auto lc = libConstants().find(module);
		if (lc != libConstants().end()) return lc->second;
	}
	auto it = moduleConstants().find(module);
	return it == moduleConstants().end() ? none : it->second;
}
bool strictKnownModule(const std::string &module) {
	if (!libraryFile(module).empty()) return strictLibrary(module) != nullptr; // an installed library wins over the built-in module
	return module == "Math" || module == "Random" || module == "Time" || module == "Os" || module == "System" || module == "Regex" || module == "Process" || module == "Json" || module == "Hash" || module == "Encoding" || module == "Csv" || module == "Itertools" || module == "Collections" || module == "FileStream" || module == "Events" || module == "Serial" || module == "Vector" || module == "Ffi" || strictLibrary(module) != nullptr;
}
// S19: handles of the libraries, typed as a class that no user class can have; their methods are rows of the scope `file`
bool strictOpaqueClass(const std::string &name) { return libOpaque().count(name) || name == "file" || name == "path" || name == "permission" || name == "serial" || name == "outstream" || name == "instream" || name == "task" || name == "thread" || name == "channel" || name == "mutex" || name == "rwlock" || name == "atomic" || name == "selecth"; }

TypeP strictAnyWith(const std::string &name, const std::vector<TypeP> &args);
namespace {
struct RowParser {
	const std::string &s;
	size_t i = 0;
	explicit RowParser(const std::string &t) : s(t) {}
	void ws() {
		while (i < s.size() && s[i] == ' ')
			i++;
	}
	bool eat(const char *t) {
		ws();
		size_t n = strlen(t);
		if (s.compare(i, n, t) == 0) {
			i += n;
			return true;
		}
		return false;
	}
	std::string ident() {
		ws();
		size_t b = i;
		while (i < s.size() && (isalnum((unsigned char)s[i]) || s[i] == '_'))
			i++;
		return s.substr(b, i - b);
	}
	TypeP type() {
		std::vector<TypeP> alts;
		do
			alts.push_back(atom());
		while (eat("|"));
		return alts.size() == 1 ? alts[0] : tUnion(alts);
	}
	TypeP atom() {
		std::string n = ident();
		bool varTuple = false;
		while (gLibNames && i + 1 < s.size() && s[i] == '.' && isalpha((unsigned char)s[i + 1]) && isupper((unsigned char)n[0])) { // `Module.Class` in a library's rows
			i++;
			n += "." + ident();
		}
		auto args = [&]() {
			std::vector<TypeP> a;
			if (eat("[")) {
				do {
					a.push_back(type());
					if (n == "tuple" && a.size() == 1) { // tuple[T, ...]
						size_t save = i;
						if (eat(",")) {
							ws();
							if (s.compare(i, 3, "...") == 0) {
								i += 3;
								varTuple = true;
								break;
							}
							i = save;
						}
					}
				} while (eat(","));
				eat("]");
			}
			return a;
		};
		if (n == "int") return tInt();
		if (n == "float") return tFloat();
		if (n == "bool") return tBool();
		if (n == "str") return tStr();
		if (n == "bigint") return tBigInt();
		if (fwFromName(n) != FW_NONE && n != "byte") return tFixed(n);
		if (n == "None") return tNone();
		if (n == "range") return tRange();
		if (n == "bytes") return tBytes();
		if (n == "json") return tJson();
		if (n == "slice") return tSlice();
		if (n == "any") return tAny("");
		if (n == "fixed") return tAny("fixed");
		if (n == "num" || n == "xnum" || n == "sized" || n == "self") return tAny(n);
		if (n == "fx" || n == "T" || n == "K" || n == "V" || n == "U" || n == "W" || n == "A" || n == "B" || n == "C") return tAny(n);
		if (gLibNames) {
			auto ln = gLibNames->find(n);
			if (ln != gLibNames->end()) return ln->second;
			ws();
			if (n == "function" && (i >= s.size() || s[i] != '[')) return tAny("function"); // a library's bare `function`: any function value
		}
		if (n == "function") {
			eat("[");
			eat("(");
			std::vector<TypeP> ps;
			if (!eat(")")) {
				do
					ps.push_back(type());
				while (eat(","));
				eat(")");
			}
			eat("->");
			TypeP r = type();
			eat("]");
			return tFunc(ps, r);
		}
		auto a = args();
		if (gLibNames && a.empty() && (n == "list" || n == "set" || n == "vector" || n == "dict" || n == "tuple")) { // a library's bare collection: elements of any type
			if (n == "dict") return tDict(tAny(""), tAny(""));
			if (n == "tuple") return tVarTuple(tAny(""));
			a.push_back(tAny(""));
		}
		if (n == "list") return tList(a[0]);
		if (n == "set") return tSet(a[0]);
		if (n == "vector") return tVector(a[0]);
		if ((n == "task" || n == "thread" || n == "channel" || n == "mutex" || n == "rwlock" || n == "atomic") && a.size() == 1) return tClassArgs(n, a);
		if (n == "task" || n == "thread" || n == "channel" || n == "mutex" || n == "rwlock" || n == "atomic" || n == "selecth") return tClass(n); // concurrency handles (VM only; element types are erased)
		if (n == "file") return tClass("file");
		if (n == "path") return tClass("path");
		if (n == "permission") return tClass("permission");
		if (n == "serial") return tClass("serial");
		if (n == "outstream" || n == "instream") return tClass(n);
		if (n == "dict") return tDict(a[0], a[1]);
		if (n == "pair") return tPair(a[0], a[1]);
		if (n == "tuple") return varTuple ? tVarTuple(a[0]) : tTuple(a);
		if (n == "iter" || n == "seq" || n == "cont") {
			return strictAnyWith(n, a);
		}
		return tInvalid();
	}
};
} // namespace

TypeP strictAnyWith(const std::string &name, const std::vector<TypeP> &args) {
	SType t;
	t.k = TK::Any;
	t.name = name;
	t.args = args;
	return intern(t);
}

namespace {
struct Tables {
	std::vector<std::unique_ptr<SigRow>> rows;
	std::map<std::string, std::map<std::string, std::vector<const SigRow *>>> byScope;
	std::vector<const SigRow *> none;
	Tables() {
		std::istringstream in(kRows);
		std::string line;
		while (std::getline(in, line)) {
			if (line.empty() || line[0] == '#')
				continue;
			parse(line);
		}
	}
	void add(const std::string &key, const SigRow *r) { byScope[key][r->name].push_back(r); }
	void parse(const std::string &line) {
		auto r = std::make_unique<SigRow>();
		r->text = line;
		size_t p = 0;
		if (line[0] == '!') {
			r->mutating = true;
			p = 1;
		}
		size_t open = line.find('(', p);
		// the first '(' belonging to the row: scope never contains one except inside `function[(...)]`, which only appears after a name
		size_t dot = std::string::npos;
		int depth = 0;
		for (size_t k = p; k < open; k++) {
			if (line[k] == '[') depth++;
			if (line[k] == ']') depth--;
			if (line[k] == '.' && depth == 0) dot = k;
		}
		r->scope = line.substr(p, dot - p);
		r->name = line.substr(dot + 1, open - dot - 1);
		size_t arrow = line.rfind(" -> ");
		// the matching ')' of the parameter list
		int d = 0;
		size_t close = open;
		for (size_t k = open; k < line.size(); k++) {
			if (line[k] == '(') d++;
			if (line[k] == ')' && --d == 0) {
				close = k;
				break;
			}
		}
		(void)arrow;
		std::string params = line.substr(open + 1, close - open - 1);
		RowParser pp(params);
		pp.ws();
		bool byName = false; // after a bare `*`
		while (pp.i < params.size()) {
			bool var = pp.eat("*");
			if (var && pp.eat(",")) { byName = true; continue; }
			std::string pname; // `name: type`: the public name of the parameter (D211)
			{
				pp.ws();
				size_t save = pp.i;
				std::string id = pp.ident();
				pp.ws();
				if (!id.empty() && pp.i < params.size() && params[pp.i] == ':') {
					pname = id;
					pp.i++;
				} else
					pp.i = save;
			}
			bool isRef = pp.eat("@");
			TypeP t = pp.type();
			bool opt = pp.eat("?");
			std::string dflt;
			if (pp.eat("=")) { // `= default`: a literal; a string runs to its closing quote (it may hold commas)
				pp.ws();
				size_t b = pp.i;
				if (pp.i < params.size() && params[pp.i] == '"') {
					pp.i++;
					while (pp.i < params.size() && params[pp.i] != '"') pp.i += params[pp.i] == '\\' ? 2 : 1;
					pp.i++;
				} else
					while (pp.i < params.size() && params[pp.i] != ',') pp.i++;
				dflt = params.substr(b, pp.i - b);
				while (!dflt.empty() && dflt.back() == ' ') dflt.pop_back();
			}
			if (r->variadic || byName) { // by name only
				r->kwNames.push_back(pname);
				r->kwTypes.push_back(t);
				if (!pp.eat(",")) break;
				continue;
			}
			r->names.push_back(pname);
			r->defaults.push_back(dflt);
			r->ref.push_back(isRef);
			r->params.push_back(t);
			r->optional.push_back(opt);
			r->variadic |= var;
			if (!pp.eat(","))
				break;
		}
		std::string res = line.substr(line.find("->", close) + 2);
		RowParser rp(res);
		r->ret = rp.type();
		if (!r->scope.empty() && r->scope[0] != '@') {
			RowParser sp(r->scope);
			r->recv = sp.type();
		}
		r->needsNumeric = (r->scope.find("seq[T]") == 0 || r->scope.find("list[T]") == 0 || r->scope.find("tuple[T") == 0 || r->scope.find("set[T]") == 0) && (r->name == "sum" || r->name == "average" || r->name == "median" || r->name == "stddev" || r->name == "variance" || r->name == "product" || r->name == "cumsum" || r->name == "diff");
		const SigRow *raw = r.get();
		rows.push_back(std::move(r));
		const std::string &sc = raw->scope;
		if (sc.empty()) add("", raw);
		else if (sc[0] == '@') add(sc, raw);
		else if (sc.compare(0, 3, "seq") == 0) { add("list", raw); add("tuple", raw); }
		else if (sc.compare(0, 4, "list") == 0) add("list", raw);
		else if (sc.compare(0, 5, "tuple") == 0) add("tuple", raw);
		else if (sc == "str") add("str", raw);
		else if (sc.compare(0, 4, "dict") == 0) add("dict", raw);
		else if (sc.compare(0, 3, "set") == 0) add("set", raw);
		else if (sc == "num" || sc == "int" || sc == "float" || sc == "bigint") add("num", raw);
		else if (sc == "range") add("range", raw);
		else if (sc == "bytes") add("bytes", raw);
		else if (sc == "fixed") add("fixed", raw);
		else if (sc.compare(0, 6, "vector") == 0) add("vector", raw);
		else if (strictOpaqueClass(sc.substr(0, sc.find('[')))) add(sc.substr(0, sc.find('[')), raw);
	}
};
Tables &tables() {
	static Tables t;
	return t;
}
} // namespace

const std::vector<const SigRow *> &strictRows(const std::string &scope, const std::string &name) {
	auto &t = tables();
	auto s = t.byScope.find(scope);
	if (s == t.byScope.end())
		return t.none;
	auto n = s->second.find(name);
	return n == s->second.end() ? t.none : n->second;
}
bool strictHasScope(const std::string &scope) { return tables().byScope.count(scope) != 0; }
std::vector<std::string> strictRowNames(const std::string &scope) {
	std::vector<std::string> r;
	auto s = tables().byScope.find(scope);
	if (s != tables().byScope.end())
		for (auto &kv : s->second)
			r.push_back(kv.first);
	return r;
}
std::string strictScopeKey(TypeP t) {
	switch (t->k) {
	case TK::Str: return "str";
	case TK::List: return "list";
	case TK::Set: return "set";
	case TK::Dict: return "dict";
	case TK::Tuple: return "tuple";
	case TK::Int:
	case TK::Float:
	case TK::BigInt: return "num";
	case TK::Range: return "range";
	case TK::Bytes: return "bytes";
	case TK::Json: return "json";
	case TK::Fixed: return "fixed";
	case TK::Vector: return "vector";
	case TK::Class: return strictOpaqueClass(t->name) ? t->name : "";
	default: return "";
	}
}

std::vector<std::string> strictUncoveredMethods(const std::vector<std::string> &lines) {
	std::vector<std::string> out;
	for (auto &l : lines) {
		size_t sp = l.find(' ');
		std::string kind = l.substr(0, sp), name = l.substr(sp + 1);
		std::string key = kind == "string" ? "str" : kind == "int" ? "num" : kind;
		if (strictRows(key, name).empty())
			out.push_back(l);
	}
	return out;
}
std::vector<std::string> strictMethodSignatureNames() {
	std::vector<std::string> r;
	for (const char *k : {"str", "list", "tuple", "set", "dict", "num", "range", "bytes"})
		for (auto &n : strictRowNames(k))
			r.push_back(std::string(k) + " " + n);
	return r;
}

// ---- rows of libraries with a signature file (src/strict_libs.cpp)
// `num` in what a library gives back (a result, a field) is an int or a float; as a parameter it stays "any number"
static TypeP givenNum(TypeP t) {
	if (!t) return t;
	if (t->k == TK::Any && t->name == "num") return tUnion({tInt(), tFloat()});
	if (t->k != TK::Union && t->k != TK::List && t->k != TK::Dict) return t;
	std::vector<TypeP> args;
	for (TypeP a : t->args) args.push_back(givenNum(a));
	return t->k == TK::Union ? tUnion(args, t->flex) : args.size() == 1 ? tList(args[0]) : args.size() == 2 ? tDict(args[0], args[1]) : t;
}
void strictAddLibRow(const std::string &sig, bool instanceMethod, const std::map<std::string, TypeP> &typeNames) {
	gLibNames = &typeNames;
	// an instance method "@Mod.Class.name(...)" is a row of the scope "Mod.Class" (the opaque class); a function, constructor or static one keeps its "@Mod.Class" scope
	tables().parse(instanceMethod && sig[0] == '@' ? sig.substr(1) : sig);
	tables().rows.back()->lib = true;
	tables().rows.back()->ret = givenNum(tables().rows.back()->ret);
	gLibNames = nullptr;
}
TypeP strictParseLibType(const std::string &text, const std::map<std::string, TypeP> &typeNames) {
	gLibNames = &typeNames;
	RowParser p(text);
	TypeP t = p.type();
	gLibNames = nullptr;
	return givenNum(t);
}
static std::map<std::string, std::map<std::string, std::pair<TypeP, bool>>> &libFields() {
	static std::map<std::string, std::map<std::string, std::pair<TypeP, bool>>> m;
	return m;
}
void strictAddLibField(const std::string &cls, const std::string &name, TypeP t, bool readonly) { libFields()[cls][name] = {t, readonly}; }
TypeP strictLibField(const std::string &cls, const std::string &name, bool *readonly) {
	for (std::string c = cls; !c.empty();) {
		auto it = libFields().find(c);
		if (it != libFields().end()) {
			auto f = it->second.find(name);
			if (f != it->second.end()) {
				if (readonly) *readonly = f->second.second;
				return f->second.first;
			}
		}
		auto up = libParents().find(c);
		c = up == libParents().end() ? "" : up->second;
	}
	return nullptr;
}
void strictAddLibConstants(const std::string &scope, const std::map<std::string, TypeP> &c) { libConstants()[scope] = c; }
void strictDropModule(const std::string &module) {
	auto &m = tables().byScope;
	for (auto it = m.begin(); it != m.end();)
		it = it->first == "@" + module || it->first.compare(0, module.size() + 2, "@" + module + ".") == 0 ? m.erase(it) : std::next(it);
}
void strictAddLibOpaque(const std::string &cls, const std::string &parent) {
	libOpaque().insert(cls);
	if (!parent.empty()) libParents()[cls] = parent;
}
void strictCopyParentRows(const std::string &cls, const std::string &parent) { // a child class has its parent's methods (its own win)
	auto &t = tables();
	auto ps = t.byScope.find(parent);
	if (ps == t.byScope.end()) return;
	for (auto &kv : ps->second)
		if (!t.byScope[cls].count(kv.first))
			t.byScope[cls][kv.first] = kv.second;
}

// ------------------------------------------------------------------ D211: named arguments
NamedBind strictBindNames(const SigRow *r, const std::vector<std::string> &given) {
	NamedBind nb;
	size_t P = r->params.size(), k = 0;
	while (k < given.size() && given[k].empty()) k++;
	bool anyName = k < given.size();
	bool hasNames = false;
	for (auto &n : r->names) hasNames |= !n.empty();
	if (anyName && !hasNames) { nb.kind = "nonames"; nb.problem = "has no parameter names"; return nb; }
	if (k > P && !r->variadic) { nb.kind = "arity"; return nb; }
	nb.src.assign(std::max(P, k), -1);
	nb.fill.assign(std::max(P, k), "");
	for (size_t i = 0; i < k; i++) nb.src[i] = (int)i;
	size_t high = k; // one past the last position that is given
	for (size_t j = k; j < given.size(); j++) {
		if (std::find(r->kwNames.begin(), r->kwNames.end(), given[j]) != r->kwNames.end()) {
			if (std::find(given.begin() + k, given.begin() + j, given[j]) != given.begin() + j) { nb.kind = "twice"; nb.name = given[j]; nb.problem = "got '" + given[j] + "' twice"; return nb; }
			continue;
		}
		size_t idx = P;
		for (size_t p = 0; p < P; p++)
			if (r->names[p] == given[j]) { idx = p; break; }
		if (idx == P) { nb.kind = "unknown"; nb.name = given[j]; nb.problem = "has no parameter '" + given[j] + "'"; return nb; }
		if (r->variadic && idx + 1 == P) { nb.kind = "variadic"; nb.name = given[j]; nb.problem = "'" + given[j] + "' takes any number of values: pass them by position"; return nb; }
		if (nb.src[idx] >= 0) { nb.kind = "twice"; nb.name = given[j]; nb.problem = "got '" + given[j] + "' twice"; return nb; }
		nb.src[idx] = (int)j;
		high = std::max(high, idx + 1);
	}
	for (size_t p = 0; p < P; p++) {
		if (nb.src[p] >= 0) continue;
		bool var = r->variadic && p + 1 == P;
		if (p < high) {
			if (r->defaults[p].empty() && r->lib && r->optional[p]) { nb.fill[p] = "None"; continue; }
			if (r->defaults[p].empty()) { nb.kind = r->optional[p] ? "skip" : "missing"; nb.name = r->names[p]; nb.problem = r->optional[p] ? "cannot skip '" + r->names[p] + "' (it has no default value): pass it" : "needs '" + r->names[p] + "'"; return nb; }
			nb.fill[p] = r->defaults[p];
		} else if (!r->optional[p] && !var && r->defaults[p].empty()) { nb.kind = "missing"; nb.name = r->names[p]; nb.problem = "needs '" + r->names[p] + "'"; return nb; }
	}
	nb.src.resize(std::max(high, k));
	nb.fill.resize(nb.src.size());
	nb.ok = true;
	return nb;
}
char strictDefaultKind(const std::string &t, std::string *str) {
	if (t == "true" || t == "false") { if (str) *str = t; return 'b'; }
	if (t == "None") return 'n';
	if (!t.empty() && t[0] == '"') {
		std::string o;
		for (size_t i = 1; i + 1 < t.size(); i++) {
			if (t[i] == '\\' && i + 2 < t.size()) {
				char c = t[++i];
				o += c == 't' ? '\t' : c == 'n' ? '\n' : c == 'r' ? '\r' : c == 'v' ? '\v' : c == 'f' ? '\f' : c;
			} else o += t[i];
		}
		if (str) *str = o;
		return 's';
	}
	if (str) *str = t;
	return t.find('.') != std::string::npos ? 'f' : 'i';
}
std::vector<std::string> strictParamNames(const std::vector<const SigRow *> &rows) {
	std::vector<std::string> r;
	for (auto *row : rows)
		for (auto *from : {&row->names, &row->kwNames})
			for (auto &n : *from)
				if (!n.empty() && std::find(r.begin(), r.end(), n) == r.end()) r.push_back(n);
	return r;
}

static int editDist(const std::string &a, const std::string &b) {
	std::vector<int> prev(b.size() + 1), cur(b.size() + 1);
	for (size_t j = 0; j <= b.size(); j++) prev[j] = (int)j;
	for (size_t i = 1; i <= a.size(); i++) {
		cur[0] = (int)i;
		for (size_t j = 1; j <= b.size(); j++) cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + (a[i - 1] != b[j - 1])});
		prev = cur;
	}
	return prev[b.size()];
}
std::string strictUnknownName(const std::vector<const SigRow *> &rows, const std::vector<std::string> &given, std::string &name) {
	auto names = strictParamNames(rows);
	for (auto &n : given)
		if (!n.empty() && std::find(names.begin(), names.end(), n) == names.end()) { name = n; return "has no parameter '" + n + "'"; }
	name.clear();
	return "has no signature that takes these names together";
}
NamedPlan strictPlanNames(const std::vector<const SigRow *> &rows, const std::vector<std::string> &given, const std::string &shown) {
	NamedPlan pl;
	std::string firstKind, firstProblem, firstName;
	for (const SigRow *r : rows) {
		NamedBind nb = strictBindNames(r, given);
		if (nb.ok) {
			pl.ok = true;
			pl.src = nb.src;
			pl.fill = nb.fill;
			return pl;
		}
		auto rank = [](const std::string &k) { return k == "arity" || k == "nonames" ? 0 : k == "unknown" ? 1 : 2; }; // the row that came closest tells what is wrong
		if (firstKind.empty() || rank(nb.kind) > rank(firstKind)) { firstKind = nb.kind; firstProblem = nb.problem; firstName = nb.name; }
	}
	if (firstKind == "unknown") firstProblem = strictUnknownName(rows, given, firstName);
	pl.kind = firstKind.empty() ? "arity" : firstKind;
	pl.error = shown + " " + (firstKind == "arity" || firstKind.empty() ? "got the wrong number of arguments" : firstProblem);
	if (firstKind == "unknown" && !firstName.empty()) {
		std::string best;
		int bd = 3;
		auto names = strictParamNames(rows);
		for (auto &n : names) { int d = editDist(firstName, n); if (d < bd) { bd = d; best = n; } }
		if (!best.empty()) pl.error += " (did you mean '%" + best + "'?)";
		else if (!names.empty()) { pl.error += " (its parameters:"; for (auto &n : names) pl.error += " " + n; pl.error += ')'; }
	}
	return pl;
}
