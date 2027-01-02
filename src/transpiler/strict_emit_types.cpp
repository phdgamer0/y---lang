// Kinds and C++ type names of the strict emitter: kindOf, cppT, literal and string helpers, constant folding, shared globals.
// Part of the native backend emitter for `#mode=strict` files (see strict_emit_internal.hpp for the split).
#include "strict_emit_internal.hpp"

namespace ysemit {


[[noreturn]] void unsup(const std::string &what, int line, int col) { throw Unsup{what, line, col}; }

std::map<std::string, K> gEnumKind;

std::set<std::string> gUserClasses;

std::set<std::string> gHashCls;

std::map<std::string, std::vector<std::string>> gClassParents;

bool classRelated(const std::string &a, const std::string &b) { // one descends from the other (or they are the same class)
	std::function<bool(const std::string &, const std::string &, int)> up = [&](const std::string &x, const std::string &y, int d) {
		if (x == y) return true;
		auto it = gClassParents.find(x);
		if (it == gClassParents.end() || d > 50) return false;
		for (auto &p : it->second) if (up(p, y, d + 1)) return true;
		return false;
	};
	return up(a, b, 0) || up(b, a, 0);
}

const SType *classOfType(TypeP t) { // the class a value of type t holds: `C` or `C | None`
	if (!t) return nullptr;
	if (t->k == TK::Class && gUserClasses.count(t->name)) return t;
	if (t->k == TK::Union && t->args.size() == 2) {
		const SType *c = nullptr;
		bool none = false;
		for (auto *a : t->args) {
			if (a->k == TK::None) none = true;
			else if (a->k == TK::Class && gUserClasses.count(a->name)) c = a;
		}
		if (none && c) return c;
	}
	return nullptr;
}

bool libClassType(TypeP t) { return t && t->k == TK::Class && t->name.find('.') != std::string::npos && strictOpaqueClass(t->name); }
bool libObjT(TypeP t) { return libClassType(t) || (t && t->k == TK::Union && std::any_of(t->args.begin(), t->args.end(), libClassType)); }

uint8_t fxK(TypeP t) { return t && t->k == TK::Fixed ? fwFromName(t->name) : (uint8_t)FW_NONE; }

std::string fxCpp(uint8_t k) {
	switch (k) {
	case FW_I8: return "int8_t"; case FW_I16: return "int16_t"; case FW_I32: return "int32_t"; case FW_I64: return "long long";
	case FW_U8: return "uint8_t"; case FW_U16: return "uint16_t"; case FW_U32: return "uint32_t"; case FW_U64: return "unsigned long long";
	case FW_F32: return "float"; case FW_F64: return "double";
	case FW_PTR: return "ys::fx::Ptr";
	default: return "?";
	}
}

bool builtinErrType(const std::string &n) {
	if (gUserClasses.count(n) || n == "Warning") return false;
	for (const ErrorTypeInfo *e = findErrorType(n); e; e = e->parent[0] ? findErrorType(e->parent) : nullptr) {
		if (std::string(e->name) == "Warning") return false;
		if (std::string(e->name) == "Error") return true;
	}
	return false;
}

bool dictCell(TypeP vt) {
	if (vt && vt->k == TK::Dict && vt->args.size() == 2) { // LT-B5: a dict of dicts: the inner dict (int / str keys, scalar values) is a shared cell too
		TK k = vt->args[0]->k, v = vt->args[1]->k;
		if (!(k == TK::Int || k == TK::Str)) return false;
		if (v == TK::List && vt->args[1]->args.size() == 1) { TK e = vt->args[1]->args[0]->k; return e == TK::Int || e == TK::Float || e == TK::Bool || e == TK::Str; } // inner lists: the inner dict holds list cells too
		if (v == TK::Dict) return dictCell(vt->args[1]); // a dict of dicts of dicts: every level is a shared cell
		return v == TK::Int || v == TK::Float || v == TK::Bool || v == TK::Str || (v == TK::Class && classOfType(vt->args[1])); // (objects: the inner dict holds handles)
	}
	if (!vt || vt->k != TK::List || vt->args.size() != 1) return false;
	TK e = vt->args[0]->k;
	if (kindOf(vt) == K::LO) return true; // a list of objects held by a dict (the objects are handles)
	if (e == TK::List && vt->args[0]->args.size() == 1 && kindOf(vt) == K::G && isScalarUnion(vt->args[0]->args[0])) return true; // a list of rows of union values (the rows are shared cells)
	return e == TK::Int || e == TK::Float || e == TK::Bool || e == TK::Str;
}

bool flatListT(TypeP a) { // a list, dict or set member of a union: a shared cell (ys::Cp) of the C++ container (every container kind the backend holds, S2: one rule instead of one per element type)
	if (!a || !(a->k == TK::List || a->k == TK::Dict || a->k == TK::Set)) return false;
	const K k = kindOf(a);
	return k == K::LI || k == K::LF || k == K::LB || k == K::G || k == K::D || k == K::SE || k == K::LO || k == K::LX;
} // LT8B: a list member of a union is a shared cell (ys::Cp) in the variant

bool tupleAlt(TypeP a) { return a && a->k == TK::Tuple && !a->flex && !a->args.empty() && kindOf(a) == K::T; } // LT8E: a tuple member of a union is the std::tuple itself (a tuple is immutable: no cell)

bool isScalarUnion(TypeP t) { // int, float, bool, str, flat lists, tuples and None only, two or more of them (a std::variant, S17)
	if (!t || t->k != TK::Union || t->args.size() < 2) return false;
	for (auto *a : t->args) if (!(a->k == TK::Int || a->k == TK::Float || a->k == TK::Bool || a->k == TK::Str || a->k == TK::None || a->k == TK::BigInt || flatListT(a) || tupleAlt(a))) return false; // 8L: a bigint member is a ys::Num alternative
	return true;
}

bool genAlt(TypeP a) { // a member that has a C++ type of its own and needs no special form in a union (S2: the general variant)
	if (!a) return false;
	switch (a->k) {
	case TK::Fixed: return fxK(a) != FW_NONE && fxK(a) != FW_I64 && fxK(a) != FW_F64 && fxK(a) != FW_PTR; // (int64 and float64 are the C++ types of int and float: two alternatives could not be told apart)
	case TK::Bytes: return true;
	case TK::Func: return kindOf(a) == K::FN;
	case TK::Class: return kindOf(a) == K::HD || libValT(a) || libClassType(a); // (a library object is the VM's own ys::V: one such member at most, isGenUnion)
	default: return false;
	}
}

// every other union of members that have a C++ type: one std::variant of the members' own types (a list, dict or set member a shared cell), no special case per pair
bool isGenUnion(TypeP t) {
	if (!t || t->k != TK::Union || t->args.size() < 2 || isScalarUnion(t) || isClassUnion(t) || (classOfType(t) && std::count_if(t->args.begin(), t->args.end(), [](TypeP a) { return a->k != TK::None; }) == 1)) return false; // (`A | None` is the handle itself, K::O)
	std::vector<TypeP> cs;
	int vm = 0;
	for (auto *a : t->args) {
		if (a->k == TK::Class && (libValT(a) || libClassType(a))) vm++;
		if (a->k == TK::Class && kindOf(a) == K::O && gUserClasses.count(a->name)) { cs.push_back(a); continue; }
		if (!(a->k == TK::Int || a->k == TK::Float || a->k == TK::Bool || a->k == TK::Str || a->k == TK::None || a->k == TK::BigInt || flatListT(a) || tupleAlt(a) || genAlt(a))) return false;
	}
	if (vm > 1) return false;
	{ bool fxi = false, bg = false; for (auto *a : t->args) { if (a->k == TK::BigInt) bg = true; if (a->k == TK::Fixed && fxK(a) != FW_NONE && !fwIsFloat(fxK(a))) fxi = true; } if (fxi && bg) return false; } // a small bigint and a fixed-width member of one union: the VM picks the member by the value, native would not (refused)
	for (size_t i = 0; i < cs.size(); i++) for (size_t j = i + 1; j < cs.size(); j++) if (classRelated(cs[i]->name, cs[j]->name)) return false;
	return true;
}

std::string altCppT(TypeP a) { return tupleAlt(a) ? cppT(a) : flatListT(a) ? "ys::Cp<" + cppT(a) + ">" : a->k == TK::Class && kindOf(a) == K::O ? objCpp(a->name) : a->k == TK::BigInt ? "ys::Num" : a->k == TK::Int ? "long long" : a->k == TK::Float ? "double" : a->k == TK::Bool ? "bool" : a->k == TK::Str ? "std::string" : a->k == TK::None ? "std::monostate" : libValT(a) || libClassType(a) ? "ys::V" : cppT(a); }

bool isClassUnion(TypeP t) { // two or more user classes that are unrelated to each other, and maybe None (a std::variant of handles, S18); LT8K: or one class and scalars (int, float, bool, str)
	if (!t || t->k != TK::Union) return false;
	std::vector<TypeP> cs;
	int scal = 0;
	for (auto *a : t->args) {
		if (a->k == TK::None) continue;
		if (a->k == TK::Int || a->k == TK::Float || a->k == TK::Bool || a->k == TK::Str) { scal++; continue; }
		if (!(a->k == TK::Class && gUserClasses.count(a->name))) return false;
		cs.push_back(a);
	}
	if (cs.empty() || (cs.size() < 2 && !scal)) return false;
	for (size_t i = 0; i < cs.size(); i++) for (size_t j = i + 1; j < cs.size(); j++) if (classRelated(cs[i]->name, cs[j]->name)) return false;
	return true;
}

bool isIntBig(TypeP t) { return t && t->k == TK::Union && t->args.size() == 2 && ((t->args[0]->k == TK::Int && t->args[1]->k == TK::BigInt) || (t->args[0]->k == TK::BigInt && t->args[1]->k == TK::Int)); } // LT8B: `int | bigint` holds what a bigint holds

bool bigT(TypeP t) { return t && (t->k == TK::BigInt || isIntBig(t)); }

bool hasMember(TypeP t, TK k) { if (!t) return false; if (t->k == k) return true; if (t->k == TK::Union) for (auto *a : t->args) if (a->k == k) return true; return false; }

bool isNumUnion(TypeP t) { return t && t->k == TK::Union && t->args.size() == 2 && ((t->args[0]->k == TK::Int && t->args[1]->k == TK::Float) || (t->args[0]->k == TK::Float && t->args[1]->k == TK::Int)); }

TypeP optInner(TypeP t) {
	if (!t || t->k != TK::Union || t->args.size() != 2) return nullptr;
	TypeP x = nullptr;
	bool none = false;
	for (auto *a : t->args) {
		if (a->k == TK::None) none = true;
		else x = a;
	}
	if (!none || !x) return nullptr;
	K k = kindOf(x);
	return (x->k == TK::Int || x->k == TK::Float || x->k == TK::Bool || x->k == TK::Str || k == K::FX || (x->k == TK::Enum && (k == K::I || k == K::S))) ? x : nullptr;
}

bool isWideUnion(TypeP t) {
	if (!t || t->k != TK::Union) return false;
	bool big = false, fx = false;
	for (auto *a : t->args) {
		if (a->k == TK::BigInt) big = true;
		else if (a->k == TK::Fixed && fxK(a) != FW_NONE && !fwIsFloat(fxK(a))) fx = true;
		else if (a->k != TK::None) return false;
	}
	return big && fx;
}

bool fxOrNone(TypeP t) { // a fixed-width kind or a union of fixed-width kinds, None and bigint (also what is left of one after a narrowing): the VM's own value
	if (!t) return false;
	if (!t || t->k != TK::Union) return false;
	bool fx = false;
	for (auto *a : t->args) { if (a->k == TK::Fixed && fxK(a) != FW_NONE) fx = true; else if (!(a->k == TK::None || a->k == TK::BigInt)) return false; }
	return fx;
}

bool isFxUnion(TypeP t) { // two or more fixed-width kinds, maybe None: held as the VM's own value, stores go through its enforceType
	if (!t || t->k != TK::Union) return false;
	int n = 0;
	for (auto *a : t->args) {
		if (a->k == TK::Fixed && fxK(a) != FW_NONE) n++;
		else if (a->k != TK::None) return false;
	}
	return n >= 2;
}

bool keyUnion(TypeP t) { // 8L: a dict key of several scalar kinds (int, float, bool, str, tuples of ints / strings): a std::variant, equal only within one alternative like the VM's keys
	if (!t || t->k != TK::Union || t->args.size() < 2) return false;
	for (auto *a : t->args) if (!(a->k == TK::Int || a->k == TK::Float || a->k == TK::Bool || a->k == TK::Str || (a->k == TK::Tuple && !a->flex && !a->args.empty() && [&] { for (auto *x : a->args) if (!(x->k == TK::Int || x->k == TK::Str)) return false; return true; }()))) return false;
	return true;
}

bool tupKey(TypeP t) { // LT7: a tuple of ints and strings as a dict key / set element (std::tuple: hashed and compared by every element)
	if (!t || t->k != TK::Tuple || t->flex || t->args.empty()) return false;
	for (auto *a : t->args) if (!(a->k == TK::Int || a->k == TK::Str)) return false;
	return true;
}

bool libList(TypeP t) { return t && t->k == TK::List && t->args.size() == 1 && (libClassType(t->args[0]) || libValT(t->args[0])); } // list[file] / list[Path] too (N3); list[KitTest.Buffer]: the VM's own list of library objects, held as a ys::V (reads only)

bool jsonT(TypeP t) { return t && (t->k == TK::Json || (t->k == TK::Dict && t->args.size() == 2 && t->args[0]->k == TK::Str && t->args[1]->k == TK::Dict && jsonT(t->args[1])) || (t->k == TK::List && t->args.size() == 1 && t->args[0]->k == TK::Json) || (t->k == TK::Dict && t->args.size() == 2 && t->args[0]->k == TK::Str && t->args[1]->k == TK::Json)); }

bool gUsesConc = false;
bool gUsesThreads = false; // `Thread.start` appears: the runtime may give such a thread an OS thread of its own (docs/concurrency-workers.md, "OS threads")

bool libValT(TypeP t) { return t && t->k == TK::Class && (t->name == "file" || t->name == "path" || t->name == "permission"); } // N3: the VM's own FileStream objects

bool fileUnionT(TypeP t) { // N3: `file | None`, `file | str`, `Path | None`, `file | bool` ...: a library result held as the VM's own value
	if (!t || t->k != TK::Union || t->args.size() < 2) return false;
	bool anyLib = false;
	for (auto *a : t->args) { if (libValT(a) || libClassType(a)) anyLib = true; else if (!(a->k == TK::Str || a->k == TK::None || a->k == TK::Bool || a->k == TK::Int || a->k == TK::Float)) return false; }
	return anyLib;
}

K kindOf(TypeP t) {
	if (!t) return K::X;
	if (isWideUnion(t) || isFxUnion(t) || libList(t) || jsonT(t)) return K::RG;
	if (isIntBig(t)) return K::I;
	if (isStackArray(t) && isStackArray(t->args[0])) return K::M; // a matrix (D191)
	switch (t->k) {
	case TK::Int: return K::I;
	case TK::BigInt: return K::I; // an expression of type bigint is an int that may hold a BigInt; its PLACES (variables, parameters, results) are held as ys::I / ys::IOwn (bigT)
	case TK::Float: return K::F;
	case TK::Fixed: return fxK(t) != FW_NONE ? K::FX : K::X;
	case TK::Bool: return K::B;
	case TK::Str: return K::S;
	case TK::None: return K::N;
	case TK::Class: if (tkName(t->name) || t->name == "channel" || t->name == "mutex" || t->name == "rwlock" || t->name == "atomic" || t->name == "selecth") return concHandleOk(t) ? K::HD : K::X;
		return t->name == "file" || t->name == "path" || t->name == "permission" || t->name == "serial" || t->name == "outstream" || t->name == "instream" || libClassType(t) ? K::RG : t->name == "object" || classOfType(t) ? K::O : builtinErrType(t->name) ? K::ER : K::X; // LT1: a built-in error held as a value (ys::Error) // S22: a FileStream handle is the VM's own FileObject held as a ys::V, like a range value
	case TK::Union: if (fileUnionT(t)) return K::RG; // 8L: `file | str` (a library fallback result): the VM's own value, held as a ys::V
		return classOfType(t) ? K::O : optInner(t) ? K::P : isNumUnion(t) ? K::NM : (isScalarUnion(t) || isClassUnion(t) || isGenUnion(t)) ? K::U : K::X;
	case TK::Slice: return K::RG; // `x[a:b:c]` handed to `__at__(s: slice)`: the VM's own slice object
	case TK::Pair: return K::RG; // `pair(keys, values)`: the VM's own opaque object, held as a ys::V
	case TK::Any: return t->name == "sized" ? K::RG : K::X; // `let f = length`: the parameter is any sized value, held as the VM's own value
	case TK::Enum: { auto it = gEnumKind.find(t->name); return it == gEnumKind.end() ? K::X : it->second; }
	case TK::Func: {
		if (!t->ret || bigT(t->ret)) return K::X;
		for (auto *a : t->args) if (bigT(a)) return K::X;
		K r = kindOf(t->ret);
		if (r == K::X || r == K::NL || r == K::VC || r == K::TL) return K::X;
		for (auto *a : t->args) { K ak = kindOf(a); if (ak == K::X || ak == K::N || ak == K::NL || ak == K::ER || ak == K::VC || ak == K::TL) return K::X; }
		return K::FN;
	}
	case TK::Vector: return t->args.size() == 1 && (t->args[0]->k == TK::Int || t->args[0]->k == TK::Float) ? K::VC : K::X;
	case TK::ClassObj: return t->name.empty() || gUserClasses.count(t->name) ? K::CL : K::X; /* 8D: a bare `class` too */ // LT8A: `class[T]` / a class name as a value (ys::Cls, a pointer to the class's ys::ClassId)
	case TK::Bytes: return K::RG; // the VM's own BytesObject held as a ys::V; every operation on it goes through the VM, and nothing that changes one is emitted (docs/bytes-type.md)
	case TK::Range: return K::RG; // S21: a range value is the VM's own RangeObject, held as a ys::V; every operation on it goes through the VM
	case TK::Set:
		if (t->args.size() == 1 && t->args[0]->k == TK::Class && gHashCls.count(t->args[0]->name)) return K::SE; // 8J: a set of objects (ys::OKey)
		if (t->args.size() == 1 && t->args[0]->k == TK::List && t->args[0]->args.size() == 1 && (t->args[0]->args[0]->k == TK::Int || t->args[0]->args[0]->k == TK::Float || t->args[0]->args[0]->k == TK::Bool)) return K::SE; // a set of lists of scalars: elements are copies, hashed by content
		if (t->args.size() == 1 && t->args[0]->k == TK::None) return K::RG; // N6: `set()` / `{,}` typed set[None]: the VM's own (empty) set held as a ys::V, like list[None]
		return t->args.size() == 1 && (t->args[0]->k == TK::Int || t->args[0]->k == TK::Str || tupKey(t->args[0]) || keyUnion(t->args[0])) ? K::SE : K::X; // N6: keyUnion: a set of several scalar kinds (a std::variant, hashed like a dict key)
	case TK::Tuple: {
		if (!t->flex && !t->args.empty()) { // 8J: scalars and objects, at least one object (ys::OT: its members die front to back)
			bool objs = false, ok = true;
			for (auto *a : t->args) {
				if (a->k == TK::Class && a->name != "object" && classOfType(a)) objs = true;
				else if (!(a->k == TK::Int || a->k == TK::Float || a->k == TK::Bool || a->k == TK::Str)) ok = false;
			}
			if (objs && ok) return K::TO;
		}
		if (!t->flex && !t->args.empty()) { // LT3: scalars and lists of scalars, at least one list
			bool lists = false, ok = true;
			for (auto *a : t->args) {
				if (a->k == TK::List && a->args.size() == 1 && (a->args[0]->k == TK::Int || a->args[0]->k == TK::Float || a->args[0]->k == TK::Bool || a->args[0]->k == TK::Str)) lists = true;
				else if (a->k == TK::Dict && a->args.size() == 2 && (a->args[0]->k == TK::Int || a->args[0]->k == TK::Str) && (a->args[1]->k == TK::Int || a->args[1]->k == TK::Float || a->args[1]->k == TK::Bool || a->args[1]->k == TK::Str)) lists = true; // 8L: a dict of scalars (a fresh one) next to a list
				else if (!(a->k == TK::Int || a->k == TK::Float || a->k == TK::Bool || a->k == TK::Str)) ok = false;
			}
			if (lists && ok) return !gMsgTuples.empty() && gMsgTuples.count(t->str()) ? K::TO : K::TL;
		}
		if (t->flex) return t->args.size() == 1 && (t->args[0]->k == TK::Int || t->args[0]->k == TK::Float || t->args[0]->k == TK::Bool || t->args[0]->k == TK::Str || (t->args[0]->k == TK::Tuple && (kindOf(t->args[0]) == K::RG || kindOf(t->args[0]) == K::T))) ? K::RG : K::X; // a tuple of any length of scalars: the VM's own tuple held as a ys::V (like a range). // (LT2: the empty tuple `()` is std::tuple<>) a flex tuple is the value of a variadic parameter: only its parameter uses it (variadicList)
		for (auto *a : t->args)
			if (!(a->k == TK::Int || a->k == TK::Float || a->k == TK::Bool || a->k == TK::Str || kindOf(a) == K::FX || (a->k == TK::Enum && (kindOf(a) == K::I || kindOf(a) == K::S)) || (a->k == TK::Tuple && kindOf(a) == K::T) || (a->k == TK::Union && kindOf(a) == K::U))) return K::X;
		return K::T;
	}
	case TK::Dict:
		if (t->args.size() == 2 && t->args[0]->k == TK::None && t->args[1]->k == TK::None) return K::RG; // N6: `dict()` typed dict[None, None]: the VM's own empty dict held as a ys::V
		{
			auto enumKI = [&](TypeP a) { return a->k == TK::Enum && (kindOf(a) == K::I || kindOf(a) == K::S); }; // an enum member is its int / str at run time
			if (t->args.size() == 2 && (t->args[0]->k == TK::Int || t->args[0]->k == TK::Str || (isOrdered(t) && t->args[0]->k == TK::Float) || enumKI(t->args[0]) || tupKey(t->args[0]) || (t->args[0]->k == TK::Class && gHashCls.count(t->args[0]->name)) || keyUnion(t->args[0])) &&
				(t->args[1]->k == TK::Int || t->args[1]->k == TK::BigInt || t->args[1]->k == TK::Float || t->args[1]->k == TK::Bool || t->args[1]->k == TK::Str || enumKI(t->args[1]) || dictCell(t->args[1]) || (t->args[1]->k == TK::Func && kindOf(t->args[1]) == K::FN) || isNumUnion(t->args[1]) || isScalarUnion(t->args[1]) || (t->args[1]->k == TK::Union && (isClassUnion(t->args[1]) || isGenUnion(t->args[1])) && kindOf(t->args[1]) == K::U) || (t->args[1]->k == TK::Class && (classOfType(t->args[1]) || kindOf(t->args[1]) == K::HD || libClassType(t->args[1]))) || (t->args[1]->k == TK::Union && kindOf(t->args[1]) == K::O) || (t->args[1]->k == TK::ClassObj && kindOf(t->args[1]) == K::CL) || (t->args[1]->k == TK::Tuple && kindOf(t->args[1]) == K::T))) return K::D; // (a dict of objects: the values are handles)
		}
		return K::X;
	case TK::List:
		if (t->args.size() == 1) {
			if (t->args[0]->k == TK::None) return K::RG; // 8L: a list of None (a map whose function returns nothing): the VM's own list, held as a ys::V
			if (t->args[0]->k == TK::Fixed) { uint8_t fk = fxK(t->args[0]); return fk == FW_NONE ? K::X : K::LX; } // (int64 / float64 elements are ys::fx::I64 / F64: a vector<long long> / vector<double> is the plain int / float list type)
			if (classOfType(t->args[0])) return K::LO;
			if (t->args[0]->k == TK::Class && kindOf(t->args[0]) == K::HD) return K::G;
			if (t->args[0]->k == TK::Class && builtinErrType(t->args[0]->name) && !classOfType(t->args[0])) return K::G; // list[Error]: cells of ys::Error (`e.errors` of an AggregateError) // a list of tasks / channels: shared cells of handles
			if (t->args[0]->k == TK::Enum) { K e = kindOf(t->args[0]); return e == K::I ? K::LI : e == K::S ? K::G : K::X; }
			if (t->args[0]->k == TK::Int) return K::LI;
			if (t->args[0]->k == TK::Float) return K::LF;
			if (t->args[0]->k == TK::Bool) return K::LB;
			if (t->args[0]->k == TK::Str) return K::G;
			if (t->args[0]->k == TK::ClassObj && kindOf(t->args[0]) == K::CL) return K::G; // 8D: a class value in a list: an immutable cell of a ys::Cls
			if (t->args[0]->k == TK::Func && kindOf(t->args[0]) == K::FN) return K::G; // a closure in a list: the element is a shared cell holding the std::function
			if (isClassUnion(t->args[0]) || isGenUnion(t->args[0])) return K::G; // LT8K: a list of a union of objects: shared cells of a variant of handles
			if (isNumUnion(t->args[0]) || isScalarUnion(t->args[0]) || bigT(t->args[0])) return K::G; // an `int | float` is immutable: a cell of one is never observed as shared
			if (t->args[0]->k == TK::Tuple && kindOf(t->args[0]) == K::TO) return K::G; // a tuple of objects (and scalars): the cell holds the immutable ys::OT of handles
			if (t->args[0]->k == TK::Tuple && kindOf(t->args[0]) == K::T) return K::G; // a tuple is immutable: a cell of one is never observed as shared
			if ((t->args[0]->k == TK::Dict || t->args[0]->k == TK::Set) && kindOf(t->args[0]) == (t->args[0]->k == TK::Dict ? K::D : K::SE) && flatCellElem(t->args[0])) return K::G; // a list of flat dicts / sets: shared cells (ys::Cp) like a list of lists
			if (t->args[0]->k == TK::List) {
				K e = kindOf(t->args[0]);
				if (e == K::LI || e == K::LF || e == K::LB || e == K::LX || e == K::G || e == K::LO) return K::G;
			}
		}
		return K::X;
	default: return K::X;
	}
}

bool flatCellElem(TypeP a) { // dict[int | str, int | float | bool | str] and set[int | str]: no object, no inner cell
	auto sc = [](TypeP x) { return x->k == TK::Int || x->k == TK::Float || x->k == TK::Bool || x->k == TK::Str; };
	if (a->k == TK::Dict) return a->args.size() == 2 && (a->args[0]->k == TK::Int || a->args[0]->k == TK::Str) && (sc(a->args[1]) || isScalarUnion(a->args[1]) || isNumUnion(a->args[1]));
	return a->k == TK::Set && a->args.size() == 1 && (a->args[0]->k == TK::Int || a->args[0]->k == TK::Str);
}

bool isList(K k) { return k == K::LI || k == K::LF || k == K::LB; } // flat lists of scalars

bool isCellKind(K k) { return k == K::S || k == K::LX || k == K::LI || k == K::LF || k == K::LB || k == K::G; } // objects the VM shares when they are put in a list

bool holdsObj(const TypeP &t) {
	if (!t) return false;
	if (t->k == TK::Class) return true;
	for (auto &a : t->args) if (holdsObj(a)) return true;
	return false;
}

bool objKey(TypeP t) { return t && t->k == TK::Class && gHashCls.count(t->name); }

std::string cppKey(TypeP t) { return objKey(t) ? "ys::OKey<" + CN(t->name) + ">" : cppT(t); } // 8J: the element of a set / key of a dict

bool objKeyed(TypeP t) { return t && ((t->k == TK::Set && t->args.size() == 1 && objKey(t->args[0])) || (t->k == TK::Dict && t->args.size() == 2 && objKey(t->args[0]))); }

// A tuple with an element that is neither a scalar nor (alone) an object: no variable holds one in C++ (a tuple of flat lists is the VM's own, K::TL), but a function can hand one back when its containers are fresh
bool tupRes(TypeP t) {
	if (!t || t->k != TK::Tuple || t->flex || t->args.empty() || !(kindOf(t) == K::X || kindOf(t) == K::TL)) return false;
	for (TypeP a : t->args) {
		if (bigT(a) || objKeyed(a)) return false;
		switch (kindOf(a)) {
		case K::I: case K::F: case K::B: case K::S: case K::FX: case K::LI: case K::LF: case K::LB: case K::LX: case K::G: case K::LO: case K::D: case K::SE: case K::O: case K::T: break;
		default: return false;
		}
	}
	return true;
}

std::string tupResCpp(TypeP t) {
	std::string r;
	for (TypeP a : t->args) r += (r.empty() ? "std::tuple<" : ", ") + cppT(a);
	return r + ">";
}

std::string objCpp(const std::string &cls) { return (gValCls.count(cls) ? "ys::held<" : "ys::op<") + CN(cls) + ">"; } // an object: in place, or a counted handle

std::string cppT(TypeP t) {
	if (isStackArray(t) || isSpan(t) || isBitset(t) || isOrdered(t)) return nativeCpp(t); // D187
	switch (kindOf(t)) {
	case K::P: return "std::optional<" + cppT(optInner(t)) + ">";
	case K::D: return "ys::Dict<" + cppKey(t->args[0]) + ", " + (dictCell(t->args[1]) ? "ys::Cp<" + cppT(t->args[1]) + ">" : cppT(t->args[1])) + ">";
	case K::SE: return "ys::Set<" + cppKey(t->args[0]) + ">";
	case K::TO: {
		std::string r = "ys::OT<";
		for (size_t i = 0; i < t->args.size(); i++) r += (i ? ", " : "") + cppT(t->args[i]);
		return r + ">";
	}
	case K::T: {
		std::string r = "std::tuple<";
		for (size_t i = 0; i < t->args.size(); i++) r += (i ? ", " : "") + cppT(t->args[i]);
		return r + ">";
	}
	case K::FX: return fxCpp(fxK(t));
	case K::HD: return concCppT(t);
	case K::LX: return "std::vector<ys::fx::Elem<" + fxCpp(fxK(t->args[0])) + ">>";
	case K::NM: return "ys::Num";
	case K::ER: return "ys::Error";
	case K::CL: return "ys::Cls";
	case K::RG: return t && t->k == TK::Bytes ? "ys::Bytes" : "ys::V";
	case K::VC: return "ys::Vec";
	case K::TL: return "ys::V";
	case K::U: { // one std::variant per union: the alternatives in the checker's fixed order (int | str and str | int are one type), None = std::monostate
		std::string r = "std::variant<";
		for (size_t i = 0; i < t->args.size(); i++) {
			r += (i ? ", " : "") + altCppT(t->args[i]);
		}
		return r + ">";
	}
	case K::FN: {
		std::string r = "ys::Fn<" + (kindOf(t->ret) == K::N ? std::string("void") : cppT(t->ret)) + "(";
		for (size_t i = 0; i < t->args.size(); i++) {
			K ak = kindOf(t->args[i]);
			r += (i ? ", " : "") + (ak == K::I || ak == K::F || ak == K::B ? cppT(t->args[i]) : "const " + cppT(t->args[i]) + " &");
		}
		return r + ")>";
	}
	case K::O: return t && t->k == TK::Class && t->name == "object" ? "ys::op<ys::Obj>" : objCpp(classOfType(t)->name); // `object()`: any instance, held as the common base handle
	case K::LO: return "ys::Lst<" + objCpp(classOfType(t->args[0])->name) + ">";
	case K::I: return bigT(t) ? "ys::Num" : "long long"; // a bigint element of a list is held as ys::Num (an I with a copy, never a float)
	case K::F: return "double";
	case K::B: return "bool";
	case K::S: return "std::string";
	case K::LI: return "std::vector<long long>";
	case K::LF: return "std::vector<double>";
	case K::LB: return "std::vector<ys::B8>";
	case K::G: return (holdsObj(t->args[0]) ? "ys::Lst<ys::Cp<" : "std::vector<ys::Cp<") + cppT(t->args[0]) + ">>";
	default: return "?";
	}
}

bool tkName(const std::string &n) { return n == "task" || n == "thread"; } // `Thread[R]` is a task handle too

bool gDetachedSpawn = false;

bool gSpawnTicks = false;

// N2 (D197): two gates. `mt-unsafe` (one worker, exact VM behaviour): `exit()` while other workers hold objects with destructors cannot run theirs, the VM runs all.
// `mt-bridge` (several workers where the runtime has the bridge lock and per-thread VM state, i.e. not MSVC): the program reaches the VM (V, Vec, Bytes, Num, bigints, library calls).
static bool usesAny(const std::string &cpp, const std::set<std::string> &bad, bool prefixes) {
	for (size_t i = cpp.find("ys::"); i != std::string::npos; i = cpp.find("ys::", i + 4)) {
		size_t j = i + 4;
		while (j < cpp.size() && (std::isalnum((unsigned char)cpp[j]) || cpp[j] == '_')) j++;
		std::string id = cpp.substr(i + 4, j - i - 4);
		if (bad.count(id) || (prefixes && (id.rfind("slow_", 0) == 0 || id.rfind("big_", 0) == 0))) return true;
	}
	return false;
}

bool mtUnsafeCode(const std::string &cpp) {
	static const std::set<std::string> bad = {"exit_program", "sys_exit"}; // Dict / Set / Memo / ErrObj hold no VM state, DReg / CReg / gc_* / run_exit_destructors are per worker registries
	return usesAny(cpp, bad, false);
}

bool mtBridgeCode(const std::string &cpp) {
	static const std::set<std::string> bad = {"V", "Un", "Num", "Vec", "Bytes", "IOwn", "I", "Big", "input"};
	return usesAny(cpp, bad, true);
}

// A program that calls C (`ffi_rt`) keeps its tasks on one worker, as before: a C library is not known to be thread safe, and the pool of workers would call it from several threads at once. Its
// `Thread.start` threads are OS threads of their own all the same (a thread is where a library handle is pinned, docs/ffi.md).
bool usesFfi(const std::string &cpp) { return cpp.find("ys::ffi_rt::") != std::string::npos; }

std::string gTaskFlags;
bool gXferVm = false;

bool (*gXferOk)(TypeP) = nullptr;

std::string concElem(TypeP t, bool allowNone) {
	if (!t) return "";
	if (t->k == TK::None) return allowNone ? "ys::tk::Unit" : "";
	if (t->k == TK::Invalid) return allowNone ? "ys::tk::Unit" : ""; // `Task[<error>]`: a task whose body only throws (it never returns a value)
	if (bigT(t)) return "";
	if (!allowNone && t->k == TK::Class && tkName(t->name) && (t->args.empty() || t->args[0]->k == TK::Any)) return "ys::tk::TaskH"; // a channel of bare task handles (shared)
	switch (kindOf(t)) {
	case K::I: case K::F: case K::B: case K::S: case K::LI: case K::LF: case K::LB: case K::FX: return cppT(t);
	case K::O: case K::LO: case K::G: case K::TO: case K::D: case K::P: case K::T: case K::SE: case K::M: case K::NM: case K::U: case K::RG: case K::VC: case K::TL: return gXferOk && gXferOk(t) ? cppT(t) : std::string(); // N7 / N10
	default: return "";
	}
}

bool concHeldKind(K k) { return k == K::I || k == K::F || k == K::B || k == K::S || k == K::LI || k == K::LF || k == K::LB || k == K::FX || k == K::HD; }

bool concCopiedKind(K k) { return concHeldKind(k) || k == K::G; } // what a task gets as its own copy (a list of lists / strings is deep-copied)

bool concHandleOk(TypeP t) {
	if (!kNativeTasks) return false;
	if (t->name == "selecth") return true;
	if (tkName(t->name) && (t->args.empty() || t->args[0]->k == TK::Any)) return true; // a bare `Task`: ys::tk::TaskH
	if (t->args.size() != 1) return false;
	TypeP a = t->args[0];
	if (tkName(t->name)) return !concElem(a, true).empty();
	if (t->name == "atomic") return a->k == TK::Bool || (a->k == TK::Int && !bigT(a)) || (a->k == TK::Fixed && kindOf(a) == K::FX && cppT(a) != "float" && cppT(a) != "double");
	return !concElem(a, false).empty();
}

std::string concCppT(TypeP t) {
	gUsesConc = true;
	if (t->name == "selecth") return "ys::tk::Select";
	if (tkName(t->name) && (t->args.empty() || t->args[0]->k == TK::Any)) return "ys::tk::TaskH";
	std::string e = concElem(t->args[0], tkName(t->name));
	const char *n = tkName(t->name) ? "Task" : t->name == "channel" ? "Channel" : t->name == "mutex" ? "Mutex" : t->name == "rwlock" ? "RwLock" : "Atomic";
	return std::string("ys::tk::") + n + "<" + (t->name == "atomic" ? cppT(t->args[0]) : e) + ">";
}

const char *cppOf(K k) {
	switch (k) {
	case K::I: return "long long";
	case K::F: return "double";
	case K::B: return "bool";
	case K::S: return "std::string";
	case K::N: return "void";
	case K::LI: return "std::vector<long long>";
	case K::LF: return "std::vector<double>";
	case K::LB: return "std::vector<ys::B8>";
	case K::FX: case K::LX: unsup("internal: a fixed-width kind reached a code path that has no C++ type for it", 0, 0); // (the type needs the static type: cppT)
	default: return "?";
	}
}

K elemOf(K k) { return k == K::LI ? K::I : k == K::LF ? K::F : K::B; }

const char *elemCpp(K k) { return k == K::LI ? "long long" : k == K::LF ? "double" : "ys::B8"; }

std::map<std::string, std::string> gMonoDisplay;

std::string dn(const std::string &s) {
	auto it = gMonoDisplay.find(s);
	if (it != gMonoDisplay.end()) return it->second;
	size_t dot = s.find('.');
	if (dot != std::string::npos) {
		auto j = gMonoDisplay.find(s.substr(0, dot));
		if (j != gMonoDisplay.end()) return j->second + s.substr(dot);
	}
	return s;
}

std::string quote(const std::string &s) {
	std::string r = "\"";
	char buf[8];
	size_t start = 0;
	for (unsigned char c : s) {
		if (r.size() - start > 16000) { r += "\" \""; start = r.size(); } // before MSVC 14.51 one string of more than 16,380 bytes is an error (C2026)
		if (c == '"' || c == '\\') { r += '\\'; r += (char)c; }
		else if (c == '\n') r += "\\n";
		else if (c == '\r') r += "\\r";
		else if (c == '\t') r += "\\t";
		else if (c < 32 || c >= 127 || c == '?') { snprintf(buf, sizeof buf, "\\%03o", c); r += buf; }
		else r += (char)c;
	}
	return r + "\"";
}

std::string strLit(const std::string &s) { return "std::string(" + quote(s) + ", " + std::to_string(s.size()) + ")"; }

bool asStrLit(const std::string &c, std::string &q, size_t &n) {
	static const char pre[] = "std::string(\"";
	if (c.compare(0, sizeof pre - 1, pre) != 0) return false;
	size_t i = sizeof pre - 1;
	while (i < c.size() && c[i] != '"') i += c[i] == '\\' ? 2 : 1;
	if (i >= c.size()) return false;
	q = c.substr(sizeof pre - 2, i + 1 - (sizeof pre - 2));
	std::string rest = c.substr(i + 1);
	if (rest.size() < 4 || rest.compare(0, 2, ", ") != 0 || rest.back() != ')') return false;
	std::string d = rest.substr(2, rest.size() - 3);
	if (d.empty() || d.find_first_not_of("0123456789") != std::string::npos) return false;
	n = std::stoul(d);
	return true;
}

bool foldConst(Expr *e, Value &out) {
	try {
		switch (e->type) {
		case ExprType::NUMBER: {
			auto *n = static_cast<NumberExpr *>(e);
			if (n->isFloat) { out = Value::Float(n->val); return true; }
			std::string raw;
			for (char ch : n->raw) if (ch != '_') raw += ch;
			if (raw.empty()) { out = Value::Int((long long)n->val); return true; }
			errno = 0;
			char *end = nullptr;
			long long v = strtoll(raw.c_str(), &end, 0);
			if (errno != 0 || (end && *end)) return false;
			out = Value::Int(v);
			return true;
		}
		case ExprType::BINARY: {
			auto *b = static_cast<BinExpr *>(e);
			if (!b->left) return false;
			switch (b->op) {
			case TokenType::PLUS: case TokenType::MINUS: case TokenType::STAR: case TokenType::SLASH: case TokenType::FLOOR_DIV: case TokenType::MOD:
			case TokenType::POW: break;
			default: return false;
			}
			Value l, r;
			if (!foldConst(b->left, l) || !foldConst(b->right, r)) return false;
			if (b->unary && b->op == TokenType::MINUS && r.type == ValueType::FLOAT) { out = Value::Float(-r.fVal); return true; } // IEEE negation: -0.0 stays -0.0
			out = EvaluateConstBinary(b->op, l, r);
			return true;
		}
		default: return false;
		}
	} catch (...) {
		return false;
	}
}

std::string intLit(long long v) {
	if (v == INT64_MIN) return "(-9223372036854775807LL - 1)";
	return v < 0 ? "(" + std::to_string(v) + "LL)" : std::to_string(v) + "LL";
}

} // namespace ysemit
