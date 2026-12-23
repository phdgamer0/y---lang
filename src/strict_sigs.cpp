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
	t.args = flat;
	t.flex = flex;
	return intern(t);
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
				b = copy;
				return true;
			}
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
			if (!strictUnify(p->args[i], a->args[i], b))
				return false;
		return strictUnify(p->ret, a->ret, b);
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
		for (TypeP x : p->args)
			e.push_back(strictSubst(x, b, self));
		return p->flex ? tVarTuple(e[0]) : tTuple(e);
	}
	case TK::Union: {
		std::vector<TypeP> e;
		for (TypeP x : p->args)
			e.push_back(strictSubst(x, b, self));
		return tUnion(e);
	}
	case TK::Func: {
		std::vector<TypeP> e;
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
static const char *kRows = R"ROWS(
# ---- global functions
# concurrency (VM only, docs/concurrency.md): handles are opaque classes, the element types of Channel[T] / Task / Mutex / Atomic are erased to any
.__spawn(any, *any) -> task[any]
.__spawn_block(any) -> task[any]
.__spawn_detached(any, *any) -> None
.__spawn_block_detached(any) -> None
.current_task() -> task[any]
.yield() -> None
.sleep(num) -> None
.__shield_end() -> None
.Channel(*any) -> channel[any]
.Mutex(*any) -> mutex[any]
.RwLock(*any) -> rwlock[any]
.__spawn_at(int, any, *any) -> task[any]
.__spawn_block_at(int, any) -> task[any]
.__thread_block(any) -> thread[any]
.Atomic(*any) -> atomic[any]
.__select_new(bool, any) -> selecth
.__ffi_bind(int, str) -> int
.__ffi_struct(int, str, any) -> int
.println(*any) -> None
.print(*any) -> None
.eprintln(*any) -> None
.eprint(*any) -> None
.length(sized) -> int
.input() -> str
.input(any) -> str
.input(any, bool) -> bool
.input(any, int) -> int
.input(any, float) -> float
.input(any, any) -> str
.int() -> int
.int(any) -> int
.float() -> float
.float(any) -> float
.bool(any) -> bool
.bigint(any) -> bigint
.int8(any) -> int8
.c_char(any) -> int8
.int16(any) -> int16
.int32(any) -> int32
.int64(any) -> int64
.uint8(any) -> uint8
.uint16(any) -> uint16
.uint32(any) -> uint32
.uint64(any) -> uint64
.byte(any) -> uint8
.float32(any) -> float32
.float64(any) -> float64
.string() -> str
.string(any) -> str
.list(iter[T]) -> list[T]
.list(int) -> list[int]
.list(float) -> list[float]
.list(bool) -> list[bool]
.list(T, T, *T) -> list[T]
.bytes() -> bytes
.bytes(int) -> bytes
.bytes(str) -> bytes
.bytes(bytes) -> bytes
.bytes(iter[uint8]) -> bytes
.bytes(iter[int]) -> bytes
.set(iter[T]) -> set[T]
.set(T, T, *T) -> set[T]
.pair(cont[K], cont[V]) -> pair[K, V]
.dict(pair[K, V], *pair[K, V]) -> dict[K, V]
.typeof(any) -> str
.isConst(any) -> bool
.isLocked(any) -> bool
.repr(any) -> str
.exit() -> None
.exit(int) -> None
.range(num) -> range
.range(num, num) -> range
.range(num, num, num) -> range
.range(xnum) -> range
.range(xnum, xnum) -> range
.range(xnum, xnum, xnum) -> range
.max(int, int, int?) -> int
.max(float, float, float?) -> float
.max(str, str) -> str
.max(iter[int]) -> int
.max(iter[float]) -> float
.max(iter[str]) -> str
.min(int, int, int?) -> int
.min(float, float, float?) -> float
.min(str, str) -> str
.min(iter[int]) -> int
.min(iter[float]) -> float
.min(iter[str]) -> str
.sum(iter[int]) -> int
.sum(iter[int], *iter[int]) -> int
.sum(iter[list[T]]) -> list[T]
.sum(bytes) -> int
.min(bytes) -> uint8
.max(bytes) -> uint8
.sum(iter[float]) -> float
.sum(iter[float], *iter[float]) -> float
.abs(int) -> int
.abs(float) -> float
.abs(bigint) -> bigint
.abs(fx) -> fx
.max(fx, fx, fx?) -> fx
.min(fx, fx, fx?) -> fx
.max(iter[fx]) -> fx
.min(iter[fx]) -> fx
.sum(iter[fx]) -> fx
.round(num) -> int
.round(float, int) -> int | float
.round(int, int) -> int | float
.chr(int) -> str
.ord(str) -> int
.divmod(int, int) -> tuple[int, int]
.divmod(num, num) -> tuple[int, float]
.clamp(int, int, int) -> int
.clamp(float, float, float) -> float
.tuple(iter[T]) -> tuple[T, ...]
.tuple(T, T, *T) -> tuple[T, ...]
.sorted(iter[T]) -> list[T]
.sorted(iter[T], bool) -> list[T]
.reversed(iter[T]) -> list[T]
.enumerate(iter[T]) -> list[tuple[int, T]]
.enumerate(iter[T], int) -> list[tuple[int, T]]
.any(iter[T]) -> bool
.all(iter[T]) -> bool
.zip(iter[A], iter[B]) -> list[tuple[A, B]]
.zip(iter[A], iter[B], iter[C]) -> list[tuple[A, B, C]]
.swap(T, T) -> None
.__format__(any, str) -> str

# ---- sequences (list and tuple)
list[T].get(int) -> T | None
list[T].get(int, T) -> T
seq[T].count(T) -> int
seq[T].index(T) -> int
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
seq[T].sorted(bool) -> self
seq[T].join() -> str
seq[T].join(str) -> str
seq[T].first() -> T
seq[T].last() -> T
seq[T].is_empty() -> bool
seq[T].is_sorted() -> bool
seq[T].contains(T) -> bool
seq[T].contains_all(iter[T]) -> bool
seq[T].contains_any(iter[T]) -> bool
seq[T].starts_with(iter[T]) -> bool
seq[T].ends_with(iter[T]) -> bool
seq[T].all() -> bool
seq[T].any() -> bool
seq[T].none() -> bool
seq[T].all(function[(T) -> bool]) -> bool
seq[T].any(function[(T) -> bool]) -> bool
seq[T].none(function[(T) -> bool]) -> bool
seq[T].All_Of(function[(T) -> bool]) -> bool
seq[T].Any_Of(function[(T) -> bool]) -> bool
seq[T].None_Of(function[(T) -> bool]) -> bool
seq[T].One_Of(function[(T) -> bool]) -> bool
seq[T].binary_search(T) -> int
seq[T].find(function[(T) -> bool]) -> T | None
seq[T].find_index(function[(T) -> bool]) -> int
seq[T].find_last(function[(T) -> bool]) -> int
seq[T].index_of_all(T) -> list[int]
seq[T].max_by(function[(T) -> U]) -> T
seq[T].min_by(function[(T) -> U]) -> T
seq[T].sum_by(function[(T) -> U]) -> U
seq[T].count_by(function[(T) -> U]) -> dict[U, int]
seq[T].group_by(function[(T) -> U]) -> dict[U, list[T]]
seq[T].fold(U, function[(U, T) -> U]) -> U
seq[T].reduce(function[(T, T) -> T]) -> T
seq[T].reduce(U, function[(U, T) -> U]) -> U
seq[T].reduce(function[(T, T) -> T], T) -> T
list[T].scan(function[(U, T) -> U], U) -> list[U]
seq[T].each(function[(T) -> None]) -> self
seq[T].to_list() -> list[T]
seq[T].to_set() -> set[T]
seq[tuple[K, V]].to_dict() -> dict[K, V]
list[T].chunk(int) -> list[list[T]]
list[T].partition(function[(T) -> bool]) -> list[list[T]]
seq[T].copy() -> self
seq[list[U]].transpose() -> list[list[U]]
# ---- tuples: the methods that change the length give a tuple of any length (probed on the VM: they return a tuple)
tuple[T, ...].take(int) -> tuple[T, ...]
tuple[T, ...].drop(int) -> tuple[T, ...]
tuple[T, ...].sample(int) -> tuple[T, ...]
tuple[T, ...].reversed() -> tuple[T, ...]
tuple[T, ...].reverse() -> tuple[T, ...]
tuple[T, ...].map(function[(T) -> U]) -> tuple[U, ...]
tuple[T, ...].select(function[(T) -> bool]) -> tuple[T, ...]
tuple[T, ...].reject(function[(T) -> bool]) -> tuple[T, ...]
tuple[T, ...].filter(function[(T) -> bool]) -> tuple[T, ...]
tuple[T, ...].take_while(function[(T) -> bool]) -> tuple[T, ...]
tuple[T, ...].drop_while(function[(T) -> bool]) -> tuple[T, ...]
tuple[T, ...].sorted_by(function[(T) -> U]) -> tuple[T, ...]
tuple[T, ...].cumsum() -> tuple[T, ...]
tuple[T, ...].diff() -> tuple[T, ...]
tuple[T, ...].scan(function[(U, T) -> U], U) -> tuple[U, ...]
tuple[T, ...].flat_map(function[(T) -> list[U]]) -> tuple[U, ...]
tuple[T, ...].windows(int) -> tuple[tuple[T, ...], ...]
tuple[T, ...].pairs() -> tuple[tuple[T, T], ...]
tuple[T, ...].enumerate() -> tuple[tuple[int, T], ...]
tuple[T, ...].enumerate(int) -> tuple[tuple[int, T], ...]
tuple[T, ...].zip(iter[U]) -> tuple[tuple[T, U], ...]
tuple[T, ...].partition(function[(T) -> bool]) -> list[tuple[T, ...]]

# ---- list only (the length of a tuple is part of its type, so these have no tuple row)
list[T].enumerate() -> list[tuple[int, T]]
list[T].enumerate(int) -> list[tuple[int, T]]
list[T].pairs() -> list[tuple[T, T]]
list[T].windows(int) -> list[list[T]]
list[T].sample(int) -> list[T]
list[T].cumsum() -> list[T]
list[T].diff() -> list[T]
list[T].zip(iter[U]) -> list[tuple[T, U]]
list[list[U]].flatten() -> list[U]
list[T].flatten() -> list[T]
list[T].sorted_by(function[(T) -> U]) -> list[T]
list[T].reversed() -> list[T]
list[T].map(function[(T) -> U]) -> list[U]
list[T].flat_map(function[(T) -> list[U]]) -> list[U]
list[T].select(function[(T) -> bool]) -> list[T]
list[T].reject(function[(T) -> bool]) -> list[T]
list[T].filter(function[(T) -> bool]) -> list[T]
list[T].take(int) -> list[T]
list[T].drop(int) -> list[T]
list[T].take_while(function[(T) -> bool]) -> list[T]
list[T].drop_while(function[(T) -> bool]) -> list[T]
!list[T].compact() -> self
!list[T].insert(int, T) -> self
!list[T].remove(T) -> self
!list[T].clear() -> self
!list[T].extend(iter[T]) -> self
!list[T].shuffle() -> self
!list[T].rotate(int) -> self
!list[T].unique() -> self
!list[T].fill(T) -> self
!list[T].reverse() -> self
!list[T].reverse(bool) -> self
list[T].reverse(bool, function[(T) -> U]) -> list[U]
!list[T].append(T) -> self
!list[T].sort() -> self
!list[T].sort(bool) -> self
!list[T].sort(bool, bool) -> self
!list[T].sort(bool, bool, function[(T, T) -> bool]) -> self
!list[T].sort_by(function[(T) -> U]) -> self
!list[T].dedup() -> self
!list[T].insert_sorted(T) -> self
!list[T].interleave(iter[T]) -> self
!list[T].intersperse(T) -> self
!list[T].remove_all(T) -> self
!list[T].remove_if(function[(T) -> bool]) -> self
!list[T].repeat(int) -> self
!list[T].retain(function[(T) -> bool]) -> self
!list[T].swap(int, int) -> self
!list[T].resize(int) -> self
!list[T].reserve(int) -> self
!list[T].pop() -> T
!list[T].pop(int) -> T
!list[T].MaxHeapify() -> self
!list[T].MinHeapify() -> self
!list[T].MaxHeapPop() -> T
!list[T].MinHeapPop() -> T
!list[T].MaxHeapPush(T) -> self
!list[T].MinHeapPush(T) -> self

# ---- strings
str.capitalize(bool?) -> str
str.casefold(bool?) -> str
str.lower(bool?) -> str
str.upper(bool?) -> str
str.swapcase() -> str
str.title() -> str
str.reverse(bool?) -> str
str.sort(bool?, bool?) -> str
str.camel_case() -> str
str.snake_case() -> str
str.kebab_case() -> str
str.slug() -> str
str.squeeze() -> str
str.dedent() -> str
str.escape() -> str
str.unescape() -> str
str.trim(str?) -> str
str.trim_left(str?) -> str
str.trim_right(str?) -> str
str.strip(str?, bool?) -> str
str.lstrip(str?, bool?) -> str
str.rstrip(str?, bool?) -> str
str.center(int, str?, bool?) -> str
str.ljust(int, str?, bool?) -> str
str.rjust(int, str?, bool?) -> str
str.pad_left(int, str?) -> str
str.pad_right(int, str?) -> str
str.zfill(int) -> str
str.replace(str, str) -> str
str.replace_first(str, str) -> str
str.replace_last(str, str) -> str
str.remove(str) -> str
str.remove_prefix(str) -> str
str.remove_suffix(str) -> str
str.insert(int, str) -> str
str.append(str) -> str
str.indent(int) -> str
str.indent(int, str) -> str
str.wrap(int) -> str
str.truncate(int) -> str
str.truncate(int, str) -> str
str.ascii() -> int
str.repeat(int) -> str
str.reserve(int) -> str
str.resize(int) -> str
# non-mutating twins of the methods above (include/ylang/str_twins.hpp): a new string, the receiver stays
str.uppered() -> str
str.lowered() -> str
str.capitalized() -> str
str.casefolded() -> str
str.swapcased() -> str
str.titled() -> str
str.reversed() -> str
str.sorted() -> str
str.sorted(bool) -> str
str.stripped(str?) -> str
str.lstripped(str?) -> str
str.rstripped(str?) -> str
str.trimmed(str?) -> str
str.trimmed_left(str?) -> str
str.trimmed_right(str?) -> str
str.centered(int, str?) -> str
str.ljusted(int, str?) -> str
str.rjusted(int, str?) -> str
str.padded_left(int, str?) -> str
str.padded_right(int, str?) -> str
str.zfilled(int) -> str
str.replaced(str, str) -> str
str.replaced_first(str, str) -> str
str.replaced_last(str, str) -> str
str.removed(str) -> str
str.removed_prefix(str) -> str
str.removed_suffix(str) -> str
str.inserted(int, str) -> str
str.appended(str) -> str
str.indented(int) -> str
str.indented(int, str) -> str
str.dedented() -> str
str.wrapped(int) -> str
str.truncated(int) -> str
str.truncated(int, str) -> str
str.repeated(int) -> str
str.squeezed() -> str
str.snake_cased() -> str
str.kebab_cased() -> str
str.camel_cased() -> str
str.slugged() -> str
str.escaped() -> str
str.unescaped() -> str
str.resized(int) -> str
str.count(str) -> int
str.count(str, int, int) -> int
str.index(str) -> int
str.find(str) -> int
str.find(str, int) -> int
str.rfind(str) -> int
str.endswith(str) -> bool
str.startswith(str) -> bool
str.starts_with(str) -> bool
str.ends_with(str) -> bool
str.contains(str) -> bool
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
str.chars(int) -> list[str]
str.chars(int, int) -> list[str]
str.split() -> list[str]
str.split(str) -> list[str]
str.words() -> list[str]
str.lines() -> list[str]
str.bytes() -> list[int]
str.char_codes() -> list[int]
str.partition(str) -> tuple[str, str, str]
str.rpartition(str) -> tuple[str, str, str]
str.split_at(int) -> tuple[str, str]
str.after(str) -> str
str.before(str) -> str
str.between(str, str) -> str
str.common_prefix(str) -> str
str.levenshtein(str) -> int
str.to_int() -> int
str.to_int(int) -> int
str.to_float() -> float
str.All_Of(function[(str) -> bool]) -> bool
str.Any_Of(function[(str) -> bool]) -> bool
str.None_Of(function[(str) -> bool]) -> bool
str.One_Of(function[(str) -> bool]) -> bool
str.select(function[(str) -> bool]) -> str
str.reject(function[(str) -> bool]) -> str
str.map(function[(str) -> str]) -> str
str.map(function[(str) -> U]) -> list[U]
str.find(function[(str) -> bool]) -> str | None
str.partition(function[(str) -> bool]) -> list[str]

# ---- dict
dict[K, V].select(function[(K) -> bool]) -> dict[K, V]
dict[K, V].reject(function[(K) -> bool]) -> dict[K, V]
dict[K, V].partition(function[(K) -> bool]) -> list[dict[K, V]]
dict[K, V].map(function[(K) -> U]) -> list[U]
dict[K, V].find(function[(K) -> bool]) -> K | None
dict[K, V].All_Of(function[(K) -> bool]) -> bool
dict[K, V].Any_Of(function[(K) -> bool]) -> bool
dict[K, V].None_Of(function[(K) -> bool]) -> bool
dict[K, V].One_Of(function[(K) -> bool]) -> bool
dict[K, V].get(K) -> V | None
dict[K, V].get(K, V) -> V
!dict[K, V].get_default(K, V) -> V
!dict[K, V].clear() -> self
!dict[K, V].update(dict[K, V]) -> self
!dict[K, V].pop(K) -> V
!dict[K, V].pop() -> V
!dict[K, V].merge(dict[K, V]) -> self
!dict[K, V].get_or_insert(K, V) -> V
dict[K, V].keys() -> list[K]
dict[K, V].values() -> list[V]
dict[K, V].items() -> list[tuple[K, V]]
dict[K, V].copy() -> self
dict[K, V].count(function[(K, V) -> bool]) -> int
dict[K, V].all(function[(K, V) -> bool]) -> bool
dict[K, V].any(function[(K, V) -> bool]) -> bool
dict[K, V].filter_keys(function[(K) -> bool]) -> dict[K, V]
dict[K, V].filter_values(function[(V) -> bool]) -> dict[K, V]
dict[K, V].find_key(V) -> K | None
dict[K, V].has_key(K) -> bool
dict[K, V].has_value(V) -> bool
dict[K, V].invert() -> dict[V, K]
dict[K, V].is_empty() -> bool
dict[K, V].key_of_max() -> K
dict[K, V].key_of_min() -> K
dict[K, V].map_keys(function[(K) -> U]) -> dict[U, V]
dict[K, V].map_values(function[(V) -> U]) -> dict[K, U]
!dict[K, V].merge_with(dict[K, V], function[(V, V) -> V]) -> self
dict[K, V].sorted_by_value() -> list[tuple[K, V]]
dict[K, V].sorted_by_value(bool) -> list[tuple[K, V]]
dict[K, V].sorted_keys() -> list[K]
dict[K, V].sorted_keys(bool) -> list[K]
dict[K, V].to_list() -> list[tuple[K, V]]

# ---- set
set[T].select(function[(T) -> bool]) -> set[T]
set[T].reject(function[(T) -> bool]) -> set[T]
set[T].map(function[(T) -> U]) -> set[U]
set[T].partition(function[(T) -> bool]) -> list[set[T]]
set[T].find(function[(T) -> bool]) -> T | None
set[T].All_Of(function[(T) -> bool]) -> bool
set[T].Any_Of(function[(T) -> bool]) -> bool
set[T].None_Of(function[(T) -> bool]) -> bool
set[T].One_Of(function[(T) -> bool]) -> bool
!set[T].add(T) -> self
!set[T].remove(T) -> self
!set[T].discard(T) -> self
!set[T].pop() -> T
!set[T].clear() -> self
!set[T].add_all(iter[T]) -> self
!set[T].remove_all(iter[T]) -> self
set[T].union(set[T]) -> set[T]
set[T].intersection(set[T]) -> set[T]
set[T].difference(set[T]) -> set[T]
set[T].symmetric_difference(set[T]) -> set[T]
set[T].issubset(set[T]) -> bool
set[T].issuperset(set[T]) -> bool
set[T].isdisjoint(set[T]) -> bool
set[T].is_subset(set[T]) -> bool
set[T].is_superset(set[T]) -> bool
set[T].is_disjoint(set[T]) -> bool
set[T].join(str) -> str
set[T].all() -> bool
set[T].any() -> bool
set[T].copy() -> self
set[T].filter(function[(T) -> bool]) -> set[T]
set[T].is_empty() -> bool
set[T].max() -> T
set[T].min() -> T
set[T].sum() -> T
set[T].to_list() -> list[T]

# ---- numbers
fixed.wrapping_add(self) -> self
fixed.checked_add(self) -> self | None
fixed.saturating_add(self) -> self
fixed.overflowing_add(self) -> tuple[self, bool]
fixed.wrapping_sub(self) -> self
fixed.checked_sub(self) -> self | None
fixed.saturating_sub(self) -> self
fixed.overflowing_sub(self) -> tuple[self, bool]
fixed.wrapping_mul(self) -> self
fixed.checked_mul(self) -> self | None
fixed.saturating_mul(self) -> self
fixed.overflowing_mul(self) -> tuple[self, bool]
fixed.wrapping_neg() -> self
fixed.checked_neg() -> self | None
fixed.saturating_neg() -> self
fixed.overflowing_neg() -> tuple[self, bool]
fixed.wrapping_shl(any) -> self
fixed.checked_shl(any) -> self | None
fixed.overflowing_shl(any) -> tuple[self, bool]
fixed.abs() -> self
fixed.to_string() -> str
num.abs() -> self
num.bit_count() -> int
num.bit_length() -> int
num.ceil() -> int
num.floor() -> int
num.trunc() -> int
float.round() -> int
float.round(int) -> float
int.round() -> int
int.round(int) -> int
bigint.round() -> bigint
num.clamp(self, self) -> self
num.degrees() -> float
num.radians() -> float
num.digit_sum() -> int
num.digits() -> list[int]
num.base(int) -> str
int.divmod(int) -> tuple[int, int]
num.factorial() -> int
num.gcd(int) -> int
num.lcm(int) -> int
num.is_between(num, num) -> bool
num.is_even() -> bool
num.is_odd() -> bool
num.is_prime() -> bool
num.is_integer() -> bool
num.is_inf() -> bool
num.is_nan() -> bool
num.lerp(num, num) -> float
num.percent_of(num) -> float
int.pow(int) -> int
float.pow(num) -> float
num.sign() -> int
num.sqrt() -> float
int.times(function[(int) -> None]) -> int
num.to_base(int) -> str
num.to_binary() -> str
num.to_hex() -> str
num.to_octal() -> str
num.to_string() -> str
num.to_string(int) -> str

# ---- range
# ---- bytes (docs/bytes-type.md): one uint8 per element; stores take a uint8 or a plain int literal
!bytes.append(uint8) -> self
!bytes.extend(bytes) -> self
!bytes.extend(iter[uint8]) -> self
!bytes.insert(int, uint8) -> self
!bytes.remove(uint8) -> self
!bytes.pop() -> uint8
!bytes.pop(int) -> uint8
!bytes.clear() -> self
!bytes.reverse() -> self
!bytes.reverse(bool) -> self
!bytes.sort() -> self
!bytes.sort(bool) -> self
!bytes.sort(bool, bool) -> self
bytes.find(uint8) -> int
bytes.find(bytes) -> int
bytes.index(uint8) -> int
bytes.index(bytes) -> int
bytes.count(uint8) -> int
bytes.count(bytes) -> int
bytes.hex() -> str
bytes.to_str() -> str
bytes.decode() -> str
range.min() -> int | float
range.max() -> int | float
range.step() -> int
range.reverse() -> range
range.reverse(bool) -> range

# ---- module Math (see strict_sigs.cpp for what is not covered)
@Math.Abs(int) -> int
@Math.Abs(float) -> float
@Math.Abs(bigint) -> bigint
@Math.Floor(num) -> int
@Math.Ceil(num) -> int
@Math.Trunc(num) -> int
@Math.Sqrt(num) -> float
@Math.Cbrt(num) -> float
@Math.Sgn(num) -> int
@Math.Sign(num) -> int
@Math.RadToDeg(num) -> float
@Math.DegToRad(num) -> float
@Math.MapRange(num, num, num, num, num) -> float
@Math.Sin(num) -> float
@Math.Cos(num) -> float
@Math.Tan(num) -> float
@Math.Sinh(num) -> float
@Math.Cosh(num) -> float
@Math.Tanh(num) -> float
@Math.Arcsin(num) -> float
@Math.Arccos(num) -> float
@Math.Arctan(num) -> float
@Math.Atan2(num, num) -> float
@Math.Log(num) -> float
@Math.Log2(num) -> float
@Math.Log10(num) -> float
@Math.Exp(num) -> float
@Math.Hypot(num, num) -> float
@Math.Lerp(num, num, num) -> float
@Math.Isqrt(int) -> int
@Math.Gcd(int, int) -> int
@Math.Gcd(bigint, bigint) -> bigint
@Math.Lcm(int, int) -> int
@Math.Lcm(bigint, bigint) -> bigint
@Math.Factorial(int) -> int
@Math.IsPrime(int) -> bool
@Math.Fib(int) -> int
@Math.Comb(int, int) -> int
@Math.Perm(int, int) -> int
@Math.Clamp(int, int, int) -> int
@Math.Clamp(float, float, float) -> float
@Math.Mean(iter[num]) -> float
@Math.Median(iter[num]) -> float
@Math.Variance(iter[num]) -> float
@Math.StdDev(iter[num]) -> float
@Math.Product(iter[int]) -> int
@Math.Product(iter[float]) -> float
@Math.ConvertToBase(str, int, int) -> str
# ---- module Random
@Random.RandFloat() -> float
@Random.RandChoice(iter[T]) -> T
@Random.Sample(set[T], int) -> set[T]
@Random.Sample(str, int) -> str
@Random.Sample(tuple[T, ...], int) -> tuple[T, ...]
@Random.Sample(iter[T], int) -> list[T]
# ---- module Time
@Time.Sleep(num) -> None
@Time.Now() -> float
@Time.Clock() -> float
# ---- module Os
@Os.Exists(str, str) -> bool
@Os.Exists(str) -> bool
@Os.IsDir(str) -> bool
@Os.IsFile(str) -> bool
@Os.FileSize(str) -> int
@Os.Cwd() -> str
@Os.ListNames(str) -> list[str]
@Os.Walk(str) -> list[str]
@Os.Glob(str) -> list[str]
@Os.MTime(str) -> float
# ---- vector (library Vector)
vector[T].dimension() -> int
vector[T].magnitude() -> float
vector[T].unitVec() -> vector[float]
!vector[T].vector_reversal() -> self
!vector[int].expand(int) -> self
!vector[T].shrink(int) -> self
vector[int].dot(vector[int]) -> int
vector[T].dot(vector[U]) -> float
vector[int].cross(vector[int]) -> float | vector[int]
vector[T].cross(vector[U]) -> float | vector[float]
vector[T].projectOnto(vector[U]) -> vector[float]
vector[T].All_Of(function[(T) -> bool]) -> bool
vector[T].Any_Of(function[(T) -> bool]) -> bool
vector[T].None_Of(function[(T) -> bool]) -> bool
vector[T].One_Of(function[(T) -> bool]) -> bool
vector[T].find(function[(T) -> bool]) -> T | None
vector[T].select(function[(T) -> bool]) -> vector[T]
vector[T].reject(function[(T) -> bool]) -> vector[T]
vector[T].partition(function[(T) -> bool]) -> list[vector[T]]
vector[T].map(function[(T) -> int]) -> vector[int]
vector[T].map(function[(T) -> float]) -> vector[float]
vector[T].map(function[(T) -> U]) -> list[U]
# ---- module Math, rest
@Math.Arcsinh(num) -> float
@Math.Arccosh(num) -> float
@Math.Arctanh(num) -> float
@Math.RoundToPower(int, num) -> int | float
@Math.RoundToPower(float, num) -> float
# ---- module Random, rest
@Random.Seed(int) -> None
@Random.Shuffle(list[T]) -> list[T]
@Random.Shuffle(str) -> str
@Random.Shuffle(tuple[T, ...]) -> tuple[T, ...]
# ---- module Time, rest
@Time.Format(num, str) -> str
@Time.Local(num) -> dict[str, int]
@Time.Parse(str, str) -> float
@Time.UtcOffset(num) -> int
# ---- module Os, rest
@Os.Make(str, str) -> None
@Os.Remove(str, bool?) -> None
@Os.MkDir(str) -> None
@Os.RmDir(str, bool?) -> None
@Os.Cd(str) -> None
@Os.Rename(str, str) -> None
@Os.Env(str) -> str | None
@Os.SetEnv(str, str) -> None
@Os.Copy(str, str) -> None
@Os.Direct(str, str) -> int
@Os.Console(str) -> int
@Os.Exec(str) -> str
# ---- module System
@System.Exit(int?) -> None
@System.Args() -> list[str]
@System.Argv() -> list[str]
@System.ProcessId() -> int
@System.Platform() -> str
@System.Color(str, str) -> str
@System.Beep(num, num) -> None
@System.ReadKey() -> str
# the standard streams (D172): System.stdout / System.stderr are an OutStream, System.stdin an InStream
outstream.write(str) -> None
outstream.write_line(str) -> None
outstream.write_line() -> None
outstream.flush() -> None
instream.read_line() -> str
instream.read() -> str
instream.lines() -> list[str]
@Os.Run(str) -> tuple[str, str, int]
# ---- module Events (synthetic keyboard and mouse input; a no-op without X11/XTest)
@Events.key_down(int) -> None
@Events.key_up(int) -> None
@Events.key_press(int) -> None
@Events.mouse_move(int, int) -> None
@Events.mouse_down(int) -> None
@Events.mouse_up(int) -> None
@Events.mouse_click(int) -> None
@Events.mouse_click_every(int, int, int) -> None
# ---- module Serial and the port it opens
@Serial.open(str, int) -> serial
serial.read(int) -> str
serial.write(str) -> int
serial.close() -> None
# ---- module Regex
@Regex.match(str, str | file) -> bool
@Regex.search(str, str | file) -> list[str]
@Regex.find_all(str, str | file) -> list[str]
@Regex.replace(str, str | file, str) -> str
@Regex.span(str, str | file, int?) -> list[int]
@Regex.spans(str, str | file) -> list[list[int]]
@Regex.find_iter(str, str | file) -> list[list[str]]
@Regex.named(str, str | file) -> dict[str, str]
@Regex.count(str, str | file) -> int
@Regex.split(str, str | file, int?) -> list[str]
@Regex.escape(str) -> str
@Regex.replace_with(str, str | file, function[(list[str]) -> str]) -> str
# ---- Stdlib 2 (D176): Process, Hash, Encoding, Csv, Itertools, Collections
@Process.run(list[str], str?, str?, num?, list[str]?) -> tuple[str, str, int]
@Process.which(str) -> str | None
@Process.spawn(list[str], str?, list[str]?) -> int
@Process.pid(int) -> int
@Process.poll(int) -> int | None
@Process.wait(int, num?) -> int
@Process.kill(int, int?) -> None
@Process.write(int, str) -> None
@Process.close_stdin(int) -> None
@Process.read(int, int, bool?) -> str
@Process.stream_open(int, int) -> bool
@Process.free(int, float?) -> None
@Hash.sha256(str) -> str
@Hash.sha1(str) -> str
@Hash.md5(str) -> str
@Hash.fast(str) -> int
@Hash.crc32(str) -> int
@Hash.sha256_file(str) -> str
@Hash.md5_file(str) -> str
@Encoding.base64_encode(str, bool?) -> str
@Encoding.base64_decode(str) -> str
@Encoding.hex_encode(str) -> str
@Encoding.hex_decode(str) -> str
@Encoding.url_encode(str) -> str
@Encoding.url_decode(str) -> str
@Json.parse(str) -> json
@Json.stringify(json, int?) -> str
@Csv.parse(str, str?) -> list[list[str]]
@Csv.stringify(list[list[str]], str?) -> str
@Itertools.chain(list[list[T]]) -> list[T]
@Itertools.product(list[T], list[U]) -> list[tuple[T, U]]
@Itertools.zip_longest(list[T], list[T], T) -> list[tuple[T, T]]
@Itertools.combinations(list[T], int) -> list[list[T]]
@Itertools.permutations(list[T], int?) -> list[list[T]]
@Itertools.windows(list[T], int) -> list[list[T]]
@Itertools.group_runs(list[T]) -> list[list[T]]
@Collections.counter(list[T]) -> dict[T, int]
@Collections.most_common(dict[T, int], int?) -> list[tuple[T, int]]
@Collections.bisect_left(list[T], T) -> int
@Collections.bisect_right(list[T], T) -> int
# ---- module FileStream and the file handle it returns
@FileStream.open(str | path, *int) -> file
@FileStream.safe_open(str | path) -> file | None
@FileStream.safe_open(str | path, T, *int) -> file | T
@FileStream.Path(*str | path) -> path
@FileStream.Permission() -> permission
@FileStream.Permission(int) -> permission
@FileStream.Mode.name(int) -> str
@FileStream.Direction.name(int) -> str
@FileStream.PathOption.name(int) -> str
@FileStream.Whence.name(int) -> str
task[U].join() -> U
task.done() -> bool
task.cancel() -> None
task.cancelled() -> bool
task.cancel_after(num | None) -> None
task.timed_out() -> bool
thread[U].join() -> U
thread.done() -> bool
thread.cancel() -> None
thread.cancelled() -> bool
thread.cancel_after(num | None) -> None
thread.timed_out() -> bool
@Task.each(seq[T], function[(T) -> None]) -> None
@Task.map(seq[T], function[(T) -> U]) -> list[U]
@Task.fold(seq[T], U, function[(U, T) -> U], function[(U, U) -> U]) -> U
channel[T].send(T, num?) -> None
channel[T].recv(num?) -> T
channel[T].try_send(T) -> bool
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
atomic[T].store(T) -> None
atomic[T].exchange(T) -> T
atomic[T].compare_exchange(T, T) -> bool
atomic[T].add(T) -> T
atomic[T].sub(T) -> T
atomic[T].wrapping_add(T) -> T
atomic[T].wrapping_sub(T) -> T
atomic[T].fetch_add(T) -> T
atomic[T].fetch_sub(T) -> T
selecth.recv(any) -> None
selecth.send(any, any) -> None
selecth.wait() -> int
selecth.value(*int) -> any
file.is_open() -> bool
file.write(any) -> None
file.write(any, bool) -> None
file.clear() -> None
file.read() -> str
file.read_lines() -> list[str]
file.read_lines(bool) -> list[str]
file.close() -> None
file.size() -> int
file.seek(int) -> int
file.seek(int, int) -> int
file.tell() -> int
file.rewind() -> None
file.eof() -> bool
file.flush() -> None
file.read_line() -> str | None
file.read_line(bool) -> str | None
file.read_bytes() -> bytes
file.read_bytes(int) -> bytes
file.read_raw() -> str
file.read_raw(int) -> str
file.write_bytes(str) -> int
file.write_bytes(list[int]) -> int
file.write_bytes(bytes) -> int
file.truncate() -> None
file.truncate(int) -> None
file.is_binary() -> bool
file.flags() -> int
file.path() -> path
file.permissions() -> permission
file.set_permissions(*int | permission) -> None
file.add_permissions(*int | permission) -> None
file.remove_permissions(*int | permission) -> None
file.owner_id() -> int
file.group_id() -> int
file.set_owner(int) -> None
file.set_owner(int, int) -> None
file.modified_time() -> float
file.set_modified_time(num) -> None
file.copy_to(str | path) -> path
file.copy_to(str | path, bool) -> path
file.move_to(str | path) -> path
file.remove() -> None
path.text() -> str
path.parent() -> path
path.name() -> str
path.stem() -> str
path.extension() -> str
path.is_absolute() -> bool
path.parts() -> list[str]
path.join(*str | path) -> path
path.absolute() -> path
path.normalize() -> path
path.canonical() -> path
path.relative(str | path) -> path
path.with_name(str | path) -> path
path.with_extension(str | path) -> path
path.exists() -> bool
path.is_file() -> bool
path.is_dir() -> bool
path.is_symlink() -> bool
path.list() -> list[path]
path.make_dir() -> None
path.open(*int) -> file
path.safe_open() -> file | None
path.safe_open(T, *int) -> file | T
path.size() -> int
path.permissions() -> permission
path.set_permissions(*int | permission) -> None
path.add_permissions(*int | permission) -> None
path.remove_permissions(*int | permission) -> None
path.owner_id() -> int
path.group_id() -> int
path.set_owner(int) -> None
path.set_owner(int, int) -> None
path.modified_time() -> float
path.set_modified_time(num) -> None
path.copy_to(str | path) -> path
path.copy_to(str | path, bool) -> path
path.move_to(str | path) -> path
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
permission.has(*int | permission) -> bool
permission.add(*int | permission) -> permission
permission.remove(*int | permission) -> permission
permission.to_int() -> int
permission.to_octal() -> str
permission.to_string() -> str
# ---- module Ffi (docs/ffi.md): raw memory and the last errno
@Ffi.alloc(int) -> ptr
@Ffi.free(ptr) -> None
@Ffi.offset(ptr, int) -> ptr
@Ffi.sizeof(str) -> uint64
@Ffi.read_bytes(ptr, int) -> bytes
@Ffi.write_bytes(ptr, int, bytes) -> None
@Ffi.cstr(ptr) -> str
@Ffi.errno() -> int32
@Ffi.strerror(int) -> str
@Ffi.read_int8(ptr, int) -> int8
@Ffi.write_int8(ptr, int, int8) -> None
@Ffi.read_int16(ptr, int) -> int16
@Ffi.write_int16(ptr, int, int16) -> None
@Ffi.read_int32(ptr, int) -> int32
@Ffi.write_int32(ptr, int, int32) -> None
@Ffi.read_int64(ptr, int) -> int64
@Ffi.write_int64(ptr, int, int64) -> None
@Ffi.read_uint8(ptr, int) -> uint8
@Ffi.write_uint8(ptr, int, uint8) -> None
@Ffi.read_uint16(ptr, int) -> uint16
@Ffi.write_uint16(ptr, int, uint16) -> None
@Ffi.read_uint32(ptr, int) -> uint32
@Ffi.write_uint32(ptr, int, uint32) -> None
@Ffi.read_uint64(ptr, int) -> uint64
@Ffi.write_uint64(ptr, int, uint64) -> None
@Ffi.read_float32(ptr, int) -> float32
@Ffi.write_float32(ptr, int, float32) -> None
@Ffi.read_float64(ptr, int) -> float64
@Ffi.write_float64(ptr, int, float64) -> None
@Ffi.read_ptr(ptr, int) -> ptr
@Ffi.write_ptr(ptr, int, ptr) -> None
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
		if (n == "task" || n == "thread" || n == "channel" || n == "mutex" || n == "rwlock" || n == "atomic" || n == "selecth") return tClass(n.c_str()); // concurrency handles (VM only; element types are erased)
		if (n == "file") return tClass("file");
		if (n == "path") return tClass("path");
		if (n == "permission") return tClass("permission");
		if (n == "serial") return tClass("serial");
		if (n == "outstream" || n == "instream") return tClass(n.c_str());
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
		while (pp.i < params.size()) {
			bool var = pp.eat("*");
			bool isRef = pp.eat("@");
			TypeP t = pp.type();
			bool opt = pp.eat("?");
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
		r->needsNumeric = (r->scope.find("seq[T]") == 0 || r->scope.find("list[T]") == 0) && (r->name == "sum" || r->name == "average" || r->name == "median" || r->name == "stddev" || r->name == "variance" || r->name == "product" || r->name == "cumsum" || r->name == "diff");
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
void strictAddLibRow(const std::string &sig, bool instanceMethod, const std::map<std::string, TypeP> &typeNames) {
	gLibNames = &typeNames;
	// an instance method "@Mod.Class.name(...)" is a row of the scope "Mod.Class" (the opaque class); a function, constructor or static one keeps its "@Mod.Class" scope
	tables().parse(instanceMethod && sig[0] == '@' ? sig.substr(1) : sig);
	gLibNames = nullptr;
}
TypeP strictParseLibType(const std::string &text, const std::map<std::string, TypeP> &typeNames) {
	gLibNames = &typeNames;
	RowParser p(text);
	TypeP t = p.type();
	gLibNames = nullptr;
	return t;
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
