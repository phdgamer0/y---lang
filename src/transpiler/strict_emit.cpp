// Native backend for `#mode=strict` files: unboxed C++ from the static types of stage S2.
// Design and evidence: docs/strict-mode-log-s3.md. A file is emitted natively only when every construct is inside the subset;
// the first construct outside it is reported and the caller uses the old backend for the whole file.
#include "ylang/task_platform.hpp" // YS_NATIVE_TASKS
#include "ylang/strict_emit.hpp"
#include "ylang/strict_types.hpp"
#include "ylang/type_test.hpp"
#include "ylang/strict_sigs.hpp" // strictEnumUnder
#include "ylang/strict_types.hpp" // strictModuleSource
#include "strict_range.hpp" // value ranges: which checks a function can drop
#include "ylang/ffi.hpp" // extern functions: the declaration key
#include "ylang/errors.hpp" // findErrorType: the built-in error hierarchy
#include "ylang/objects.hpp" // Value and EvaluateConstBinary: literal-only operations are folded by the VM compiler, which rounds signed zeros differently from run-time arithmetic
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <unordered_map>
#include <set>
#include <sstream>
#include <unordered_map>

int gIntOverflow = 0;
bool gFxRelease = false; // `--release`: fixed-width arithmetic wraps (YS_FX_RELEASE in the generated file)
namespace {

struct Unsup {
	std::string what;
	int line, col;
};
[[noreturn]] void unsup(const std::string &what, int line, int col) { throw Unsup{what, line, col}; }

enum class K { TO, CL, I, F, B, S, N, LI, LF, LB, G, X, O, LO, NL, P, ER, D, T, SE, FN, NM, U, RG, VC, TL, FX, LX, HD }; // HD: a native task handle (Task[R], Channel[T], Mutex[T], Atomic[T]: ys::tk::*, include/ylang/strict_task.hpp) // LX: a list of fixed-width numbers (a std::vector of the C++ type, int64 / float64 excluded); FX: a fixed-width number (int8 .. uint64, float32, float64) held as the C++ type of the same width (docs/strict-mode-log-fixed.md); // TL: a tuple that holds lists (LT3: the VM's tuple in a ys::V); VC: a vector (LT3: the VM's own VectorObject held in a ys::Vec, every operation through the VM); // U: a union of scalars with no cheaper kind (ys::Un, the VM's value); // NM: `int | float` (ys::Num); FN: a function value (ys::Fn: captureless, a lambda sees only its parameters and the globals); // SE: a set[int | str] (ys::Set, the VM's hash); T: a tuple of int, float, bool, str or tuples (a std::tuple); D: a dict[K, V] (K int or str, V int, float, bool or str) held as ys::Dict, the VM's hash and order; ER: a caught error held as a ys::Error (printing and `.message`/`.code`/`.line`/`.col` only); P: `T | None` for an int, float, bool, str or enum T (a std::optional of the scalar); G: a list whose elements are cells (strings or lists); O: a class instance (or None: the null handle); LO: a list of them; NL: the literal None

std::map<std::string, K> gEnumKind; // enum class -> the kind its members have at run time (int or str)
std::set<std::string> gUserClasses; // classes the emitter compiles (filled before any type is looked at)
std::set<std::string> gHashCls; // 8J: classes usable as a set element / dict key (no base, scalar fields, no dunder that changes equality, copy or death): the VM hashes and compares them by their fields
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

// a class of a library with a signature file (src/strict_libs.cpp): the VM's own instance, held as a ys::V and used through the VM (docs/libraries.md)
static bool libClassType(TypeP t) { return t && t->k == TK::Class && t->name.find('.') != std::string::npos && strictOpaqueClass(t->name); }
K kindOf(TypeP t);
static bool tkName(const std::string &n);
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
// a built-in (non-Warning) error type by name: the type of a parameter, a field or a variable that holds such an error (the VM's error object, a ys::Error)
bool builtinErrType(const std::string &n) {
	if (gUserClasses.count(n) || n == "Warning") return false;
	for (const ErrorTypeInfo *e = findErrorType(n); e; e = e->parent[0] ? findErrorType(e->parent) : nullptr) {
		if (std::string(e->name) == "Warning") return false;
		if (std::string(e->name) == "Error") return true;
	}
	return false;
}
// a dict value that is a list of ints, floats, bools or strings is held as a shared cell (std::shared_ptr to the vector): `d[k].append(x)` changes the list the dict holds,
// `let l: list[int] = d[k]` and a list argument copy it, a list literal or a store into a dict keeps the very list (probed: docs/strict-mode-log-s11.md)
bool dictCell(TypeP vt) {
	if (vt && vt->k == TK::Dict && vt->args.size() == 2) { // LT-B5: a dict of dicts: the inner dict (int / str keys, scalar values) is a shared cell too
		TK k = vt->args[0]->k, v = vt->args[1]->k;
		if (!(k == TK::Int || k == TK::Str)) return false;
		if (v == TK::List && vt->args[1]->args.size() == 1) { TK e = vt->args[1]->args[0]->k; return e == TK::Int || e == TK::Float || e == TK::Bool || e == TK::Str; } // inner lists: the inner dict holds list cells too
		return v == TK::Int || v == TK::Float || v == TK::Bool || v == TK::Str;
	}
	if (!vt || vt->k != TK::List || vt->args.size() != 1) return false;
	TK e = vt->args[0]->k;
	return e == TK::Int || e == TK::Float || e == TK::Bool || e == TK::Str;
}
bool flatListT(TypeP a) { // (8M: also a dict[str, scalar] member)
	if (a && a->k == TK::Dict && a->args.size() == 2 && a->args[0]->k == TK::Str) return a->args[1]->k == TK::Int || a->args[1]->k == TK::Float || a->args[1]->k == TK::Bool || a->args[1]->k == TK::Str;
	return a && a->k == TK::List && a->args.size() == 1 && (a->args[0]->k == TK::Int || a->args[0]->k == TK::Float || a->args[0]->k == TK::Bool);
} // LT8B: a list member of a union is a shared cell (ys::Cp) in the variant
bool tupleAlt(TypeP a) { return a && a->k == TK::Tuple && !a->flex && !a->args.empty() && kindOf(a) == K::T; } // LT8E: a tuple member of a union is the std::tuple itself (a tuple is immutable: no cell)
bool isScalarUnion(TypeP t) { // int, float, bool, str, flat lists, tuples and None only, two or more of them (a std::variant, S17)
	if (!t || t->k != TK::Union || t->args.size() < 2) return false;
	for (auto *a : t->args) if (!(a->k == TK::Int || a->k == TK::Float || a->k == TK::Bool || a->k == TK::Str || a->k == TK::None || a->k == TK::BigInt || flatListT(a) || tupleAlt(a))) return false; // 8L: a bigint member is a ys::Num alternative
	return true;
}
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
// the scalar type T of `T | None` (int, float, bool, str, enum), else null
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
// `uint8 | bigint`, `int16 | uint32 | bigint`: a fixed-width integer that widens to the next kind and finally to a bigint at run time (docs/strict-mode-log-fixed.md); held as the VM's own value in a ys::V, every operator goes through ys::binop
bool isWideUnion(TypeP t) {
	if (!t || t->k != TK::Union) return false;
	bool big = false, fx = false;
	for (auto *a : t->args) {
		if (a->k == TK::BigInt) big = true;
		else if (a->k == TK::Fixed && fxK(a) != FW_NONE && !fwIsFloat(fxK(a))) fx = true;
		else return false;
	}
	return big && fx;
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
static bool libList(TypeP t) { return t && t->k == TK::List && t->args.size() == 1 && libClassType(t->args[0]); } // list[KitTest.Buffer]: the VM's own list of library objects, held as a ys::V (reads only)
// `json`, `list[json]`, `dict[str, json]` (docs/json-type.md): the VM's own value held as a ys::V; narrowing (`is dict as d`) and reads go through the VM
static bool jsonT(TypeP t) { return t && (t->k == TK::Json || (t->k == TK::Dict && t->args.size() == 2 && t->args[0]->k == TK::Str && t->args[1]->k == TK::Dict && jsonT(t->args[1])) || (t->k == TK::List && t->args.size() == 1 && t->args[0]->k == TK::Json) || (t->k == TK::Dict && t->args.size() == 2 && t->args[0]->k == TK::Str && t->args[1]->k == TK::Json)); }
bool gUsesConc = false; // the program uses native tasks: it includes ylang/strict_task.hpp and runs in the task scheduler
bool concHandleOk(TypeP t);
K kindOf(TypeP t) {
	if (!t) return K::X;
	if (isWideUnion(t) || isFxUnion(t) || libList(t) || jsonT(t)) return K::RG;
	if (isIntBig(t)) return K::I;
	switch (t->k) {
	case TK::Int: return K::I;
	case TK::BigInt: return K::I; // an expression of type bigint is an int that may hold a BigInt; its PLACES (variables, parameters, results) are held as ys::I / ys::IOwn (bigT)
	case TK::Float: return K::F;
	case TK::Fixed: return fxK(t) != FW_NONE ? K::FX : K::X;
	case TK::Bool: return K::B;
	case TK::Str: return K::S;
	case TK::None: return K::N;
	case TK::Class: if (tkName(t->name) || t->name == "channel" || t->name == "mutex" || t->name == "rwlock" || t->name == "atomic" || t->name == "selecth") return concHandleOk(t) ? K::HD : K::X;
		return t->name == "file" || t->name == "serial" || t->name == "outstream" || t->name == "instream" || libClassType(t) ? K::RG : t->name == "object" || classOfType(t) ? K::O : builtinErrType(t->name) ? K::ER : K::X; // LT1: a built-in error held as a value (ys::Error) // S22: a FileStream handle is the VM's own FileObject held as a ys::V, like a range value
	case TK::Union: if ([&] { // 8L: `file | str` (a library fallback result): the VM's own value, held as a ys::V
			bool ok = t->args.size() >= 2, anyFile = false;
			for (auto *a : t->args) { if (a->k == TK::Class && a->name == "file") anyFile = true; else if (!(a->k == TK::Str || a->k == TK::None)) ok = false; }
			return ok && anyFile;
		}()) return K::RG;
		if (strictFloatBeforeInt() && hasMember(t, TK::Int) && hasMember(t, TK::Float)) return K::X; // the VM stores an int as a float there (written order, S17)
		return classOfType(t) ? K::O : optInner(t) ? K::P : isNumUnion(t) ? K::NM : (isScalarUnion(t) || isClassUnion(t)) ? K::U : K::X;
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
		return t->args.size() == 1 && (t->args[0]->k == TK::Int || t->args[0]->k == TK::Str || tupKey(t->args[0])) ? K::SE : K::X;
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
				if (a->k == TK::List && a->args.size() == 1 && (a->args[0]->k == TK::Int || a->args[0]->k == TK::Float || a->args[0]->k == TK::Bool)) lists = true;
				else if (a->k == TK::Dict && a->args.size() == 2 && (a->args[0]->k == TK::Int || a->args[0]->k == TK::Str) && (a->args[1]->k == TK::Int || a->args[1]->k == TK::Float || a->args[1]->k == TK::Bool || a->args[1]->k == TK::Str)) lists = true; // 8L: a dict of scalars (a fresh one) next to a list
				else if (!(a->k == TK::Int || a->k == TK::Float || a->k == TK::Bool || a->k == TK::Str)) ok = false;
			}
			if (lists && ok) return K::TL;
		}
		if (t->flex) return t->args.size() == 1 && (t->args[0]->k == TK::Int || t->args[0]->k == TK::Float || t->args[0]->k == TK::Bool || t->args[0]->k == TK::Str || (t->args[0]->k == TK::Tuple && (kindOf(t->args[0]) == K::RG || kindOf(t->args[0]) == K::T))) ? K::RG : K::X; // a tuple of any length of scalars: the VM's own tuple held as a ys::V (like a range). // (LT2: the empty tuple `()` is std::tuple<>) a flex tuple is the value of a variadic parameter: only its parameter uses it (variadicList)
		for (auto *a : t->args)
			if (!(a->k == TK::Int || a->k == TK::Float || a->k == TK::Bool || a->k == TK::Str || kindOf(a) == K::FX || (a->k == TK::Enum && (kindOf(a) == K::I || kindOf(a) == K::S)) || (a->k == TK::Tuple && kindOf(a) == K::T))) return K::X;
		return K::T;
	}
	case TK::Dict:
		{
			auto enumKI = [&](TypeP a) { return a->k == TK::Enum && (kindOf(a) == K::I || kindOf(a) == K::S); }; // an enum member is its int / str at run time
			if (t->args.size() == 2 && (t->args[0]->k == TK::Int || t->args[0]->k == TK::Str || enumKI(t->args[0]) || tupKey(t->args[0]) || (t->args[0]->k == TK::Class && gHashCls.count(t->args[0]->name)) || keyUnion(t->args[0])) &&
				(t->args[1]->k == TK::Int || t->args[1]->k == TK::BigInt || t->args[1]->k == TK::Float || t->args[1]->k == TK::Bool || t->args[1]->k == TK::Str || enumKI(t->args[1]) || dictCell(t->args[1]) || (t->args[1]->k == TK::Func && kindOf(t->args[1]) == K::FN) || isNumUnion(t->args[1]) || isScalarUnion(t->args[1]) || (t->args[1]->k == TK::Class && classOfType(t->args[1])) || (t->args[1]->k == TK::ClassObj && kindOf(t->args[1]) == K::CL))) return K::D; // (a dict of objects: the values are handles)
		}
		return K::X;
	case TK::List:
		if (t->args.size() == 1) {
			if (t->args[0]->k == TK::None) return K::RG; // 8L: a list of None (a map whose function returns nothing): the VM's own list, held as a ys::V
			if (t->args[0]->k == TK::Fixed) { uint8_t fk = fxK(t->args[0]); return fk == FW_NONE ? K::X : K::LX; } // (int64 / float64 elements are ys::fx::I64 / F64: a vector<long long> / vector<double> is the plain int / float list type)
			if (classOfType(t->args[0])) return K::LO;
			if (t->args[0]->k == TK::Class && kindOf(t->args[0]) == K::HD) return K::G; // a list of tasks / channels: shared cells of handles
			if (t->args[0]->k == TK::Enum) { K e = kindOf(t->args[0]); return e == K::I ? K::LI : e == K::S ? K::G : K::X; }
			if (t->args[0]->k == TK::Int) return K::LI;
			if (t->args[0]->k == TK::Float) return K::LF;
			if (t->args[0]->k == TK::Bool) return K::LB;
			if (t->args[0]->k == TK::Str) return K::G;
			if (t->args[0]->k == TK::ClassObj && kindOf(t->args[0]) == K::CL) return K::G; // 8D: a class value in a list: an immutable cell of a ys::Cls
			if (t->args[0]->k == TK::Func && kindOf(t->args[0]) == K::FN) return K::G; // a closure in a list: the element is a shared cell holding the std::function
			if (isClassUnion(t->args[0])) return K::G; // LT8K: a list of a union of objects: shared cells of a variant of handles
			if (isNumUnion(t->args[0]) || isScalarUnion(t->args[0]) || bigT(t->args[0])) return K::G; // an `int | float` is immutable: a cell of one is never observed as shared
			if (t->args[0]->k == TK::Tuple && kindOf(t->args[0]) == K::T) return K::G; // a tuple is immutable: a cell of one is never observed as shared
			if (t->args[0]->k == TK::List) {
				K e = kindOf(t->args[0]);
				if (e == K::LI || e == K::LF || e == K::LB || e == K::G || e == K::LO) return K::G;
			}
		}
		return K::X;
	default: return K::X;
	}
}
bool isList(K k) { return k == K::LI || k == K::LF || k == K::LB; } // flat lists of scalars
bool isCellKind(K k) { return k == K::S || k == K::LX || k == K::LI || k == K::LF || k == K::LB || k == K::G; } // objects the VM shares when they are put in a list
// the C++ type of a value of static type t (an element of a list is stored as std::shared_ptr of this when it is a string or a list)
// a type that holds a class instance at any depth: its list must die front to back (ys::Lst; libc++'s vector destroys back to front)
static bool holdsObj(const TypeP &t) {
	if (!t) return false;
	if (t->k == TK::Class) return true;
	for (auto &a : t->args) if (holdsObj(a)) return true;
	return false;
}
std::string cppT(TypeP t);
std::string concCppT(TypeP t);
bool objKey(TypeP t) { return t && t->k == TK::Class && gHashCls.count(t->name); }
std::string cppKey(TypeP t) { return objKey(t) ? "ys::OKey<C_" + t->name + ">" : cppT(t); } // 8J: the element of a set / key of a dict
bool objKeyed(TypeP t) { return t && ((t->k == TK::Set && t->args.size() == 1 && objKey(t->args[0])) || (t->k == TK::Dict && t->args.size() == 2 && objKey(t->args[0]))); }
std::string cppT(TypeP t) {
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
			TK a = t->args[i]->k;
			r += (i ? ", " : "") + (tupleAlt(t->args[i]) ? cppT(t->args[i]) : flatListT(t->args[i]) ? "ys::Cp<" + cppT(t->args[i]) + ">" : a == TK::Class ? "ys::op<C_" + t->args[i]->name + ">" : a == TK::BigInt ? std::string("ys::Num") : std::string(a == TK::Int ? "long long" : a == TK::Float ? "double" : a == TK::Bool ? "bool" : a == TK::Str ? "std::string" : "std::monostate"));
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
	case K::O: return t && t->k == TK::Class && t->name == "object" ? "ys::op<ys::Obj>" : "ys::op<C_" + classOfType(t)->name + ">"; // `object()`: any instance, held as the common base handle
	case K::LO: return "ys::Lst<ys::op<C_" + classOfType(t->args[0])->name + ">>";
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
// ---- native tasks: the C++ types of the handles (docs/concurrency.md, "Native tasks")
static bool tkName(const std::string &n) { return n == "task" || n == "thread"; } // `Thread[R]` is a task handle too
#ifdef YS_NATIVE_TASKS
static const bool kNativeTasks = true;
#else
static const bool kNativeTasks = false;
#endif
bool gDetachedSpawn = false; // concCallEmit: the spawn being emitted is `spawn detached<<...>>`
bool gSpawnTicks = false; // the source mentions `spawn`: every loop turn runs ys::tk::tick() (the back-edge budget, counted only while another task could run)
// Several workers (docs/concurrency-workers.md, section "Eligibility"): a program whose generated code reaches runtime parts that are not audited for threads (the VM bridge behind ys::V / Dict / Set /
// Un / Num / Vec / Bytes, big integers, the destructor and cycle registries, input) is marked `mt-unsafe` and runs on one worker. Conservative: a textual scan of the generated C++.
static bool mtUnsafeCode(const std::string &cpp) {
	static const std::set<std::string> bad = {"V", "Dict", "Set", "Un", "Num", "Vec", "Bytes", "DReg", "CReg", "IOwn", "I", "IT", "Big", "Memo", "input", "run_exit_destructors", "gc_poll", "gc_tick", "ErrObj", "ffi_rt", "exit_program"};
	for (size_t i = cpp.find("ys::"); i != std::string::npos; i = cpp.find("ys::", i + 4)) {
		size_t j = i + 4;
		while (j < cpp.size() && (std::isalnum((unsigned char)cpp[j]) || cpp[j] == '_')) j++;
		std::string id = cpp.substr(i + 4, j - i - 4);
		if (bad.count(id) || id.rfind("slow_", 0) == 0 || id.rfind("big_", 0) == 0) return true;
	}
	return false;
}
std::string gTaskFlags; // `--task-stack=..` etc. as given to `ymm -t`: baked into the program
// the C++ type of the value a task result / channel element / mutex value of static type t is held as ("" when the native backend cannot hold it)
std::string concElem(TypeP t, bool allowNone) {
	if (!t) return "";
	if (t->k == TK::None) return allowNone ? "ys::tk::Unit" : "";
	if (bigT(t)) return "";
	switch (kindOf(t)) {
	case K::I: case K::F: case K::B: case K::S: case K::LI: case K::LF: case K::LB: case K::FX: return cppT(t);
	default: return "";
	}
}
static bool concHeldKind(K k) { return k == K::I || k == K::F || k == K::B || k == K::S || k == K::LI || k == K::LF || k == K::LB || k == K::FX || k == K::HD; }
static bool concCopiedKind(K k) { return concHeldKind(k) || k == K::G; } // what a task gets as its own copy (a list of lists / strings is deep-copied)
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

// generics: an instance is emitted as `Stack_int`; the program sees the name it wrote (`Stack`)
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
	for (unsigned char c : s) {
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
// c is exactly one strLit(...): its quoted text (with the quotes) and its length; false for any other expression text (A12, A13)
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
// `place += text` where a literal text is appended without a temporary string
std::string strAppend(const std::string &place, const std::string &text) {
	std::string q; size_t n;
	if (asStrLit(text, q, n)) return place + ".append(" + q + ", " + std::to_string(n) + ")";
	return place + " += " + text;
}


// the value the VM compiler folds a literal-only expression to (nullopt: not literal-only, or the fold raises: the VM then computes it at run time)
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

// the shape of an int expression built from + - * % // over native ints: it can be evaluated in plain 64-bit arithmetic with an overflow flag, and only
// when the flag is set (a BigInt appears somewhere) through the generic ys::I code (docs/longtail.md, native speed 2)
struct FT {
	char op = 0; // 0: a leaf (a native int expression `leaf`), or one of + - * % /
	std::string leaf, where; // where: "line, col" of a % or // (its zero-divide error)
	std::shared_ptr<FT> a, b;
};

struct Em {
	std::string c;
	K k = K::X;
	bool big = false; // int-typed: c is a ys::I (may hold a BigInt); otherwise native
	TypeP ty = nullptr; // the static type (set by ex for every expression)
	std::shared_ptr<FT> ft; // big: how c was built (valid only while ftc === c)
	std::string ftc;
};

struct Sink {
	const char *kind = "ys::S_TYPED";
	std::string name;
	int line = 0, col = 0;
	bool raw = false; // name is a C++ expression (const char *), not a text
	std::string args() const { // LT2: a module variable renamed apart from the file's (`count__ymod1`) shows its written name
		std::string shown = name;
		if (!raw) { size_t at = shown.find("__ymod"); if (at != std::string::npos) shown.resize(at); }
		return std::string(kind) + ", " + (raw ? name : quote(shown)) + ", " + std::to_string(line) + ", " + std::to_string(col);
	}
};

static bool plainConstLit(Expr *e);
struct VarInfo {
	std::string cpp;
	K k;
	TypeP ty = nullptr;
	bool boxed = false;	 // a string or list variable that is put in a list: held as a std::shared_ptr so the element and the name are one object
	bool locked = false; // declared with `:=` (the VM keeps the first value's type)
	bool global = false;
	bool refElem = false; // a `for @v in xs` variable: the element of a list (a failed store words its error as the list does)
	bool lockedDecl = false; // `let x: int := v`: typed AND locked: a failed store words its error as for a locked variable (S15 n21)
	bool typedBig = false; // declared `bigint` (with dyn): a plain store, no locked-variable rule
	bool dyn = false;	 // an inferred int whose initialiser can leave 64 bits: held as a ys::I, assigned with the VM's locked-variable rule
	std::string constLit; // `let const xs = [plain constants]` (local): the C++ initialiser, hoisted into a function-local static where `x is in xs` tests it (D154)
	bool aliasOk = false; // declared by a plain `let` or a by-value / reference parameter: a `let r = @x` may alias it (S16)
	bool viaRef = false; // a reference parameter or a `let r := @x`: a failed store says "...locked variable via reference" (S16)
	bool isAlias = false; // a `let r = @x` variable: a C++ reference to x
	std::string home;	  // an alias: the C++ name of the variable whose storage it names (empty: not an alias)
	const char *refSink = nullptr; // a reference loop variable of a dict: the sink of a failed store (S_DVALS / S_DVALI); empty: S_ELEM
	std::string elemKey;  // 8D: `let q = @l[<int literal>]`: "l[3]" (a later `q = @l[3]` rebinds q to the same place: nothing happens)
	bool eref = false;	  // `let q = @l[i]` of a list the function shrinks or reorders (S20): a ys::ERef, read only by println / print / typeof, written by `q = v`
	bool vref = false;	  // 8F: a plain scalar local that `r = @y` / `r = @b.f` binds to another place: a ys::VRef (eref is set too, so a read is .val())
	std::string alive;	  // 8F: a scalar local that such an `r = @y` names: the C++ name of its ys::AliveG (the reference dies with the scope)
	std::string gcnt;	  // a local scalar list that has such references: the C++ name of its generation counter (bumped after each statement in bumpAfter)
	std::string constMsg; // S24: the ConstError text of a write when it is not "Cannot assign to const reference" (the variable of `for @v in <tuple>`)
	bool constRef = false; // S23: a reference to a const variable (or to an element of a const list): a write through it raises ConstError
	bool vmixed = false; // LT3: a vector whose element kinds may differ from the checker's type (mixed ints and floats, empty): only printed, measured and searched
	std::string vrefVec, vrefIdx; // LT3: the variable of `for @e in v`: a local copy of the element, written back to the vector at every assignment
	double bound = INFINITY; // |value| never exceeds this (a range-loop variable the body does not assign)
	bool borrowed = false; // a local handle of a handle-pure function held as a raw pointer (computePure)
	bool capBoxed = false; // docs/closures.md: the variable lives in a std::shared_ptr (`box`) so a closure that captures it with `@` may outlive the function; `cpp` is a reference into it
	std::string box;
	std::vector<std::pair<size_t, std::string>> tlSyncs; // 8H: a tuple of lists whose list variables the function changes: (index, the variable); every read of the tuple first copies the variables into it
};

struct CInfo;
struct FnInfo {
	FuncStmt *f = nullptr;
	std::string cpp;
	K ret = K::N;
	TypeP retTy = nullptr;
	bool leaf = false;
	CInfo *cls = nullptr;	// a method or constructor of this class
	bool isCtor = false;
	bool isVirtual = false;
	int retElem = -1; // S24: every `return` is `@l[e]` / `l[e]` of this reference parameter (a list of scalars): a second C++ function `<name>__slot` returns the index
	bool retFld = false; // a method that hands back a member of `this` (a field, or an element of a field list) by C++ reference; the caller keeps the object alive (ys::op) for the binding
	bool retFldElem = false; // ... and some return is an element of a field list: the reference is only as good as the list (not resized while the binding is used)
	bool retGlob = false; // a function that hands back a global variable by C++ reference (a global never dies; `g = [7]` assigns in place, so a binding sees it)
	bool retRef = false; // S23: the function hands back one of its reference parameters: the C++ function returns it by reference
	bool cellTwin = false; // generics v5 (5a): an instance whose result the VM shares with a list (`return xs[0]`): a second C++ function `<name>__cell` returns the element cell (ys::Cp<T>)
	bool wide = false; // an override group whose declared results differ (int / float / int | float): the C++ method returns ys::Num and a call site narrows it
	std::string params;		// the C++ parameter list
	std::vector<std::string> argNames; // the parameters' C++ names, in order (forwarding)
	std::vector<bool> cref; // per parameter: a list or string the callee only reads, taken as `const &` (the caller binds its variable as it is)
};
struct CInfo {
	ClassStmt *decl = nullptr;
	std::string name, parent; // parent: a user class or ""
	std::string errRoot; // the built-in error type this class (the root of its chain) inherits, else ""
	CInfo *par = nullptr;
	std::vector<CInfo *> parents; // every user parent (par is set only for exactly one)
	std::vector<CInfo *> mro;	// C3 linearisation, the class first (the VM's computeMRO); a single-inheritance chain is the par chain
	bool fam = false;		// part of an inheritance family with a multiple-inheritance class: virtual bases, run-time class id, cooperative super()
	int cid = 0;
	std::vector<LetStmt *> fields;
	std::vector<LetStmt *> statics; // `let obj.f = literal` in the class body (S13)
	std::vector<LetStmt *> cfields; // `let self.x` statements at the top of a constructor body: the field exists once the statement ran
	std::vector<FuncStmt *> methods; // includes constructors
	std::vector<FuncStmt *> ctors;
	int depth = 0;
	bool skipSuper = false; // 8G: its constructors do not call super().__construct__: the ancestors' fields do not exist (until a store makes one)
	std::map<FuncStmt *, std::string> factories; // constructor decl (null: none) -> C++ factory name
};

class Emitter {
public:
	std::string globals, protos, defs, top;
	std::set<std::string> rebound; // LT2: top-level functions that a function body assigns another function to (`greet = shout`): held as a global ys::Fn `gfn_<name>`, every call and read goes through it
	std::string gfnDefs;
	std::vector<std::string> dynGlobals; // global ys::IOwn variables: freed when y_top ends (the process may leave without running static destructors)
	std::map<const FuncStmt *, FnInfo> fns;
	// a deque: pushing a scope while a VarInfo* is held (a lambda body inside an assignment) must not move the other scopes; MSVC copies the maps when a vector grows (its std::map move is not noexcept), which left the pointer dangling
	std::deque<std::map<std::string, VarInfo>> scopes;
	std::vector<std::string> blockNames; // for same-scope redeclaration detection
	FnInfo *cur = nullptr;
	int uniq = 0;
	bool hasMain = false;
	FuncStmt *mainF = nullptr;
	// S23: the VM runs `ymm script words...`: `main(*args)` gets the script name and each word, `main(args)` ONE list of the words (the others take their defaults); a first parameter
	// that a list does not fit is a TypeError at the call, a later one without a default a MissingArgumentError (probed: build/tmp/p/m*.ymm)
	std::string vmTypeName(TypeP t, FuncStmt *f) {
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
	std::string mainCall(FuncStmt *f, const std::string &script) {
		if (f->params.empty()) return "    f_main_0();\n";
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
		std::string call = "f_main_0(_m0";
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
	struct ModInfo { std::string path; std::vector<Stmt *> program; int id = 0; std::string body; std::set<std::string> privateNames; std::vector<std::string> keyNames; bool keysOk = true; };
	std::vector<ModInfo> mods; // strict modules the file imports (docs/strict-mode-log-s9.md), each emitted once as `ymod_<id>()` that runs its top level when first imported
	std::map<std::string, int> modId;
	std::map<const FuncStmt *, std::string> funcFile; // the functions and methods of imported modules -> the file name an error there shows
	// finds the strict modules imported anywhere in `prog` (top level, function and method bodies), nested ones first
	// the first top-level import of a module that is still being loaded: the VM raises CircularImportError there, while the program starts
	const StrictBadModule *badHit = nullptr; // the first top-level import of a file that does not parse: the VM raises its SyntaxError there
	std::string badLib;
	int badLine = 0, badCol = 0;
	bool cycHit = false;
	std::string cycLib;
	int cycLine = 0, cycCol = 0;
	void loadModules(const std::vector<Stmt *> &prog, int line, int col) {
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
	// an import of a strict module file: validates the names and returns the call that runs the module's top level
	std::set<LetStmt *> splitVars; // module variables that the importer got its own copy of (see splitImportedVars)
	std::string fileImport(ImportStmt *im, bool scoped) {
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
	struct LoopCtx { std::string skipStep; bool isSwitch = false; std::string label; std::string rng; }; // skipStep: C++ statement a `skip n` performs; a switch is a `for (;;)` entry; label: the end of the body a `continue` inside a switch jumps to
	std::vector<LoopCtx> loops;
	// try with finally: a return / break / continue inside it sets a flag and jumps to the end of the try, the finally block runs, then the jump goes on
	struct FinCtx { std::string id; size_t depth; bool ret = false, brk = false, cnt = false; std::string retT; };
	std::vector<FinCtx> fins;
	int tryDepth = 0;
	std::vector<std::vector<std::string>> tryCatches; // the catch types of the try blocks whose BODY is being emitted (this function only): a Warning thrown there is caught for sure (S15)
	bool anyWarnThrow = false; // the file has a throw of a Warning
	std::set<std::string> catchNames; // LT1: every type named by a catch anywhere in the program ("Error" for a catch without a type)
	Expr *discardExpr = nullptr; // the expression of the ExprStmt being emitted: its value is not used
	int zeroSign = 0; // the VM keeps one constant for 0.0 and -0.0 per function (the first one added): every zero literal takes its sign

	// the C++ value of a number literal of fixed-width type t (a suffix literal, or a plain literal that took the type)
	std::string fxLit(NumberExpr *n, TypeP t) {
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
	std::string floatLit(double d) {
		if (std::isnan(d)) return "__builtin_nan(\"\")";
		if (std::isinf(d)) return d < 0 ? "(-__builtin_inf())" : "__builtin_inf()";
		char buf[64];
		snprintf(buf, sizeof buf, "%a", d);
		return (d < 0 || std::signbit(d)) ? std::string("(") + buf + ")" : std::string(buf);
	}
	std::string tmp() { return "_t" + std::to_string(++uniq); }

	// ---------------------------------------------------------------------------------------------- scopes
	void push() { scopes.emplace_back(); }
	void pop() { scopes.pop_back(); }
	size_t hideLo = 0, hideHi = 0; // scopes [hideLo, hideHi) belong to a function around the lambda being emitted: invisible (a lambda sees its parameters and the globals)
	VarInfo *find(const std::string &n) {
		for (size_t i = scopes.size(); i-- > 0;) {
			if (i >= hideLo && i < hideHi) continue;
			auto it = scopes[i].find(n);
			if (it != scopes[i].end()) return &it->second;
		}
		return nullptr;
	}
	std::set<std::string> boxedNames; // names that appear where the VM shares a string or list with a list element
	std::string cppK(K k, TypeP t) { return k == K::I && bigT(t) ? "ys::I" : (k == K::G || k == K::O || k == K::LO || k == K::P || k == K::D || k == K::T || k == K::TO || k == K::SE || k == K::FN || k == K::NM || k == K::U || k == K::RG || k == K::VC || k == K::TL || k == K::ER || k == K::CL || k == K::FX || k == K::LX || k == K::HD) ? cppT(t) : cppOf(k); }
	std::set<std::string> redeclNames; // S23: names of references and of what they refer to: a `let` of the same name again in the same scope is a new variable (the reference keeps the old one)
	VarInfo &declare(const std::string &n, K k, bool locked, int line, int col, TypeP ty = nullptr) {
		if (scopes.back().count(n) && !redeclNames.count(n)) {
			// LT1: a plain scalar local declared again in its own (function or block) scope is a new variable of the VM (the new type may differ; the initialiser reads the old one)
			auto isPlain = [](K x) { return x == K::I || x == K::F || x == K::B || x == K::S; };
			const VarInfo &o = scopes.back()[n];
			if (scopes.size() == 1 || !(isPlain(o.k) || ((isList(o.k) || o.k == K::G || o.k == K::LX) && o.ty && !holdsObj(o.ty))) || !isPlain(k) || o.boxed || o.isAlias || o.viaRef || o.eref || o.global || o.dyn || o.typedBig || bigT(o.ty) || bigT(ty) || constNames.count(n) || boxedNames.count(n))
				unsup("a name declared twice in one scope: '" + n + "'", line, col);
		}
		VarInfo v;
		v.cpp = "v_" + n;
		if (find(n)) v.cpp += "_s" + std::to_string(++uniq); // a name that hides an outer one: its initialiser reads the OUTER one (S15 n02), C++ `T v_x = v_x * 2` would read itself
		v.k = k;
		v.ty = ty;
		v.boxed = isCellKind(k) && boxedNames.count(n);
		v.locked = locked;
		v.global = scopes.size() == 1;
		return scopes.back()[n] = v;
	}

	// ---------------------------------------------------------------------------------------------- AST walking
	static void kids(Expr *e, const std::function<void(Expr *)> &f) {
		if (!e) return;
		switch (e->type) {
		case ExprType::BINARY: { auto *b = static_cast<BinExpr *>(e); f(b->left); f(b->right); break; }
		case ExprType::CALL: { auto *c = static_cast<CallExpr *>(e); if (c->callee) f(c->callee); for (auto *a : c->args) f(a); break; }
		case ExprType::METHOD_CALL: { auto *m = static_cast<MethodCallExpr *>(e); f(m->object); for (auto *a : m->args) f(a); break; }
		case ExprType::INDEX: { auto *i = static_cast<IndexExpr *>(e); f(i->base); f(i->index); break; }
		case ExprType::TERNARY: { auto *t = static_cast<TernaryExpr *>(e); f(t->condition); f(t->trueBranch); f(t->falseBranch); break; }
		case ExprType::FSTRING: for (auto *p : static_cast<FStringExpr *>(e)->parts) f(p); break;
		case ExprType::LIST: for (auto *p : static_cast<ListExpr *>(e)->elements) f(p); break;
		case ExprType::OWNERSHIP: f(static_cast<OwnershipExpr *>(e)->expr); break;
		case ExprType::COMPREHENSION: {
			auto *c = static_cast<CompExpr *>(e);
			f(c->expression); f(c->iterable); f(c->filter);
			for (auto &cl : c->rest) { f(cl.iterable); f(cl.cond); }
			break;
		}
		case ExprType::GET: f(static_cast<GetExpr *>(e)->object); break;
		case ExprType::INC_DEC: f(static_cast<IncDecExpr *>(e)->expr); break;
		case ExprType::RANGE: { auto *r = static_cast<RangeExpr *>(e); f(r->start); f(r->end); f(r->step); break; }
		case ExprType::SLICE: { auto *r = static_cast<SliceExpr *>(e); f(r->start); f(r->end); f(r->step); break; }
		default: break;
		}
	}
	static void visit(Expr *e, const std::function<void(Expr *)> &f) {
		if (!e) return;
		f(e);
		kids(e, [&](Expr *k) { visit(k, f); });
	}
	static void visitStmts(const std::vector<Stmt *> &ss, const std::function<void(Stmt *)> &sf, const std::function<void(Expr *)> &ef) {
		for (Stmt *s : ss) visitStmt(s, sf, ef);
	}
	static void visitStmt(Stmt *s, const std::function<void(Stmt *)> &sf, const std::function<void(Expr *)> &ef) {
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

	// an upper bound of |value| of an int-typed expression (INFINITY: unknown); an operation whose bound stays below 2**62 cannot overflow
	double mag(Expr *e) {
		switch (e->type) {
		case ExprType::NUMBER: { auto *n = static_cast<NumberExpr *>(e); return std::fabs(n->val); }
		case ExprType::BOOL: return 1;
		case ExprType::VAR: { VarInfo *v = find(static_cast<VarExpr *>(e)->name); return v ? v->bound : INFINITY; }
		case ExprType::CALL: {
			auto *c = static_cast<CallExpr *>(e);
			if (c->res && c->res->kind == Resolved::Builtin && c->res->name == "length") return 1099511627776.0;
			return INFINITY;
		}
		case ExprType::BINARY: {
			auto *b = static_cast<BinExpr *>(e);
			if (!b->left || kindOf(b->sty) != K::I || kindOf(b->left->sty) == K::F || kindOf(b->right->sty) == K::F) return INFINITY; // `//` of floats is an int of any size
			double l = mag(b->left), r = mag(b->right);
			switch (b->op) {
			case TokenType::PLUS: case TokenType::MINUS: return l + r;
			case TokenType::STAR: return l * r;
			case TokenType::FLOOR_DIV: return l;
			case TokenType::MOD: return r;
			default: return INFINITY;
			}
		}
		case ExprType::TERNARY: { auto *t = static_cast<TernaryExpr *>(e); return std::max(mag(t->trueBranch), mag(t->falseBranch)); }
		default: return INFINITY;
		}
	}
	bool safeInt(Expr *e) { return mag(e) <= 4.0e18; }

	// does evaluating e run user code, raise, or read a global (the order of two such operands matters)
	// LT8K: a method body that only reads: no assignment, no ++/--, no division / index / f-string (they can raise), calls only to user functions / methods that are
	// themselves like that (for a method: every method of that name in the program, an override included). Its calls cannot be seen in any order.
	bool readsOnly(FuncStmt *f, int depth = 0) {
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
				if (r->kind == Resolved::UserFunction) { if (!readsOnly(const_cast<FuncStmt *>(r->decl), depth + 1)) ok = false; break; }
				if (r->kind != Resolved::Method) { ok = false; break; }
				for (auto &kv : fns) if (kv.second.cls && kv.first->name == r->decl->name && !readsOnly(const_cast<FuncStmt *>(kv.first), depth + 1)) ok = false;
				break;
			}
			default: break;
			}
		});
		return ok;
	}
	bool effectful(Expr *e) {
		bool r = false;
		visit(e, [&](Expr *x) {
			switch (x->type) {
			case ExprType::INDEX: {
				auto *ix = static_cast<IndexExpr *>(x);
				if (ix->base->sty && kindOf(ix->base->sty) == K::TO && ix->index->type == ExprType::NUMBER) break; // 8J: a literal index of a tuple of objects (the checker has bounded it)
				r = true;
				break;
			}
			case ExprType::CALL: case ExprType::METHOD_CALL: case ExprType::INC_DEC: case ExprType::FSTRING: r = true; break;
			case ExprType::BINARY: {
				auto op = static_cast<BinExpr *>(x)->op;
				if (op == TokenType::SLASH || op == TokenType::FLOOR_DIV || op == TokenType::MOD || op == TokenType::BITWISE_SHL || op == TokenType::BITWISE_SHR || op == TokenType::POW) r = true;
				if ((op == TokenType::PLUS || op == TokenType::MINUS || op == TokenType::STAR) && x->sty && x->sty->k == TK::Fixed) r = true; // a fixed-width result that does not fit raises
				break;
			}
			case ExprType::VAR: {
				VarInfo *v = find(static_cast<VarExpr *>(x)->name);
				if (v && v->global) r = true;
				break;
			}
			default: break;
			}
		});
		return r;
	}

	// 8J: an element of a tuple of objects is const for the VM (a write through it raises ConstError) unless the tuple came from `$`; the native tuple has no such flag, so an object element
	// may only be READ through (`t[0].n`, `t[0] is x`); anything else (a call on it, a store, a binding, a reference) is refused
	std::set<Expr *> toIdxOk;
	void computeTO(const std::vector<Stmt *> &program) {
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
		forAll([&](Stmt *st) { if (st->type == StmtType::ASSIGN) bad.insert(static_cast<AssignStmt *>(st)->target); }, [&](Expr *x) {
			if (x->type == ExprType::INC_DEC) bad.insert(static_cast<IncDecExpr *>(x)->expr);
			else if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF) bad.insert(static_cast<OwnershipExpr *>(x)->expr);
		});
		forAll([&](Stmt *) {}, [&](Expr *x) {
			if (x->type == ExprType::GET && !bad.count(x)) { if (Expr *i = idxOf(static_cast<GetExpr *>(x)->object)) toIdxOk.insert(i); }
			else if (x->type == ExprType::BINARY && (static_cast<BinExpr *>(x)->op == TokenType::IS || static_cast<BinExpr *>(x)->op == TokenType::IS_NOT)) {
				if (Expr *i = idxOf(static_cast<BinExpr *>(x)->left)) toIdxOk.insert(i);
				if (Expr *i = idxOf(static_cast<BinExpr *>(x)->right)) toIdxOk.insert(i);
			}
		});
	}

	// 8J: a set of objects or a dict keyed by objects is emitted only in a few shapes (a `let` from a literal, `length`, `is in`, a loop, an index read, a store `d[k] = v`, `println`): every
	// expression of such a type must be one of these uses, else the function is refused (the VM keeps a stale hash when an element changes; the other operations are not probed)
	std::set<Expr *> soOk;
	void computeSO(const std::vector<Stmt *> &program) {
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
				if (!c->callee && (c->name == "length" || c->name == "println" || c->name == "print") && c->res && c->res->kind == Resolved::Builtin) for (Expr *a : c->args) okE(a);
			} else if (x->type == ExprType::BINARY && (static_cast<BinExpr *>(x)->op == TokenType::IS_IN || static_cast<BinExpr *>(x)->op == TokenType::IS_NOT_IN)) okE(static_cast<BinExpr *>(x)->right);
			else if (x->type == ExprType::INDEX) okE(static_cast<IndexExpr *>(x)->base);
		});
	}

	// the names whose value is put into a list as the same object (docs/strict-mode-log-s4.md, aliasing table)
	static bool unpackCells(Expr *v) { // a variable that holds a list of flat lists
		if (v->type != ExprType::VAR || !v->sty || kindOf(v->sty) != K::G) return false;
		K ek = kindOf(v->sty->args[0]);
		return ek == K::LI || ek == K::LF || ek == K::LB;
	}
	bool cellInit = false; // finishLet: the value is already the cell of a boxed variable
	void computeBoxed(const std::vector<Stmt *> &program) {
		auto mark = [&](Expr *x) {
			if (x && x->type == ExprType::VAR && x->sty && isCellKind(kindOf(x->sty))) boxedNames.insert(static_cast<VarExpr *>(x)->name);
		};
		auto onG = [&](Expr *t) { return t && t->type == ExprType::INDEX && static_cast<IndexExpr *>(t)->base->sty && kindOf(static_cast<IndexExpr *>(t)->base->sty) == K::G; };
		auto scanE = [&](Expr *e) {
			if (e->type == ExprType::COMPREHENSION && e->sty && kindOf(e->sty) == K::G) mark(static_cast<CompExpr *>(e)->expression);
			if (e->type == ExprType::LIST && e->sty && kindOf(e->sty) == K::G)
				for (auto *el : static_cast<ListExpr *>(e)->elements) mark(el);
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
				if (m->object->sty && kindOf(m->object->sty) == K::G && (m->method == "append" || m->method == "insert") && !m->args.empty()) mark(m->args.back());
			}
		};
		auto scanS = [&](Stmt *st) {
			if (st->type == StmtType::MULTI_LET && static_cast<MultiLetStmt *>(st)->unpack && !static_cast<MultiLetStmt *>(st)->values.empty() && static_cast<MultiLetStmt *>(st)->values[0] && unpackCells(static_cast<MultiLetStmt *>(st)->values[0]))
				for (auto &n : static_cast<MultiLetStmt *>(st)->names) boxedNames.insert(n); // 8J: `let a, b = o` of a list of lists: the names are the elements' own cells
			if (st->type == StmtType::ASSIGN) {
				auto *a = static_cast<AssignStmt *>(st);
				if (a->op == TokenType::ASSIGN && onG(a->target)) mark(a->value);
			} else if (st->type == StmtType::MULTI_ASSIGN) {
				auto *m = static_cast<MultiAssignStmt *>(st);
				bool any = false;
				for (auto *t : m->targets) any = any || onG(t);
				if (any) for (auto *v : m->values) mark(v);
			}
		};
		for (Stmt *st : program) {
			if (st->type == StmtType::FUNC) visitStmts(static_cast<FuncStmt *>(st)->body, scanS, scanE);
			else if (st->type == StmtType::CLASS) {
				auto *cs = static_cast<ClassStmt *>(st);
				for (auto *bd : {&cs->publicBody, &cs->privateBody, &cs->protectedBody})
					for (Stmt *mb : *bd) {
						if (mb->type == StmtType::FUNC) visitStmts(static_cast<FuncStmt *>(mb)->body, scanS, scanE);
						else if (mb->type == StmtType::LET) visit(static_cast<LetStmt *>(mb)->value, scanE);
					}
			}
			else if (st->type == StmtType::LET) visit(static_cast<LetStmt *>(st)->value, scanE);
			else if (st->type == StmtType::MULTI_LET) for (auto *v : static_cast<MultiLetStmt *>(st)->values) visit(v, scanE);
		}
	}

	// ---------------------------------------------------------------------------------------------- program
	std::map<std::string, CInfo> classes;
	std::vector<CInfo *> classOrder; // parents first
	std::map<std::string, int> sigIds;
	std::vector<std::string> objGlobals; // global object variables: released when y_top ends (a long chain would overflow the small main stack at exit)

	std::string sigKey(const FuncStmt *f) {
		std::string k = f->name + "(";
		for (auto &p : f->params) k += (p.sty ? p.sty->str() : std::string("?")) + (p.mode == CopyMode::REF ? "@," : ",");
		return k + ")";
	}
	bool isAncestor(const CInfo *a, const CInfo *d) { for (const CInfo *x : d->mro) if (x == a) return true; return false; }
	static bool topCallsSuperCtor(const FuncStmt *f) {
		for (Stmt *st : f->body)
			if (st->type == StmtType::EXPR) {
				Expr *x = static_cast<ExprStmt *>(st)->expr;
				if (x->type == ExprType::METHOD_CALL && static_cast<MethodCallExpr *>(x)->method == "__construct__" && x->res && x->res->kind == Resolved::SuperCall) return true;
			}
		return false;
	}
	static bool hasInspect(const CInfo &ci) {
		for (const CInfo *x : ci.mro)
			for (FuncStmt *f : x->methods) if (f->name == "__inspect__") return true;
		return false;
	}
	static bool allowedMagic(const std::string &n) {
		static const std::set<std::string> ok = {"__construct__", "__copy__", "__display__", "__to_string__", "__plus__", "__minus__", "__times__", "__divide__", "__int_divide__", "__modulo__", "__power__",
			"__bit_and__", "__bit_or__", "__bit_xor__", "__bit_shl__", "__bit_shr__", "__r_plus__", "__r_minus__", "__r_times__", "__r_divide__", "__r_int_divide__", "__r_modulo__", "__r_power__",
			"__r_bit_and__", "__r_bit_or__", "__r_bit_xor__", "__r_bit_shl__", "__r_bit_shr__", "__less__", "__greater__", "__less_eq__", "__greater_eq__", "__negative__", "__invert__", "__at__",
"__has__", "__lacks__", "__to_bool__", "__call__", "__equals__", "__differs__", "__identical__", "__distinct__", "__plus_eq__", "__minus_eq__", "__times_eq__", "__divide_eq__", "__int_divide_eq__", "__modulo_eq__", "__power_eq__", "__increment__", "__decrement__", "__traverse__", "__put__", "__clone__", "__inspect__", "__delete__", "__ref__", "__to_int__", "__to_float__", "__count__", "__advance__",
			"__missing__", "__not_missing__", "__and_equals__", "__or_equals__", "__xor_equals__", "__shl_equals__", "__shr_equals__", "__xor__", "__nxor__", "__nand__", "__nor__", "__r_xor__", "__r_nxor__", "__r_nand__", "__r_nor__", "__positive__", "__equal__", "__to_list__", "__to_set__", "__to_tuple__", "__to_dict__"};
		return ok.count(n) > 0;
	}
	FuncStmt *findDunder(const CInfo *c, const std::string &n) {
		for (const CInfo *x : c->mro)
			for (FuncStmt *f : x->methods) if (f->name == n) return f;
		return nullptr;
	}
	// what a typed function does when it reaches the end of its body: `-> int(5)` gives that default (a literal of the result's kind), else the VM raises a TypeError
	std::string fallOff(FuncStmt *f, const FnInfo &fi, const char *ind) {
		if (!f->defaultRetArgs.empty()) {
			Expr *a = f->defaultRetArgs[0];
			std::string lit;
			bool negLit = false;
			if (a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->unary && static_cast<BinExpr *>(a)->op == TokenType::MINUS && static_cast<BinExpr *>(a)->right->type == ExprType::NUMBER) { a = static_cast<BinExpr *>(a)->right; negLit = true; } // `int(-1)`
			if (f->defaultRetArgs.size() == 1 && (fi.ret == K::I || fi.ret == K::F) && !bigT(fi.retTy) && a->type == ExprType::NUMBER) {
				auto *n = static_cast<NumberExpr *>(a);
				if (n->isFloat) { if (fi.ret == K::F) lit = floatLit(negLit ? -n->val : n->val); }
				else if (n->raw.size() > 0 && n->raw.size() < 18 && n->raw.find_first_not_of("-0123456789") == std::string::npos) { long long v = std::stoll(n->raw); if (negLit) v = -v; lit = fi.ret == K::F ? floatLit((double)v) : intLit(v); }
			} else if (negLit) { // a negated literal of another kind: refused below
			} else if (f->defaultRetArgs.size() == 1 && fi.ret == K::S && a->type == ExprType::STRING) lit = strLit(static_cast<StringExpr *>(a)->val);
			else if (f->defaultRetArgs.size() == 1 && fi.ret == K::B && a->type == ExprType::BOOL) lit = static_cast<BoolExpr *>(a)->value ? "true" : "false";
			if (lit.empty()) unsup("a default return value that is not a literal of the result type", f->line, f->col);
			return std::string(ind) + "return " + lit + ";\n";
		}
		return std::string(ind) + "ys::raise(\"TypeError\", \"Return type mismatch in '" + f->name + "': expected " + typeWord(fi.ret, fi.retTy) + ", got None()\", 0, 0);\n";
	}
	// `for x in obj` where __traverse__ returns an iterator object: the VM calls its __advance__(0), (1) ... until an IteratorError, into a list, then loops over that list
	bool travIter(Expr *col, int line, int cl, const std::string &I, std::string &out, Em &c) {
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
		out += I + "{\n" + I + "    auto " + itv + " = " + call.c + ";\n" + I + "    static const std::vector<const char *> _tcx = {\"IteratorError\"};\n" + I + "    ys::TryReg _trx(&_tcx);\n";
		out += I + "    for (long long " + st + " = 0;; ++" + st + ") {\n" + I + "        try { " + lv + ".push_back(" + itv + "->" + fns[adv].cpp + "(" + st + ")); }\n" + I + "        catch (const ys::Error &_ie) { if (!_ie.is(\"IteratorError\")) throw; break; }\n" + I + "    }\n" + I + "}\n";
		c = Em{lv, lk, false, lt};
		return true;
	}
	// every `return` of f gives a list nobody else holds: a list literal, a comprehension, or a local `let` list (made from one of those) that the body only appends to / indexes / returns
	bool freshListReturns(FuncStmt *f) {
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
	static bool hasListAlt(const SType *t) {
		if (!t) return false;
		if (t->k == TK::List) return true;
		if (t->k == TK::Union) for (auto &x : t->args) if (hasListAlt(x)) return true;
		return false;
	}
	// LT8I: every `return` of f gives a list the call owns: the VM copies a returned local or parameter (probed), but returns a field / global / static / element as it is
	bool ownedReturns(FuncStmt *f) {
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
			if (!(r->type == ExprType::LIST || r->type == ExprType::COMPREHENSION || r->type == ExprType::OWNERSHIP)) return false;
		}
		return true;
	}
	// LT8I: an expression whose list nobody else holds (the VM stores the very list on `o.f = x`, so only these can be copied natively)
	bool freshListExpr(Expr *e) {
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
			case Resolved::UserFunction: { FuncStmt *f = const_cast<FuncStmt *>(e->res->decl); return f && (freshListReturns(f) || ownedReturns(f)); }
			case Resolved::Method: { FuncStmt *f = const_cast<FuncStmt *>(e->res->decl); return f && classes.count(e->res->owner) && !descDefines(&classes[e->res->owner], f->name) && (freshListReturns(f) || ownedReturns(f)); }
			default: return false;
			}
		}
		default: return false;
		}
	}
	bool descDefines(const CInfo *c, const std::string &n) { // a subclass of c (not c) defines n
		for (auto &kv : classes)
			if (&kv.second != c && isAncestor(c, &kv.second))
				for (FuncStmt *f : kv.second.methods) if (f->name == n) return true;
		return false;
	}
	// the method `n` the VM would run on an operand of static class c: found on c's chain, and no subclass may add it (else the run-time class decides differently)
	FnInfo *dunderOn(TypeP t, const std::string &n) {
		const SType *ct = classOfType(t);
		if (!ct) return nullptr;
		CInfo *c = &classes[ct->name];
		FuncStmt *f = findDunder(c, n);
		if (!f) { if (descDefines(c, n)) unsup("operator method " + n + " defined only in a subclass", 0, 0); return nullptr; }
		return &fns[f];
	}
	struct EnumVal { bool isStr = false, isF = false; long long i = 0; double d = 0; std::string s; };
	std::map<std::string, std::vector<std::pair<std::string, EnumVal>>> enumMembers; // enum class -> its members (inherited ones first)
	std::map<std::string, ClassStmt *> enumDecls;
	void collectEnum(ClassStmt *c) {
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
	// 8J: a class whose instances the VM hashes by class name and (field name, value) pairs; only a class with no base, scalar fields made at the top of its one constructor and no dunder
	// that changes equality, copy, clone or death can be a set element / dict key natively
	void computeHashCls(const std::vector<Stmt *> &program) {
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
	void collectClasses(const std::vector<Stmt *> &program) {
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
		for (size_t k = 0; k < program.size(); k++) if (program[k]->type == StmtType::CLASS) classPos[static_cast<ClassStmt *>(program[k])->name] = k;
		for (auto &kv : classes) { // parents, then the linearisation (before the members: a constructor's fields look at the ancestors)
			CInfo &ci = kv.second;
			ClassStmt *c = ci.decl;
			for (const std::string &pn : c->parents) {
				if (classPos.count(pn) && classPos[pn] > classPos[c->name]) unsup("a class that inherits a class written later in the file (the VM refuses it)", c->line, c->col);
				if (classes.count(pn)) ci.parents.push_back(&classes[pn]);
				else if (c->parents.size() > 1) unsup("multiple inheritance with a built-in parent", c->line, c->col);
				else if (!isBuiltinErr(pn)) unsup("class inheriting " + pn, c->line, c->col);
				else ci.errRoot = pn;
			}
			if (ci.parents.size() == 1) { ci.parent = c->parents[0]; ci.par = ci.parents[0]; }
		}
		{
			std::vector<CInfo *> byPos;
			for (auto &kv : classes) byPos.push_back(&kv.second);
			std::sort(byPos.begin(), byPos.end(), [&](CInfo *a, CInfo *b) { return classPos[a->name] < classPos[b->name]; });
			for (CInfo *ci : byPos) { // C3, as ClassObject::computeMRO
				std::vector<std::vector<CInfo *>> seqs;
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
							if (!l->value || !l->sty || bigT(l->sty) || !(sk0 == K::I || sk0 == K::F || sk0 == K::B || sk0 == K::S || lstS)) unsup("static field of this type or without a type", l->line, l->col);
							bool lit = true; // a literal, or `-3` / `2 * 5` (constant + - * only: nothing that can raise)
							visit(l->value, [&](Expr *x) {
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
						if (!l->value || !l->sty) unsup("field without a value or a type", l->line, l->col);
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
					if (sup) unsup("constructor of " + ci->name + " calling super() though no ancestor has a constructor", f->line, f->col);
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
	std::set<LetStmt *> dupField; // a field a derived class declares again at the ancestor's type: no second C++ member
	bool kindOnlyScalar(TypeP t) { K k = kindOf(t); return k == K::I || k == K::F || k == K::B || k == K::S; }
	std::vector<LetStmt *> allFields(const CInfo &ci) { std::vector<LetStmt *> r = ci.fields; r.insert(r.end(), ci.cfields.begin(), ci.cfields.end()); return r; }
	// a field read whose type the checker narrowed from `T | None` to T: the field is still a std::optional<T> in the C++ class
	bool narrowedOpt(GetExpr *g) {
		const SType *ct = g->object->sty ? classOfType(g->object->sty) : nullptr;
		if (!ct || !g->sty || !classes.count(ct->name)) return false;
		for (CInfo *x : classes[ct->name].mro)
			for (LetStmt *l : allFields(*x))
				if (l->name == "self." + g->name || l->name == "obj." + g->name) return l->sty && optInner(l->sty) && !optInner(g->sty) && g->sty->k != TK::Union;
		return false;
	}
	bool isErrC(const CInfo *c) { for (const CInfo *x : c->mro) if (!x->errRoot.empty()) return true; return false; } // a class inheriting a built-in error (directly or through user classes)
	// `C(args)`: a constructor call; a class with no user constructor in an error chain takes the built-in (message, code) ones
	Em newObject(CInfo &ci, FuncStmt *d, const std::vector<Expr *> &args, int line, int col) {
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
	void collectCtorFields(CInfo &ci, FuncStmt *f) {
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
	// static fields: the nearest class (from ci up) that declares `let obj.name`
	LetStmt *staticDecl(CInfo *ci, const std::string &name) {
		for (CInfo *x : ci->mro)
			for (LetStmt *l : x->statics) if (l->name == "obj." + name) return l;
		return nullptr;
	}
	std::vector<std::string> staticNames(CInfo *ci) { // every static field visible in ci (declared there or in an ancestor)
		std::vector<std::string> r;
		for (CInfo *x : ci->mro)
			for (LetStmt *l : x->statics) {
				std::string n = l->name.substr(4);
				if (std::find(r.begin(), r.end(), n) == r.end()) r.push_back(n);
			}
		return r;
	}
	struct StaticRef { CInfo *cls = nullptr; LetStmt *decl = nullptr; int mode = 0; std::string name; }; // mode 0: `obj.f` in a method, 1: `Class.f`, 2: `instance.f`
	bool staticRefOf(GetExpr *g, StaticRef &r) {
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
	bool ancHasDtor(CInfo *ci) { for (size_t xi = 1; xi < ci->mro.size(); xi++) for (FuncStmt *f : ci->mro[xi]->methods) if (f->name == "__destruct__") return true; return false; }
	bool ancHasCtor(CInfo *ci) { for (size_t xi = 1; xi < ci->mro.size(); xi++) if (!ci->mro[xi]->ctors.empty()) return true; return false; }
	// the constructors `new` of class ci runs: its own, else the nearest ancestor's (empty: none)
	std::vector<FuncStmt *> effectiveCtors(CInfo *ci) {
		for (CInfo *x : ci->mro) if (!x->ctors.empty()) return x->ctors;
		return {};
	}

	// `cached` (measured in docs/strict-mode-log-s9.md): the key is the list of coerced arguments, equal by type and value (1 and 1.0 differ, -0.0 and 0.0 do not); a hit runs
	// nothing (no frame, no side effects) and returns the stored result; an error is not stored; a lambda keeps one cache per source site. Native only for scalar
	// parameters and scalar (or None) results: a stored list would be returned as the very object.
	void checkCached(const std::vector<ParamSpec> &ps, TypeP ret, bool method, int line, int col) {
		if (method) unsup("cached method", line, col);
		for (auto &p : ps) {
			K k = kindOf(p.sty);
			bool uk = k == K::U && isScalarUnion(p.sty) && !hasMember(p.sty, TK::List) && !hasMember(p.sty, TK::Dict); // LT8B: a union of scalars is the key as it is (the alternative and the value); a flat list is copied into the key
			if (p.mode == CopyMode::REF || p.isVariadic || p.isKwargs || bigT(p.sty) || !(k == K::I || k == K::F || k == K::B || k == K::S || isList(k) || uk)) unsup("cached function with a parameter of type " + (p.sty ? p.sty->str() : std::string("?")), line, col);
		}
		K r = kindOf(ret);
		if (!(r == K::I || r == K::F || r == K::B || r == K::S || r == K::N || (r == K::U && isScalarUnion(ret) && !hasMember(ret, TK::List) && !hasMember(ret, TK::Dict)))) unsup("cached function returning " + (ret ? ret->str() : std::string("?")), line, col);
	}
	// the memo table type for these parameters and result, and the code that wraps an already emitted body `inner` (the text of a function that returns R)
	std::string memoWrap(const std::vector<ParamSpec> &ps, K ret, TypeP retTy, const std::string &inner, const std::string &I, bool lam) {
		std::string keyT, key, R = ret == K::N ? "void" : cppK(ret, retTy), V = ret == K::N ? "char" : bigT(retTy) ? "ys::Num" : R;
		for (size_t i = 0; i < ps.size(); i++) {
			K k = kindOf(ps[i].sty);
			bool boxedP = k == K::S && (lam || boxedNames.count(ps[i].name));
			keyT += (i ? ", " : "") + (isList(k) || k == K::U ? cppT(ps[i].sty) : std::string(k == K::I ? "long long" : k == K::F ? "double" : k == K::B ? "bool" : "std::string"));
			key += (i ? ", " : "") + std::string(boxedP ? "pi_" : "v_") + ps[i].name;
		}
		std::string o = I + "static ys::CallMemo<" + V + (keyT.empty() ? "" : ", ") + keyT + "> _memo;\n";
		o += I + "auto _key = std::make_tuple(" + key + ");\n";
		o += I + "if (const " + V + " *_hit = _memo.find(_key)) return " + (ret == K::N ? std::string() : bigT(retTy) ? "ys::num_I(*_hit)" : "*_hit") + ";\n";
		if (ret == K::N) return o + I + "[&]() -> void {\n" + inner + I + "}();\n" + I + "_memo.put(_key, 0);\n";
		o += I + R + " _r = [&]() -> " + R + " {\n" + inner + I + "}();\n";
		o += I + "_memo.put(_key, " + (bigT(retTy) ? "ys::Num(ys::clone(_r))" : "_r") + ");\n" + I + "return _r;\n";
		return o;
	}
	static bool plainParamElem(const FuncStmt *f, Expr *v) {
		if (v->type != ExprType::INDEX) return false;
		auto *ix = static_cast<IndexExpr *>(v);
		if (ix->base->type != ExprType::VAR || ix->index->type == ExprType::RANGE || ix->index->type == ExprType::SLICE) return false;
		for (auto &p : f->params) if (p.name == static_cast<VarExpr *>(ix->base)->name) {
			K k = kindOf(p.sty);
			return p.mode != CopyMode::REF && !p.isVariadic && !p.isKwargs && (k == K::LI || k == K::LF || k == K::LB) && !bigT(p.sty);
		}
		return false;
	}
	static bool returnsAtRef(const FuncStmt *f) {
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
	bool returnsMemberOrGlobal(FnInfo &fi) {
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
	void prepFn(FnInfo &fi) {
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
		if (fi.cls) { // methods: overrides with other result types, constructors (not probed)
			bool b = bigT(f->retSty);
			for (auto &p : f->params) b = b || bigT(p.sty);
			if (b) unsup("bigint in a method signature", f->line, f->col);
		}
		auto mut = mutatedNames(f->body);
		capBox = capBoxScan(f->body);
		for (size_t i = 0; i < f->params.size(); i++) {
			const ParamSpec &p = f->params[i];
			if (i) fi.params += ", ";
			std::string decl = paramDecl(p, mut, f->line, f->col);
			fi.params += decl;
			fi.cref.push_back(isCellKind(kindOf(p.sty)) && decl.compare(0, 6, "const ") == 0 && decl.find(" &v_") != std::string::npos);
			bool boxed = isCellKind(kindOf(p.sty)) && boxedNames.count(p.name) && p.mode != CopyMode::REF;
			fi.argNames.push_back((boxed || bigT(p.sty) || capBoxParam(p) ? "pi_" : "v_") + p.name);
		}
		capBox.clear();
	}
	// the VM keeps `self` alive for the whole call; a native method keeps it alive when the body can drop the last other reference to it
	// (it runs user code, or stores into an object or object-list place)
	// A method needs no guard when every call of its name has a receiver that something else holds for the whole call: a local variable that is never
	// passed as `@name` (the callee cannot reassign it), `self` (alive by the same argument one frame up), a super call, a fresh constructor result.
	// docs/strict-mode-log-s11.md. Off when the file imports strict modules (their calls were not scanned).
	std::set<std::string> constNames; // names declared `let const` anywhere: an in-place method on such a variable raises in the VM (ConstError), the native code would run it
	// the VM marks the inner lists / strings / objects of a const container const when the container is copied (a `let d = l`, an argument, a result, a list
	// literal that holds `l[0]`): a change through the copy raises ConstError. The native copy shares the cells and allows it. Not matched: refused (S15, n25)
	static bool cellType(TypeP t) {
		if (!t) return false;
		auto cell = [](TypeP a) { return a && (a->k == TK::List || a->k == TK::Dict || a->k == TK::Set || a->k == TK::Str || a->k == TK::Class || a->k == TK::Vector || a->k == TK::Union); };
		if (t->k == TK::List) return t->args.size() && cell(t->args[0]);
		if (t->k == TK::Dict) return t->args.size() > 1 && cell(t->args[1]);
		return false;
	}
	bool constCell(Expr *x) {
		if (!x) return false;
		if (x->type == ExprType::OWNERSHIP) return false;
		if (x->type == ExprType::VAR) return constNames.count(static_cast<VarExpr *>(x)->name) && cellType(x->sty);
		return false;
	}
	void checkConstAlias(const std::vector<Stmt *> &program) {
		if (constNames.empty()) return;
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
		auto chk = [&](Expr *x) { if (constCell(x)) bad(x); };
		auto scan = [&](const std::vector<Stmt *> &body) {
			visitStmts(body, [&](Stmt *st) {
				if (st->type == StmtType::LET) chk(static_cast<LetStmt *>(st)->value);
				else if (st->type == StmtType::ASSIGN) chk(static_cast<AssignStmt *>(st)->value);
				else if (st->type == StmtType::RETURN) chk(static_cast<ReturnStmt *>(st)->value);
			}, [&](Expr *x) {
				if (x->type == ExprType::CALL) {
					const std::string &n = static_cast<CallExpr *>(x)->name;
					if (n != "println" && n != "print" && n != "len" && n != "length" && n != "typeof" && n != "str")
						for (Expr *a : static_cast<CallExpr *>(x)->args) chk(a);
				} else if (x->type == ExprType::METHOD_CALL) {
					for (Expr *a : static_cast<MethodCallExpr *>(x)->args) chk(a);
				} else if (x->type == ExprType::LIST) {
					for (Expr *a : static_cast<ListExpr *>(x)->elements) {
						chk(a);
						if (a->type == ExprType::INDEX && constCell(static_cast<IndexExpr *>(a)->base)) bad(a);
					}
				}
			});
		};
		scan(program);
		for (FuncStmt *f : all) scan(f->body);
	}
	void computeConsts(const std::vector<Stmt *> &program) {
		auto scan = [&](const std::vector<Stmt *> &body) { visitStmts(body, [&](Stmt *st) { if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->isConst) constNames.insert(static_cast<LetStmt *>(st)->name); }, [](Expr *) {}); };
		scan(program);
		for (Stmt *st : program) {
			if (st->type == StmtType::FUNC) scan(static_cast<FuncStmt *>(st)->body);
			else if (st->type == StmtType::CLASS) {
				auto *c = static_cast<ClassStmt *>(st);
				for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody})
					for (Stmt *ms : *body) if (ms->type == StmtType::FUNC) scan(static_cast<FuncStmt *>(ms)->body);
			}
		}
	}
	// isConst(x) / isLocked(x) of a plain name (S13): answered at compile time when the name is bound exactly once in the whole program by a `let`, a parameter or a
	// loop variable. Measured on the VM (docs/strict-mode-log-s13.md): isConst is `let const`; isLocked is `:=` (also with const) or a parameter; a loop variable is neither.
	struct BindInfo { int n = 0; bool isConst = false, locked = false, odd = false; };
	std::map<std::string, BindInfo> binds;
	bool anyLambda = false;
	void computeBinds(const std::vector<Stmt *> &program) {
		auto add = [&](const std::string &nm, bool c, bool l, bool odd) { auto &b = binds[nm]; b.n++; b.isConst = c; b.locked = l; if (odd) b.odd = true; };
		auto scan = [&](const std::vector<Stmt *> &body) {
			visitStmts(body, [&](Stmt *st) {
				if (st->type == StmtType::LET) { auto *l = static_cast<LetStmt *>(st); add(l->name, l->isConst, l->isLocked, false); }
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
	bool keepOpt = false;
	std::set<std::string> unsafeKeep;
	// names of functions / methods whose result is, somewhere, kept as the value of a variable, a list element, a receiver ...: a result that is
	// the very string or list of a list (`return xs[0]`) would then be shared there by the VM. A result that is only passed on, printed or combined is a copy.
	std::set<std::string> riskyResults;
	// generics v5 (5a): a returned value the VM shares with a list (an element of a list of cells, a variable held in a cell, the shared result of another twin)
	bool twinShared(Expr *rv) {
		if (!rv) return false;
		if (rv->type == ExprType::INDEX) { auto *ix = static_cast<IndexExpr *>(rv); return ix->index->type != ExprType::RANGE && ix->index->type != ExprType::SLICE && ix->base->sty && kindOf(ix->base->sty) == K::G; }
		if (rv->type == ExprType::VAR) return boxedNames.count(static_cast<VarExpr *>(rv)->name) > 0;
		if (rv->type == ExprType::CALL && rv->res && rv->res->kind == Resolved::UserFunction) { auto it = fns.find(rv->res->decl); return it != fns.end() && it->second.cellTwin; }
		return false;
	}
	// the call expression `e` when it calls a function that has a cell twin
	CallExpr *twinCallOf(Expr *e) {
		if (!e || e->type != ExprType::CALL || !e->res || e->res->kind != Resolved::UserFunction) return nullptr;
		auto it = fns.find(e->res->decl);
		return it != fns.end() && it->second.cellTwin ? static_cast<CallExpr *>(e) : nullptr;
	}
	// the C++ call of the cell twin of `c`'s function (a ys::Cp<T>): the same argument binding as the value call, another name
	std::string twinCell(CallExpr *c) {
		FnInfo &fi = fns[c->res->decl];
		if (c->callee || rebound.count(fi.f->name)) unsup("a generic call whose result the VM shares, through a function value", c->line, c->col);
		for (size_t i = 0; i < c->modes.size() && i < c->args.size(); i++) if (c->modes[i] != CopyMode::SHALLOW) unsup("a generic call whose result the VM shares, with an @ or $ argument", c->line, c->col);
		for (auto *a : c->args) if (a->type == ExprType::SPREAD) unsup("a generic call whose result the VM shares, with a spread argument", c->line, c->col);
		for (size_t i = 0; i < c->args.size() && i < fi.f->params.size(); i++) if (fi.f->params[i].mode == CopyMode::REF) unsup("a generic call whose result the VM shares, with a reference parameter", c->line, c->col);
		return bindCall(fi, c->args, c->line, c->col, "", fi.cpp + "__cell", fi.ret).c;
	}
	// `body` emits an expression whose receiver / base is the twin call held in `slot`: the call is made once, its cell is held for the expression and the receiver is a name for the element itself
	template <class F> Em withTwinRecv(Expr *&slot, F body) {
		CallExpr *tc = twinCallOf(slot);
		if (!tc) return body();
		std::string cell = twinCell(tc), cn = tmp(), nm = "__tw" + std::to_string(++uniq);
		K tk = kindOf(tc->sty);
		if (!(isList(tk) || tk == K::G || tk == K::S)) unsup("a generic call whose result the VM shares, of this type", tc->line, tc->col);
		push();
		std::string vc = declare(nm, tk, false, tc->line, tc->col, tc->sty).cpp;
		auto *v = new VarExpr(nm);
		v->sty = tc->sty; v->line = tc->line; v->col = tc->col;
		Expr *saved = slot;
		slot = v;
		Em r;
		try { r = body(); } catch (...) { slot = saved; pop(); throw; }
		slot = saved;
		pop();
		r.c = "\001 auto " + cn + " = " + cell + "; auto &" + vc + " = *" + cn + "; " + r.c + "; })";
		return r;
	}
	std::set<const Expr *> twinOk; // twin calls whose position keeps no sharing (a value copy is what the VM gives there too)
	std::set<const Expr *> twinKept; // twin calls in a position that keeps the very object (a list element, an operand of and / or, a stored value ...): only the sites that take the cell may emit them
	bool allRisky = false;
	void computeRisky(const std::vector<Stmt *> &program) {
		allRisky = !mods.empty();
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
		auto keep = [&](Expr *e) { if (e && e->type == ExprType::CALL) twinKept.insert(e); mark(e); }; // a position that keeps the very object (a receiver, an index base and a field owner are handled where they are emitted)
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
			case ExprType::TERNARY: keep(static_cast<TernaryExpr *>(x)->trueBranch); keep(static_cast<TernaryExpr *>(x)->falseBranch); break;
			case ExprType::COMPREHENSION: keep(static_cast<CompExpr *>(x)->expression); break;
			case ExprType::BINARY: { auto *b = static_cast<BinExpr *>(x); bool lg = b->op == TokenType::AND || b->op == TokenType::OR; if (lg) { keep(b->left); keep(b->right); } else { mark(b->left); mark(b->right); } break; } // `and` / `or` yield an operand itself
			default: break;
			}
		});
	}
	void computeKeepOpt(const std::vector<Stmt *> &program) {
		keepOpt = mods.empty();
		if (!keepOpt) return;
		std::set<std::string> globalNames, refVars;
		std::vector<FuncStmt *> all;
		for (Stmt *st : program) {
			if (st->type == StmtType::LET) globalNames.insert(static_cast<LetStmt *>(st)->name);
			else if (st->type == StmtType::MULTI_LET) for (auto &n : static_cast<MultiLetStmt *>(st)->names) globalNames.insert(n);
			else if (st->type == StmtType::FUNC) all.push_back(static_cast<FuncStmt *>(st));
			else if (st->type == StmtType::CLASS) {
				auto *c = static_cast<ClassStmt *>(st);
				for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody})
					for (Stmt *ms : *body) if (ms->type == StmtType::FUNC) all.push_back(static_cast<FuncStmt *>(ms));
			}
		}
		for (FuncStmt *f : all) {
			for (auto &p : f->params) if (p.mode == CopyMode::REF) refVars.insert(p.name);
			visitStmts(f->body, [&](Stmt *st) { if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->value && static_cast<LetStmt *>(st)->value->type == ExprType::OWNERSHIP) refVars.insert(static_cast<LetStmt *>(st)->name); }, [&](Expr *x) {
				auto name = [&](Expr *e) {
					if (e && e->type == ExprType::OWNERSHIP) e = static_cast<OwnershipExpr *>(e)->expr;
					if (e && e->type == ExprType::VAR) refVars.insert(static_cast<VarExpr *>(e)->name);
				};
				if (x->type == ExprType::OWNERSHIP) name(x);
				const std::vector<Expr *> *args = nullptr;
				if (x->type == ExprType::CALL && x->res && x->res->decl) args = &static_cast<CallExpr *>(x)->args;
				else if (x->type == ExprType::METHOD_CALL && x->res && x->res->decl) args = &static_cast<MethodCallExpr *>(x)->args;
				if (args)
					for (size_t i = 0; i < args->size() && i < x->res->decl->params.size(); i++)
						if (x->res->decl->params[i].mode == CopyMode::REF) name((*args)[i]);
			});
		}
		for (FuncStmt *f : all)
			visitStmts(f->body, [&](Stmt *st) { if (st->type == StmtType::FOR_EACH) for (bool b : static_cast<ForEachStmt *>(st)->isRef) if (b) keepOpt = false; }, [&](Expr *x) {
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
	// ---------------------------------------------------------------------------------------------- handle-pure functions, borrowed handles
	// A function is handle-pure when nothing it runs can change which objects exist or what an object place holds: no store into an object place (a scalar field
	// or element store is fine), no object created, no user hook run (operators and printing on objects, `$`, constructors), and every call it makes goes to a
	// handle-pure function (per method NAME: an override is another function of that name). While such a function runs the object graph is frozen, so an
	// object reachable from `self` (or from a parameter nobody reassigns) stays alive for the whole call: a local that only walks that graph (`cur = cur.next`)
	// can be a raw pointer instead of a counted handle, and the function needs no keep-alive guard.
	const std::vector<Stmt *> *progPtr = nullptr;
	std::set<const FuncStmt *> pureFns;
	std::set<std::string> pureMethodNames;
	bool pureDone = false;
	std::set<std::string> pGlobals;
	std::map<std::string, std::vector<const FuncStmt *>> pByName;
	std::function<bool(Expr *, const FuncStmt *)> pExprOk;
	std::function<bool(const std::vector<Stmt *> &, const FuncStmt *, const std::set<std::string> &)> pBlockOk;
	static bool isPlainCls(const SType *t) { return t && classOfType(t) && kindOf(t) == K::O; }
	std::set<std::string> borrowSet; // the locals of the function being emitted that are raw pointers
	static bool scalarKind(K k) { return k == K::I || k == K::F || k == K::B || k == K::S || k == K::FX; }
	static bool scalarListKind(K k) { return k == K::LI || k == K::LF || k == K::LB; }
	void computePure() {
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
			auto &globalNames = pGlobals;
			auto &byName = pByName;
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
				return x->expr->type == ExprType::VAR && x->expr->sty && scalarKind(kindOf(x->expr->sty)) && !globalNames.count(static_cast<VarExpr *>(x->expr)->name);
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
				return c->res->kind == Resolved::UserFunction && c->res->decl && pureFns.count(c->res->decl);
			}
			case ExprType::METHOD_CALL: {
				auto *m = static_cast<MethodCallExpr *>(e);
				if (!m->res || !m->res->decl || !isPlainCls(m->object->sty) || !exprOk(m->object, self)) return false;
				for (auto *a : m->args) if (!exprOk(a, self)) return false;
				if (m->res->kind == Resolved::SuperCall) return pureFns.count(m->res->decl) > 0;
				if (m->res->kind != Resolved::Method) return false;
				auto it = byName.find(m->method);
				if (it == byName.end()) return false;
				for (const FuncStmt *g : it->second) if (!pureFns.count(g)) return false;
				return true;
			}
			default: return false;
			}
		};
		pBlockOk = [this](const std::vector<Stmt *> &body, const FuncStmt *self, const std::set<std::string> &refParams) -> bool {
			auto &globalNames = pGlobals;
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
						if (n == "self" || globalNames.count(n) || refParams.count(n)) return false;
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
	// ---------------------------------------------------------------------------------------------- escape analysis 1 (docs/longtail.md "Escape analysis 1")
	// A local `let c := C(args)` that provably never leaves its function lives on the C++ stack (no allocation, no count traffic; the variable is a raw pointer to it).
	// The rule is syntactic: every mention of `c` is `c.field` (a scalar, string or object field, read or written) or `c.m(...)` where m returns a scalar and lets
	// `self` escape nowhere (same rule, checked in m's body); `c` is declared once and never rebound; the class has no inheritance, no `__` method but the constructor
	// (no __destruct__, __copy__, __clone__, __display__...), is not an error class, and the file has no cycle collector. Anything else keeps the heap object.
	std::set<std::string> stackSet; // the locals of the function being emitted that are stack objects
	bool escMentions(Expr *e, const std::string &n) { // total: an unknown or unwalked node counts as a mention
		bool hit = false;
		std::function<void(Expr *)> go = [&](Expr *x) {
			if (!x || hit) return;
			if (x->type == ExprType::LAMBDA) { hit = true; return; }
			if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == n) { hit = true; return; }
			if (x->type == ExprType::CALL && static_cast<CallExpr *>(x)->name == n) { hit = true; return; }
			switch (x->type) {
			case ExprType::SET: for (auto *p : static_cast<SetExpr *>(x)->elements) go(p); return;
			case ExprType::TUPLE: for (auto *p : static_cast<TupleExpr *>(x)->elements) go(p); return;
			case ExprType::VECTOR: for (auto *p : static_cast<VectorExpr *>(x)->elements) go(p); return;
			case ExprType::DICT: for (auto &kv : static_cast<DictExpr *>(x)->items) { go(kv.first); go(kv.second); } return;
			case ExprType::SPREAD: go(static_cast<SpreadExpr *>(x)->expr); return;
			default: kids(x, go); return;
			}
		};
		go(e);
		return hit;
	}
	static Expr *escRoot(Expr *e) {
		while (e && (e->type == ExprType::GET || e->type == ExprType::INDEX)) e = e->type == ExprType::GET ? static_cast<GetExpr *>(e)->object : static_cast<IndexExpr *>(e)->base;
		return e;
	}
	static bool escValueKind(K k) { return k == K::I || k == K::F || k == K::B || k == K::S || k == K::O; }
	// every use of the name n (a stack candidate, or `self` inside a method) in body keeps the object where it is. self: method mode (`self`)
	bool escBodyOk(const std::vector<Stmt *> &body, const std::string &n, bool selfMode, const Stmt *decl, std::set<const FuncStmt *> &seen) {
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
	bool escSelfSafe(const FuncStmt *f, std::set<const FuncStmt *> &seen) { // the body lets `self` go nowhere (a cycle of calls is assumed safe: it only adds uses that are checked once)
		if (seen.count(f)) return true;
		seen.insert(f);
		if (!f || f->hasCaptures || f->isCached || !f->captures.empty()) return false;
		for (auto &p : f->params) if (p.name == "self" || (p.defaultValue && escMentions(p.defaultValue, "self"))) return false;
		return escBodyOk(f->body, "self", true, nullptr, seen);
	}
	// the stack candidates of function f
	std::set<std::string> stackObjects(FuncStmt *f) {
		std::set<std::string> res;
		if (!proofsOn || gcOn || !mods.empty() || !copyClasses.empty() || f->hasCaptures || !f->captures.empty()) return res;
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
			if (C.fam || C.par || !C.parents.empty() || C.mro.size() != 1 || isErrC(&C) || !C.errRoot.empty() || !C.decl) return;
			for (FuncStmt *m : C.methods) if (m->name.compare(0, 2, "__") == 0 && m->name != "__construct__") return;
			if (!C.statics.empty()) return;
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
	// the name n is used in body only as the object of a field read or a method call, or against None (never stored, passed on or assigned)
	bool onlyWalkUses(const std::vector<Stmt *> &body, const std::string &n) {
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
	std::set<std::string> borrowNames(FuncStmt *f, FnInfo &fi) {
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
			if (declared[kv.first] != 1 || l->isConst || !l->sty || kindOf(l->sty) != K::O || cppT(l->sty).compare(0, 8, "ys::op<C") != 0) continue;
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
	bool needsKeep(FuncStmt *f) {
		if (pureFns.count(f)) return false; // nothing it runs can drop a reference
		if (f->name == "__destruct__") return false; // it runs from the C++ destructor: a handle to `this` made there must not own it
		if (keepOpt && f->name.compare(0, 2, "__") != 0 && !unsafeKeep.count(f->name)) return false;
		bool r = false;
		auto objPlace = [&](Expr *t) { return t && t->sty && (kindOf(t->sty) == K::O || kindOf(t->sty) == K::LO); };
		visitStmts(f->body, [&](Stmt *st) {
			if (st->type == StmtType::ASSIGN && objPlace(static_cast<AssignStmt *>(st)->target)) r = true;
			if (st->type == StmtType::MULTI_ASSIGN) for (auto *t : static_cast<MultiAssignStmt *>(st)->targets) if (objPlace(t)) r = true;
			if (st->type == StmtType::ASSIGN) {
				Expr *t = static_cast<AssignStmt *>(st)->target;
				if (t->type == ExprType::INDEX && static_cast<IndexExpr *>(t)->base->sty && kindOf(static_cast<IndexExpr *>(t)->base->sty) == K::LO) r = true;
			}
		}, [&](Expr *x) {
			if (x->res && (x->res->kind == Resolved::Method || x->res->kind == Resolved::SuperCall || x->res->kind == Resolved::UserFunction || x->res->kind == Resolved::ImportedFunction || x->res->kind == Resolved::Constructor || x->res->kind == Resolved::Magic || x->res->kind == Resolved::MagicReverse)) r = true;
			if (x->type == ExprType::METHOD_CALL) {
				auto *m = static_cast<MethodCallExpr *>(x);
				if (m->object->sty && kindOf(m->object->sty) == K::LO) r = true;
			}
		});
		return r;
	}
	bool hasCalls(FuncStmt *f) {
		bool calls = false;
		visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) {
			if ((x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL) && (!x->res || x->res->kind != Resolved::Builtin)) {
				if (!x->res || (x->res->kind != Resolved::BuiltinMethod && x->res->kind != Resolved::ModuleFunction)) calls = true;
			}
		});
		return calls;
	}

	// renames the top-level variable `n` of module m (its declaration and every read / write in the module) to `n__ymod<id>`. Refused when the name is also a
	// binder (parameter, loop variable, nested let, catch variable, comprehension variable), is called, appears in a lambda, or is imported from the module.
	void renameModuleVar(ModInfo &m, const std::string n, const std::vector<Stmt *> &fileProg, bool allowImport = false) {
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

	std::set<AssignStmt *> topRebind; // LT3: assignments that stand for a top-level `let` of a name the file already declared
	bool run(const std::vector<Stmt *> &program0, const std::string &script, std::string &cpp) {
		gUserClasses.clear();
		gClassParents.clear();
		gEnumKind.clear();
		gMonoDisplay.clear();
		for (Stmt *t : program0) {
			if (t && t->type == StmtType::CLASS) // the method instances of a generic method (`map_str`) are shown as the method the program wrote (`map`)
				for (auto *body : {&static_cast<ClassStmt *>(t)->publicBody, &static_cast<ClassStmt *>(t)->privateBody, &static_cast<ClassStmt *>(t)->protectedBody})
					for (Stmt *m : *body)
						if (m && m->type == StmtType::FUNC && !static_cast<FuncStmt *>(m)->genericOrigin.empty()) gMonoDisplay[static_cast<FuncStmt *>(m)->name] = static_cast<FuncStmt *>(m)->genericOrigin;
			if (t && t->type == StmtType::CLASS && !static_cast<ClassStmt *>(t)->genericOrigin.empty()) gMonoDisplay[static_cast<ClassStmt *>(t)->name] = static_cast<ClassStmt *>(t)->genericOrigin;
			if (t && t->type == StmtType::FUNC && !static_cast<FuncStmt *>(t)->genericOrigin.empty()) gMonoDisplay[static_cast<FuncStmt *>(t)->name] = static_cast<FuncStmt *>(t)->genericOrigin;
		}
		ffiPrepare(program0);
		push(); // globals
		{ // LT3: a top-level `let g : int = 6` after `let g : int = 5` of the file is the same name bound again (the functions read the latest value): an assignment, when both are plain scalars of one type
			std::map<std::string, LetStmt *> firstLet;
			auto &p0 = const_cast<std::vector<Stmt *> &>(program0);
			for (size_t i = 0; i < p0.size(); i++) {
				if (p0[i]->type != StmtType::LET) continue;
				auto *l = static_cast<LetStmt *>(p0[i]);
				auto it = firstLet.find(l->name);
				if (it == firstLet.end()) { firstLet[l->name] = l; continue; }
				LetStmt *f = it->second;
				K k = kindOf(l->sty);
				if (l->isConst || f->isConst || !l->value || !l->sty || !f->sty || l->asNarrow || f->asNarrow || l->sty->str() != f->sty->str() || !(k == K::I || k == K::F || k == K::B || k == K::S) || bigT(l->sty) || l->isLocked != f->isLocked || (l->spec != nullptr) != (f->spec != nullptr)) continue;
				auto *tv = new VarExpr(l->name);
				tv->sty = l->sty; tv->line = l->line; tv->col = l->col;
				auto *as = new AssignStmt(tv, TokenType::ASSIGN, l->value);
				as->line = l->line; as->col = l->col;
				p0[i] = as;
				topRebind.insert(as);
			}
		}
		loadModules(program0, 0, 0);
		if (!cycHit && !badHit) { // a method named __parents__: the VM refuses it when the class is defined, before main runs
			auto plain = [](const std::vector<Stmt *> &ss) { for (Stmt *x : ss) if (x->type != StmtType::IMPORT && x->type != StmtType::FUNC && x->type != StmtType::CLASS) return false; return true; };
			for (Stmt *st : program0) {
				if (st->type != StmtType::CLASS) continue;
				auto *c = static_cast<ClassStmt *>(st);
				for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody})
					for (Stmt *m : *body)
						if (m->type == StmtType::FUNC && static_cast<FuncStmt *>(m)->name == "__parents__") {
							if (!plain(program0) || !mods.empty()) unsup("a method named __parents__ in a program whose files run statements first", m->line, m->col);
							cpp = "// Auto generated by y-- strict native backend (reserved method name)\n#include \"ylang/strict_rt.hpp\"\n\nstatic void y_top() { ys::raise(\"NameError\", " + quote("'__parents__' is a reserved name (it reads the class's reflection property) and cannot be a method of '" + c->name + "'") + ", " + std::to_string(c->line) + ", 0); }\nint main(int argc, char* argv[]) { ys::g_argc = argc; ys::g_argv = argv; return ys::run_main(" + quote(script + ".ymm") + ", y_top); }\n";
							return true;
						}
			}
		}
		if (badHit && !cycHit) { // the imports before it ran fine and the file does not parse: the program is the error
			auto plain = [](const std::vector<Stmt *> &ss) { for (Stmt *x : ss) if (x->type != StmtType::IMPORT && x->type != StmtType::FUNC && x->type != StmtType::CLASS) return false; return true; };
			bool ok = plain(program0);
			for (auto &m : mods) ok = ok && plain(m.program);
			if (!ok) unsup("import of " + badLib + " (a file that does not parse) in a program whose files run statements first", badLine, badCol);
			cpp = "// Auto generated by y-- strict native backend (import of a file with a syntax error)\n#include \"ylang/strict_rt.hpp\"\n\nstatic void y_top() { ys::import_syntax_error(" + quote(badHit->file) + ", " + quote(badHit->source) + ", " + std::to_string(badLine) + ", " + std::to_string(badCol) + "); }\nint main(int argc, char* argv[]) { ys::g_argc = argc; ys::g_argv = argv; return ys::run_main(" + quote(script + ".ymm") + ", y_top); }\n";
			return true;
		}
		if (badHit) unsup("import of " + badLib + " (a file that does not parse) together with a cycle", badLine, badCol);
		if (cycHit) { // nothing but declarations ran before the cycle: the program is the error
			auto plain = [](const std::vector<Stmt *> &ss) { for (Stmt *x : ss) if (x->type != StmtType::IMPORT && x->type != StmtType::FUNC && x->type != StmtType::CLASS) return false; return true; };
			bool ok = plain(program0);
			for (auto &m : mods) ok = ok && plain(m.program);
			if (!ok) unsup("circular import in a program whose files run statements before the cycle", cycLine, cycCol);
			cpp = "// Auto generated by y-- strict native backend (circular import)\n#include \"ylang/strict_rt.hpp\"\n\nstatic void y_top() { ys::raise(\"CircularImportError\", " + quote("Circular import detected: " + cycLib) + ", " + std::to_string(cycLine) + ", " + std::to_string(cycCol) + "); }\nint main(int argc, char* argv[]) { ys::g_argc = argc; ys::g_argv = argv; return ys::run_main(" + quote(script + ".ymm") + ", y_top); }\n";
			return true;
		}
		{ // the VM binds an imported variable to a COPY of its value taken at import time: the module keeps its own (renamed `name__ymod<id>`), the file gets `let name : T = name__ymod<id>` after the import
			auto &p0 = const_cast<std::vector<Stmt *> &>(program0);
			std::map<std::string, int> impCount; // imports of each module, in any scope, by the file and the modules
			auto cnt = [&](const std::vector<Stmt *> &prog) {
				auto sf = [&](Stmt *x) { if (x->type == StmtType::IMPORT) impCount[static_cast<ImportStmt *>(x)->libName]++; };
				for (Stmt *st : prog) {
					if (st->type == StmtType::IMPORT) sf(st);
					else if (st->type == StmtType::FUNC) visitStmts(static_cast<FuncStmt *>(st)->body, sf, [](Expr *) {});
					else if (st->type == StmtType::CLASS) {
						auto *c = static_cast<ClassStmt *>(st);
						for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody}) for (Stmt *ms : *body) if (ms->type == StmtType::FUNC) visitStmts(static_cast<FuncStmt *>(ms)->body, sf, [](Expr *) {});
					}
				}
			};
			cnt(program0);
			for (auto &o : mods) cnt(o.program);
			std::set<std::string> declared;
			for (Stmt *st : program0) {
				if (st->type == StmtType::LET) declared.insert(static_cast<LetStmt *>(st)->name);
				else if (st->type == StmtType::MULTI_LET) for (auto &n : static_cast<MultiLetStmt *>(st)->names) declared.insert(n);
				else if (st->type == StmtType::FUNC) declared.insert(static_cast<FuncStmt *>(st)->name);
				else if (st->type == StmtType::CLASS) declared.insert(static_cast<ClassStmt *>(st)->name);
			}
			for (size_t i = 0; i < p0.size(); i++) {
				if (p0[i]->type != StmtType::IMPORT) continue;
				auto *im = static_cast<ImportStmt *>(p0[i]);
				auto mi = modId.find(im->libName);
				if (mi == modId.end() || mi->second < 0 || impCount[im->libName] != 1) continue;
				ModInfo &m = mods[mi->second];
				std::set<std::string> names(im->symbols.begin(), im->symbols.end());
				bool star = names.count("*") > 0;
				std::vector<Stmt *> adds;
				std::vector<LetStmt *> vars;
				for (Stmt *st : m.program) {
					if (st->type != StmtType::LET) continue;
					auto *l = static_cast<LetStmt *>(st);
					if (l->isConst || !(star || names.count(l->name))) continue;
					K k = kindOf(l->sty);
					if (!(k == K::I || k == K::F || k == K::B || k == K::S) || bigT(l->sty) || declared.count(l->name)) continue; // another shape stays refused by fileImport
					vars.push_back(l);
				}
				for (LetStmt *l : vars) {
					const std::string n = l->name;
					renameModuleVar(m, n, program0, true);
					auto *ve = new VarExpr(l->name);
					ve->sty = l->sty; ve->line = im->line; ve->col = im->col;
					auto *nl = new LetStmt(n, ve, false, l->isLocked, l->access);
					nl->spec = l->spec; nl->sty = l->sty; nl->line = im->line; nl->col = im->col;
					adds.push_back(nl);
					splitVars.insert(l);
				}
				p0.insert(p0.begin() + i + 1, adds.begin(), adds.end());
				i += adds.size();
			}
		}
		std::vector<Stmt *> program = program0; // the file's statements, then every module's: one C++ unit
		{
			std::set<std::string> seen;
			auto note = [&](const std::string &n, Stmt *st) { if (!seen.insert(n).second) unsup("name '" + n + "' declared by the file and a module (or two modules)", st->line, st->col); };
			for (Stmt *st : program0) {
				if (st->type == StmtType::CLASS) note(static_cast<ClassStmt *>(st)->name, st);
				else if (st->type == StmtType::LET) note(static_cast<LetStmt *>(st)->name, st);
				else if (st->type == StmtType::MULTI_LET) for (auto &n : static_cast<MultiLetStmt *>(st)->names) note(n, st);
			}
			for (auto &m : mods) {
				// LT2: a variable of the module that has the name of one of the file's (the VM keeps them apart): renamed inside the module, `name__ymod<id>`
				for (Stmt *st : m.program)
					if (st->type == StmtType::LET && seen.count(static_cast<LetStmt *>(st)->name)) renameModuleVar(m, static_cast<LetStmt *>(st)->name, program0);
				for (Stmt *st : m.program) {
					if (st->type == StmtType::CLASS) note(static_cast<ClassStmt *>(st)->name, st);
					else if (st->type == StmtType::LET) note(static_cast<LetStmt *>(st)->name, st);
					else if (st->type == StmtType::MULTI_LET) for (auto &n : static_cast<MultiLetStmt *>(st)->names) note(n, st);
					else if (st->type == StmtType::FUNC && static_cast<FuncStmt *>(st)->name == "main") unsup("module with a main function", st->line, st->col);
					program.push_back(st);
					std::string base = std::filesystem::path(m.path).filename().string();
					if (st->type == StmtType::FUNC) funcFile[static_cast<FuncStmt *>(st)] = base;
					else if (st->type == StmtType::CLASS) {
						auto *c = static_cast<ClassStmt *>(st);
						for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody})
							for (Stmt *ms : *body) if (ms->type == StmtType::FUNC) funcFile[static_cast<FuncStmt *>(ms)] = base;
					}
				}
			}
		}
		collectClasses(program);
		computeBoxed(program);
		computeTO(program);
		computeSO(program);
		computeKeepOpt(program);
		progPtr = &program;
		computeRisky(program);
		computeConsts(program);
		checkConstAlias(program);
		computeBinds(program);
		std::vector<FuncStmt *> funcs;
		for (Stmt *s : program) {
			if (s->type == StmtType::FUNC) funcs.push_back(static_cast<FuncStmt *>(s));
		}
		hoistNested(program, funcs);
		{ // LT2: function rebinding
			std::map<std::string, int> fcount;
			for (FuncStmt *f : funcs) fcount[f->name]++;
			std::set<std::string> cand;
			auto scanA = [&](const std::vector<Stmt *> &body) {
				visitStmts(body, [&](Stmt *st) {
					if (st->type != StmtType::ASSIGN) return;
					auto *as = static_cast<AssignStmt *>(st);
					if (as->op == TokenType::ASSIGN && as->target->type == ExprType::VAR && as->target->sty && as->target->sty->k == TK::Func && fcount.count(static_cast<VarExpr *>(as->target)->name)) cand.insert(static_cast<VarExpr *>(as->target)->name);
				}, [](Expr *) {});
			};
			for (FuncStmt *f : funcs) scanA(f->body);
			for (CInfo *ci : classOrder) for (FuncStmt *f : ci->methods) scanA(f->body);
			for (Stmt *st : program) // a top-level assignment: the VM runs it before later definitions exist
				if (st->type != StmtType::FUNC && st->type != StmtType::CLASS)
					visitStmt(st, [&](Stmt *x) { if (x->type == StmtType::ASSIGN && static_cast<AssignStmt *>(x)->target->type == ExprType::VAR) cand.erase(static_cast<VarExpr *>(static_cast<AssignStmt *>(x)->target)->name); }, [](Expr *) {});
			for (const std::string &n : cand) {
				FuncStmt *fd = nullptr;
				for (FuncStmt *f : funcs) if (f->name == n) fd = f;
				bool ok = fcount[n] == 1 && fd && !fd->isCached && fd->sty && kindOf(fd->sty) == K::FN;
				auto plain = [&](TypeP t) { K k = kindOf(t); return (k == K::I || k == K::F || k == K::B || k == K::S) && !bigT(t); };
				if (ok) for (auto &p : fd->params) if (p.mode == CopyMode::REF || p.isVariadic || p.isKwargs || p.defaultValue || !plain(p.sty)) ok = false;
				if (ok && !(plain(fd->retSty) || kindOf(fd->retSty) == K::N)) ok = false;
				if (ok) rebound.insert(n);
			}
		}
		{
			auto scanW = [&](const std::vector<Stmt *> &body) {
				visitStmts(body, [&](Stmt *st) {
					if (st->type == StmtType::TRY) for (auto &c : static_cast<TryStmt *>(st)->catches) { if (c.types.empty()) catchNames.insert("Error"); for (auto &n : c.types) catchNames.insert(n); }
					if (st->type != StmtType::THROW) return;
					auto *t = static_cast<ThrowStmt *>(st);
					if (!t->errorType.empty() ? isWarnName(t->errorType) : (t->message && t->message->sty && classOfType(t->message->sty) && isWarnName(classOfType(t->message->sty)->name))) anyWarnThrow = true;
				}, [](Expr *) {});
			};
			scanW(program);
			for (CInfo *ci : classOrder) for (FuncStmt *f : ci->methods) scanW(f->body);
			for (FuncStmt *f : funcs) scanW(f->body);
		}
		checkDestructors(program, funcs);
		checkHooks(program, funcs);
		checkRefHooks(program, funcs);
		// S15 n23 / n24: the VM defines the top level in order. A function used as a value before its `define` is a NameError there; a name imported from a library and then
		// defined by the file is a type-lock error. Neither is matched.
		{
			std::map<std::string, int> defLine;
			std::set<std::string> imported;
			for (Stmt *st : program) {
				if (st->type == StmtType::FUNC) defLine[static_cast<FuncStmt *>(st)->name] = st->line;
				else if (st->type == StmtType::IMPORT && static_cast<ImportStmt *>(st)->libName.find(".ymm") == std::string::npos) for (auto &sy : static_cast<ImportStmt *>(st)->symbols) imported.insert(sy);
			}
			// the VM raises the type-lock error when the definition runs; only declarations came before, so the program is that error
			auto locked = [&](const std::string &n, Stmt *st) {
				bool plain = mods.empty();
				for (Stmt *x : program0) {
					if (x == st) break;
					if (x->type != StmtType::IMPORT && x->type != StmtType::FUNC && x->type != StmtType::CLASS) plain = false;
				}
				if (!plain) unsup("a name imported from a library and defined by the file", st->line, st->col);
				cpp = "// Auto generated by y-- strict native backend (a name imported from a library and defined by the file)\n#include \"ylang/strict_rt.hpp\"\n\nstatic void y_top() { ys::raise(\"RuntimeError\", " + quote("Type mismatch: variable '" + n + "' is type-locked.") + ", " + std::to_string(st->line) + ", " + std::to_string(st->col) + "); }\nint main(int argc, char* argv[]) { ys::g_argc = argc; ys::g_argv = argv; return ys::run_main(" + quote(script + ".ymm") + ", y_top); }\n";
				return true;
			};
			// 8G: a method defined twice with the same parameters in one class: the VM raises NameError when the class is defined; only declarations came before, so the program is that error
			for (Stmt *st : program) {
				if (st->type != StmtType::CLASS) continue;
				auto *cs = static_cast<ClassStmt *>(st);
				std::set<std::string> seenSig;
				for (auto *body : {&cs->publicBody, &cs->privateBody, &cs->protectedBody})
					for (Stmt *m : *body) {
						if (m->type != StmtType::FUNC) continue;
						auto *mf = static_cast<FuncStmt *>(m);
						if (mf->name == "__construct__" || seenSig.insert(sigKey(mf)).second) continue;
						bool plain = mods.empty();
						for (Stmt *x : program0) {
							if (x == st) break;
							if (x->type != StmtType::IMPORT && x->type != StmtType::FUNC && x->type != StmtType::CLASS) plain = false;
						}
						if (!plain) break;
						cpp = "// Auto generated by y-- strict native backend (a method defined twice in one class)\n#include \"ylang/strict_rt.hpp\"\n\nstatic void y_top() { ys::raise(\"NameError\", " + quote("Method '" + mf->name + "' of '" + cs->name + "' is already defined with the same parameters") + ", " + std::to_string(st->line) + ", " + std::to_string(st->col) + "); }\nint main(int argc, char* argv[]) { ys::g_argc = argc; ys::g_argv = argv; return ys::run_main(" + quote(script + ".ymm") + ", y_top); }\n";
						return true;
					}
			}
			for (Stmt *st : program) {
				if (st->type == StmtType::FUNC && imported.count(static_cast<FuncStmt *>(st)->name)) return locked(static_cast<FuncStmt *>(st)->name, st);
				if (st->type == StmtType::CLASS && imported.count(static_cast<ClassStmt *>(st)->name)) return locked(static_cast<ClassStmt *>(st)->name, st);
				if (st->type == StmtType::LET) {
					auto *l = static_cast<LetStmt *>(st);
					if (imported.count(l->name)) unsup("a name imported from a library and defined by the file", st->line, st->col);
					visit(l->value, [&](Expr *x) {
						if (x->type == ExprType::VAR && defLine.count(static_cast<VarExpr *>(x)->name) && defLine[static_cast<VarExpr *>(x)->name] > st->line) unsup("a function used as a value before its definition (the VM raises NameError)", x->line, x->col);
					});
				}
			}
		}
		std::map<std::string, int> counts;
		for (FuncStmt *f : funcs) {
			FnInfo fi;
			fi.f = f;
			fi.cpp = "f_" + f->name + "_" + std::to_string(counts[f->name]++);
			fi.ret = kindOf(f->retSty);
			if (fi.ret == K::VC || fi.ret == K::TL) unsup("vector or list-tuple result", f->line, f->col);
			fi.retTy = f->retSty;
			if (f->name == "main") {
				// S16: `main(args: list[...])`: the VM passes the list of the script's own arguments, empty when the program runs without any
				mainF = f;
				hasMain = true;
			}
			fi.leaf = !hasCalls(f);
			if (fi.ret == K::X || fi.ret == K::TO || objKeyed(f->retSty)) unsup("function result type " + (f->retSty ? f->retSty->str() : std::string("?")) + " of " + f->name, f->line, f->col);
			bool tinyDicts = fi.ret == K::D; // 8L: every `return` gives a dict literal of at most one entry: re-inserting its keys cannot change the order
			if (tinyDicts) visitStmts(f->body, [&](Stmt *st) { if (st->type == StmtType::RETURN) { Expr *v = static_cast<ReturnStmt *>(st)->value; if (!v || v->type != ExprType::DICT || static_cast<DictExpr *>(v)->items.size() > 1) tinyDicts = false; } }, [](Expr *) {});
			if (fi.ret == K::D && !tinyDicts) unsup("function returning a dict (the VM folds a call with constant arguments at compile time and the folded dict comes back with its keys re-inserted: another order)", f->line, f->col);
			prepFn(fi);
			fns[f] = fi;
		}
		// generics v5 (5a): an instance whose result the VM shares with a list gets a cell twin (a result that is another twin's result is shared too: repeat until nothing changes)
		for (bool again = true; again;) {
			again = false;
			for (FuncStmt *f : funcs) {
				FnInfo &fi = fns[f];
				if (fi.cellTwin || f->genericOrigin.empty() || !riskyResults.count(f->name) || !isCellKind(fi.ret) || bigT(f->retSty) || fi.retRef || fi.retFld || fi.retGlob || fi.retElem >= 0 || f->returnsRef || f->isCached || !f->ffiKey.empty()) continue;
				bool sh = false;
				visitStmts(f->body, [&](Stmt *st) { if (st->type == StmtType::RETURN && twinShared(static_cast<ReturnStmt *>(st)->value)) sh = true; }, [](Expr *) {});
				if (sh) { fi.cellTwin = true; again = true; }
			}
		}
		// methods and constructors
		std::map<std::string, std::vector<std::pair<CInfo *, FuncStmt *>>> bySig;
		for (CInfo *ci : classOrder) {
			int ctorIdx = 0;
			for (FuncStmt *f : ci->methods) {
				FnInfo fi;
				fi.f = f;
				fi.cls = ci;
				fi.isCtor = f->name == "__construct__";
				if (fi.isCtor) {
					fi.cpp = "ctor_" + std::to_string(ctorIdx++);
					fi.ret = K::N;
				} else {
					std::string k = sigKey(f);
					if (!sigIds.count(k)) { int n = (int)sigIds.size(); sigIds[k] = n; }
					fi.cpp = "m_" + f->name + "_" + std::to_string(sigIds[k]);
					fi.ret = kindOf(f->retSty);
			if (fi.ret == K::VC || fi.ret == K::TL) unsup("vector or list-tuple result", f->line, f->col);
					fi.retTy = f->retSty;
					if (fi.ret == K::X || fi.ret == K::TO || objKeyed(f->retSty)) unsup("method result type " + (f->retSty ? f->retSty->str() : std::string("?")), f->line, f->col);
					if (fi.ret == K::D && f->name != "__to_dict__") unsup("method returning a dict (see functions)", f->line, f->col);
					for (auto &prev : bySig[k]) if (prev.first == ci && prev.second->name == f->name) unsup("two methods named " + f->name + " with the same signature in one class (the VM keeps the last)", f->line, f->col);
					bySig[k].push_back({ci, f});
				}
				fi.leaf = !hasCalls(f);
				prepFn(fi);
				fns[f] = fi;
			}
		}
		for (CInfo *ci : classOrder) if (ci->fam) for (FuncStmt *f : ci->methods) if (!fns[f].isCtor) fns[f].isVirtual = true;
		for (auto &kv : bySig)
			for (auto &x : kv.second)
				for (auto &y : kv.second)
					if (x.first != y.first && (isAncestor(x.first, y.first) || isAncestor(y.first, x.first))) {
						fns[x.second].isVirtual = true;
						if (x.second->retSty != y.second->retSty) {
							auto numeric = [&](TypeP t) { K k = kindOf(t); return k == K::I || k == K::F || k == K::NM; };
							if (!numeric(x.second->retSty) || !numeric(y.second->retSty)) unsup("override of " + x.second->name + " with another result type", y.second->line, y.second->col);
							// LT2: a call through the ancestor narrows the result to the ancestor's declared type; an override that answers with another numeric kind (an `int` method overridden by a
							// `float` one) would reach that narrowing as the wrong kind: only an `int | float` ancestor can take both
							bool xa = isAncestor(x.first, y.first);
							TypeP anc = xa ? x.second->retSty : y.second->retSty, desc = xa ? y.second->retSty : x.second->retSty;
							if (kindOf(anc) != K::NM && kindOf(anc) != kindOf(desc)) unsup("override of " + x.second->name + " with a result of another numeric kind than the ancestor's", y.second->line, y.second->col);
							fns[x.second].wide = fns[y.second].wide = true;
						}
					}
		for (auto &kv : bySig) { // one C++ result type for every method of an override group
			bool any = false;
			for (auto &x : kv.second) any = any || fns[x.second].wide;
			if (any) for (auto &x : kv.second) fns[x.second].wide = true;
		}
		for (CInfo *ci : classOrder) {
			std::vector<FuncStmt *> cts = effectiveCtors(ci);
			if (cts.empty()) ci->factories[nullptr] = "new_" + ci->name + "_0";
			for (size_t i = 0; i < cts.size(); i++) ci->factories[cts[i]] = "new_" + ci->name + "_" + std::to_string(i);
		}
		std::string fwd, structs, classDefs;
		for (auto &m : mods) { // each module's top level becomes a function that runs once, when first imported
			std::string saved = top;
			top.clear();
			mainTop = &m.program; // 8L: the same order rules as the main file's initialisers (the module's top level runs when it is first imported)
			for (Stmt *s : m.program) topStmt(s);
			mainTop = nullptr;
			m.body = top;
			top = saved;
			protos += "static void ymod_" + std::to_string(m.id) + "();\n";
		}
		mainTop = &program0;
		for (Stmt *s : program0) topStmt(s);
		mainTop = nullptr;
		for (CInfo *ci : classOrder) emitClass(*ci, fwd, structs, classDefs); // after the globals are declared: a method reads them
		for (FuncStmt *f : funcs) emitFunc(fns[f]);
		for (size_t vi_ = 0; vi_ < pendingVariants.size(); vi_++) emitFunc(fns[pendingVariants[vi_]]);
		for (auto &m : mods) defs += "static void ymod_" + std::to_string(m.id) + "() {\n    static bool _done = false;\n    if (_done) return;\n    _done = true;\n" + m.body + "}\n";
		std::ostringstream o;
		o << "// Auto generated by y-- strict native backend (docs/strict-mode-log-s3.md, s5)\n" << (gFxRelease ? "#define YS_FX_RELEASE 1\n" : "") << "#include \"ylang/strict_rt.hpp\"\n" << (gUsesConc ? "#include \"ylang/strict_task.hpp\"\n" : "") << "\n";
		for (const std::string &n : rebound) {
			FuncStmt *fd = nullptr;
			for (FuncStmt *f : funcs) if (f->name == n) fd = f;
			auto *ve = new VarExpr(n);
			ve->sty = fd->sty;
			ve->line = fd->line; ve->col = fd->col;
			gfnDefs += "static " + cppT(fd->sty) + " gfn_" + n + " = " + namedFnValueRaw(n, ve).c + ";\n";
		}
		std::string cids;
		for (CInfo *ci : classOrder) cids += "inline const ys::ClassId ys_cid_" + ci->name + "{" + quote(dn(ci->name)) + ", [](const ys::Obj *o) { return dynamic_cast<const C_" + ci->name + " *>(o) != nullptr; }};\ninline const ys::ClassId *C_" + ci->name + "::ys_clsid() const { return &ys_cid_" + ci->name + "; }\n"; // LT8A
		o << fwd << structs << cids << globals << "\n" << protos << gfnDefs << "\n" << classDefs << defs << "\n";
		o << "static void y_top() {\n";
		if (!dynGlobals.empty() || !objGlobals.empty() || !dtorClasses.empty() || usesLibs) {
			o << "    struct _Free { ~_Free() {" << (dtorClasses.empty() && !usesLibs ? "" : " ys::run_exit_destructors();");
			for (auto &g : dynGlobals) o << " " << g << " = ys::mk(0);";
			for (auto &g : objGlobals) o << " " << g << " = {};";
			o << " } } _free;\n";
		}
		o << top;
		if (hasMain) o << mainCall(mainF, script + ".ymm");
		if (gUsesConc) o << "}\nint main(int argc, char* argv[]) { ys::g_argc = argc; ys::g_argv = argv; return ys::tk::run_main(" << quote(script + ".ymm") << ", y_top, " << quote(gTaskFlags + (mtUnsafeCode(o.str()) ? " mt-unsafe" : "")) << "); }\n";
		else o << "}\nint main(int argc, char* argv[]) { ys::g_argc = argc; ys::g_argv = argv; return ys::run_main(" << quote(script + ".ymm") << ", y_top); }\n";
		cpp = o.str();
		return true;
	}

	// __copy__ (ruling 3 of 2026-12-14): a plain binding of an object that something else holds runs the hook. Native: a `let`, a `=` to a variable, a by-value argument of a user function /
	// method / constructor and the loop variable of `for x in list` (ys::hk_held: always, the source is a variable, a field or an element; ys::hk_fresh: the result of a call, only when
	// something else holds it, the VM's use_count test). A binding anywhere else (a field or element store, append / insert / extend, `@`, `*args`, a lambda, a comprehension) is refused.
	// `__ref__` stays refused. A class with the hook is in no hierarchy.
	std::set<std::string> copyClasses;
	std::map<const Expr *, int> hookAt; // 1: ys::hk_held, 2: ys::hk_fresh
	bool hookedT(TypeP t) { const SType *c = t ? classOfType(t) : nullptr; return c && copyClasses.count(c->name); }
	bool hookMentions(TypeP t) { std::set<std::string> s; typeClasses(t, s); for (auto &n : s) if (copyClasses.count(n)) return true; return false; }
	// LT-B3: `__ref__` whose every `return` is `self`: `@x` is then the plain reference plus the hook's side effects, which run at each `@x`. The hook is called before the statement
	// `let r = @x` / `f(@x, pure args)` / `o.m(@x, pure args)` (the only places taken); `@x` anywhere else, or a hook that may return another object, is refused.
	std::map<Stmt *, std::vector<VarExpr *>> refHookStmts;
	std::set<Expr *> pendingRefs;
	bool refGeneral = false; // some `__ref__` may return another object: `let r = @x` then binds a reference to the variable when the hook returned x's object, else to the hook's result (a run-time choice)
	FuncStmt *refHookOf(const std::string &cls) {
		auto it = classes.find(cls);
		if (it == classes.end()) return nullptr;
		for (CInfo *x : it->second.mro)
			for (FuncStmt *f : x->methods) if (f->name == "__ref__") return f;
		return nullptr;
	}
	void checkRefHooks(const std::vector<Stmt *> &program, const std::vector<FuncStmt *> &funcs) {
		bool any = false;
		for (CInfo *ci : classOrder)
			for (FuncStmt *f : ci->methods)
				if (f->name == "__ref__") {
					any = true;
					if (!f->params.empty()) unsup("__ref__ with parameters", f->line, f->col);
					visitStmts(f->body, [&](Stmt *st) {
						if (st->type != StmtType::RETURN) return;
						auto *r = static_cast<ReturnStmt *>(st);
						if (!r->value || r->value->type != ExprType::VAR || static_cast<VarExpr *>(r->value)->name != "self") refGeneral = true;
					}, [](Expr *) {});
					if (!f->retSty || f->retSty->k != TK::Class || f->retSty->name != ci->name) unsup("__ref__ whose result type is not its own class", f->line, f->col);
				}
		if (!any) return;
		auto hookedT = [&](TypeP t) -> bool {
			if (!t) return false;
			if (t->k == TK::Union) return classOfType(t) && refHookOf(classOfType(t)->name);
			return t->k == TK::Class && refHookOf(t->name);
		};
		// `@x` is an OwnershipExpr (let value, method argument) or a plain argument of a CALL whose mode is REF
		auto hooked = [&](Expr *e) -> bool { return e->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(e)->mode == CopyMode::REF && hookedT(static_cast<OwnershipExpr *>(e)->expr->sty); };
		auto refArgs = [&](Expr *x, std::vector<Expr *> &out) { // the `@x` arguments of a call: the operand expressions (the key of the set is the argument expression)
			auto refParam = [&](size_t i) { return x->res && x->res->decl && i < x->res->decl->params.size() && x->res->decl->params[i].mode == CopyMode::REF && !x->res->decl->params[i].isVariadic && !x->res->decl->params[i].isKwargs; }; // an argument bound to an `@` parameter is bound by reference too: the hook runs (probed: p12)
			if (x->type == ExprType::CALL) { auto *c = static_cast<CallExpr *>(x); for (size_t i = 0; i < c->args.size(); i++) if (((i < c->modes.size() && c->modes[i] == CopyMode::REF) || (refParam(i) && c->args[i]->type == ExprType::VAR)) && hookedT(c->args[i]->sty)) out.push_back(c->args[i]); }
			else if (x->type == ExprType::METHOD_CALL) { auto &ma = static_cast<MethodCallExpr *>(x)->args; for (size_t i = 0; i < ma.size(); i++) if (hooked(ma[i]) || (refParam(i) && ma[i]->type == ExprType::VAR && hookedT(ma[i]->sty))) out.push_back(ma[i]); }
		};
		std::set<Expr *> okRefs;
		auto operand = [&](Expr *c) { return c->type == ExprType::OWNERSHIP ? static_cast<OwnershipExpr *>(c)->expr : c; };
		auto scanBody = [&](const std::vector<Stmt *> &body) {
			visitStmts(body, [&](Stmt *st) {
				std::vector<Expr *> cand;
				if (st->type == StmtType::LET) { Expr *v = static_cast<LetStmt *>(st)->value; if (v && hooked(v)) cand.push_back(v); }
				else if (st->type == StmtType::EXPR) {
					Expr *x = static_cast<ExprStmt *>(st)->expr;
					if (x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL) {
						refArgs(x, cand);
						bool pure = x->type != ExprType::METHOD_CALL || !effectful(static_cast<MethodCallExpr *>(x)->object);
						const std::vector<Expr *> &args = x->type == ExprType::CALL ? static_cast<CallExpr *>(x)->args : static_cast<MethodCallExpr *>(x)->args;
						for (Expr *a : args) if (std::find(cand.begin(), cand.end(), a) == cand.end() && effectful(a)) pure = false;
						if (!pure || refGeneral) cand.clear(); // a hook that may return another object: only `let r = @x` is native
					}
				}
				std::vector<VarExpr *> vars;
				for (Expr *c : cand) {
					Expr *o = operand(c);
					if (o->type != ExprType::VAR || static_cast<VarExpr *>(o)->name == "self" || !o->sty || o->sty->k != TK::Class) { cand.clear(); vars.clear(); break; }
					vars.push_back(static_cast<VarExpr *>(o));
				}
				for (Expr *c : cand) okRefs.insert(c);
				if (!vars.empty()) refHookStmts[st] = vars;
			}, [&](Expr *x) {
				if (hooked(x)) pendingRefs.insert(x);
				std::vector<Expr *> ra;
				refArgs(x, ra);
				for (Expr *a : ra) pendingRefs.insert(a);
			});
		};
		scanBody(program);
		for (CInfo *ci : classOrder) for (FuncStmt *f : ci->methods) scanBody(f->body);
		for (FuncStmt *f : funcs) scanBody(f->body);
		for (Expr *x : pendingRefs) if (!okRefs.count(x)) unsup("`@x` of an object whose class has __ref__ outside `let r = @x` and a call statement with pure arguments", x->line, x->col);
	}
	// parameter i of method f has a default and another method of the same name and arity has a different one (all of them literals)
	bool dfltDiff(FuncStmt *f, size_t i) {
		if (i >= f->params.size() || !f->params[i].defaultValue) return false;
		auto lit = [](Expr *a) { return a && (a->type == ExprType::STRING || a->type == ExprType::NUMBER || a->type == ExprType::BOOL); };
		auto same = [](Expr *a, Expr *b) {
			if (a->type != b->type) return false;
			if (a->type == ExprType::STRING) return static_cast<StringExpr *>(a)->val == static_cast<StringExpr *>(b)->val;
			if (a->type == ExprType::NUMBER) return static_cast<NumberExpr *>(a)->raw == static_cast<NumberExpr *>(b)->raw && static_cast<NumberExpr *>(a)->val == static_cast<NumberExpr *>(b)->val;
			return static_cast<BoolExpr *>(a)->value == static_cast<BoolExpr *>(b)->value;
		};
		bool diff = false;
		for (CInfo *oc : classOrder)
			for (FuncStmt *g : oc->methods)
				if (g != f && g->name == f->name && g->params.size() == f->params.size() && g->params[i].defaultValue) {
					if (!lit(g->params[i].defaultValue) || !lit(f->params[i].defaultValue)) return false;
					if (!same(g->params[i].defaultValue, f->params[i].defaultValue)) diff = true;
				}
		return diff;
	}
	void checkHooks(const std::vector<Stmt *> &program, const std::vector<FuncStmt *> &funcs) {
		for (CInfo *ci : classOrder)
			for (FuncStmt *f : ci->methods)
				if (f->name == "__copy__") copyClasses.insert(ci->name);
		if (copyClasses.empty()) return;
		auto bad = [&](const std::string &why, int line, int col) { unsup("__copy__ outside the matched shapes: " + why, line, col); };
		std::vector<FuncStmt *> all = funcs;
		for (CInfo *ci : classOrder) for (FuncStmt *f : ci->methods) all.push_back(f);
		for (CInfo *ci : classOrder) {
			if (!copyClasses.count(ci->name)) continue;
			FuncStmt *h = nullptr;
			for (FuncStmt *f : ci->methods) if (f->name == "__copy__") h = f;
			if (ci->mro.size() > 1 || !ci->errRoot.empty()) bad("a class with the hook that inherits", h->line, h->col);
			for (CInfo *o : classOrder) if (o != ci && isAncestor(ci, o)) bad("a class with the hook that is inherited", h->line, h->col);
			if (!h->params.empty() || !h->retSty || (h->retSty->k != TK::None && (h->retSty->k != TK::Class || h->retSty->name != ci->name))) bad("__copy__ that does not return its own class", h->line, h->col);
		}
		for (CInfo *ci : classOrder) { // a hook that returns nothing makes the bound variable None (ch10/copy5): only a `let` / `=` to a variable is modelled (the variable may then be null)
			if (!copyClasses.count(ci->name)) continue;
			for (FuncStmt *f : ci->methods) if (f->name == "__copy__" && f->retSty && f->retSty->k == TK::None) copyNone.insert(ci->name);
		}
		auto mark = [&](Expr *v, const char *site) {
			if (!v || !hookedT(v->sty)) return;
			if (!copyNone.empty() && v->sty->k == TK::Class && copyNone.count(v->sty->name) && std::string(site) != "a let" && std::string(site) != "an assignment") bad(std::string("an object whose hook returns nothing bound by ") + site, v->line, v->col);
			switch (v->type) {
			case ExprType::VAR: if (static_cast<VarExpr *>(v)->name == "self" || static_cast<VarExpr *>(v)->name == "None") bad(std::string("`self` bound by ") + site, v->line, v->col); hookAt[v] = 1; break;
			case ExprType::GET: case ExprType::INDEX: hookAt[v] = 1; break;
			case ExprType::CALL: case ExprType::METHOD_CALL: hookAt[v] = 2; break;
			case ExprType::OWNERSHIP:
				break; // `$x`: the copy is a fresh object; `@x`: a reference, no hook runs (probed: copy2)
			case ExprType::INC_DEC: if (static_cast<IncDecExpr *>(v)->isPrefix) hookAt[v] = 1; break; // `++c` is the variable itself (held: the hook runs); `c++` is the old value, made without it (probed: inc4)
			default: bad(std::string("an object of this form bound by ") + site, v->line, v->col);
			}
		};
		auto callArgs = [&](Expr *x, const std::vector<Expr *> &args, const std::vector<CopyMode> *modes) {
			bool any = false;
			for (Expr *a : args) if (a && a->sty && hookMentions(a->sty)) any = true;
			if (!any) return;
			const Resolved *r = x->res;
			if (r && r->kind == Resolved::Builtin) return; // println(x) and the like bind nothing
			bool user = r && (r->kind == Resolved::UserFunction || r->kind == Resolved::Method || r->kind == Resolved::Constructor || r->kind == Resolved::StaticMethod);
			if (!user || !r->decl) bad("an object with the hook passed to a built-in, a function value or a constructor without a body", x->line, x->col);
			const FuncStmt *d = r->decl;
			for (size_t i = 0; i < args.size(); i++) {
				Expr *a = args[i];
				if (!a->sty || !hookMentions(a->sty)) continue;
				if (i < d->params.size() && d->params[i].mode == CopyMode::REF && !d->params[i].isVariadic && !d->params[i].isKwargs) continue; // an `@` parameter binds the argument itself: no hook (probed: p12)
				if (i >= d->params.size() || d->params[i].isVariadic || d->params[i].isKwargs || d->params[i].mode != CopyMode::SHALLOW) bad("an object with the hook passed to a parameter that is variadic, `@` or `$`", a->line, a->col);
				if (modes && i < modes->size() && (*modes)[i] == CopyMode::REF) continue; // `f(@x)`: no hook runs
				if (r->kind == Resolved::Constructor) { // rule of 2026-12-15 (VM): a fresh object passed to a constructor is bound as it is (ys::hk_fresh), a held one is copied
					if (a->type == ExprType::OWNERSHIP) bad("a `$` argument of an object with the hook to a constructor", a->line, a->col);
					mark(a, "a constructor argument");
					continue;
				}
				mark(a, "an argument");
			}
		};
		for (FuncStmt *f : all)
			visitStmts(f->body, [&](Stmt *st) {
				switch (st->type) {
				case StmtType::LET: mark(static_cast<LetStmt *>(st)->value, "a let"); break;
				case StmtType::MULTI_LET: for (Expr *v : static_cast<MultiLetStmt *>(st)->values) if (v && v->sty && hookMentions(v->sty)) bad("a multiple let of an object with the hook", st->line, st->col); break;
				case StmtType::ASSIGN: {
					auto *a = static_cast<AssignStmt *>(st);
					if (!a->value || !a->value->sty || !hookMentions(a->value->sty)) break;
					if (a->target->type != ExprType::VAR || a->op != TokenType::ASSIGN) bad("a store of an object with the hook into a field or an element", st->line, st->col);
					mark(a->value, "an assignment");
					break;
				}
				case StmtType::MULTI_ASSIGN: for (Expr *v : static_cast<MultiAssignStmt *>(st)->values) if (v && v->sty && hookMentions(v->sty)) bad("a multiple assignment of an object with the hook", st->line, st->col); break;
				case StmtType::FOR_EACH: {
					auto *fe = static_cast<ForEachStmt *>(st);
					bool h = false;
					for (auto *vs : fe->varStys) if (vs && hookMentions(vs)) h = true;
					if (!h) break;
					if (fe->loopVars.size() != 1 || (!fe->isRef.empty() && fe->isRef[0]) || fe->collections.size() != 1 || fe->collections[0]->type != ExprType::VAR) bad("a loop over objects with the hook other than `for x in list_variable`", st->line, st->col);
					hookAt[fe->collections[0]] = 3; // a marker: the loop variable binds with ys::hk_held (the emitter reads it from the loop)
					break;
				}
				default: break;
				}
			}, [&](Expr *x) {
				if (x->type == ExprType::CALL) { auto *c = static_cast<CallExpr *>(x); callArgs(x, c->args, &c->modes); }
				else if (x->type == ExprType::METHOD_CALL) { auto *m = static_cast<MethodCallExpr *>(x); callArgs(x, m->args, nullptr); }
				else if (x->type == ExprType::LAMBDA) bad("a lambda in a file with __copy__", x->line, x->col);
				else if (x->type == ExprType::COMPREHENSION && x->sty && hookMentions(x->sty)) bad("a comprehension over objects with the hook", x->line, x->col);
			});
		(void)program;
	}

	// __destruct__ (ruling 2 of 2026-12-14, docs/strict-mode-log-rulings.md): the objects are shared_ptr owned like the VM's refcount, so a local dies at its scope end
	// (reverse declaration order), a returned object in the caller, a reassigned one at the assignment: the same events as the VM. What C++ does differently is
	// handled by the runtime (survivors at `exit` / the end of the program, newest first: DReg; fields newest first: release_kids) or refused here:
	// a class in a hierarchy, `self` used as a value, a cycle of holders (the VM collects it later), try/finally, a temporary in the middle of an expression
	// (the VM destroys it as soon as nothing holds it, C++ at the end of the statement), a destructor that can fail in a file with a catch of Error / Warning.
	std::string gcT(const std::string &c) { return gcOn ? "(ys::gc_tick(), " + c + ")" : c; } // a new list is an allocation the VM counts toward its next collection
	std::set<std::string> cycClasses; // holder classes that can reach themselves through their fields (registered with the cycle collector)
	bool pendOn = false; // pending-warning points: the end of a try body, the end of a function
	bool gcOn = false; // the file has such a class: loops, functions and constructors poll the collector, list literals and objects tick it
	std::set<std::string> dtorClasses, holderClasses; // classes with a __destruct__; classes that can hold such an object (directly or through fields)
	void typeClasses(TypeP t, std::set<std::string> &out, int depth = 0) {
		if (!t || depth > 12) return;
		if (t->k == TK::Class) out.insert(t->name);
		for (TypeP a : t->args) typeClasses(a, out, depth + 1);
	}
	bool dtorHolds(TypeP t) { std::set<std::string> s; typeClasses(t, s); for (auto &n : s) if (holderClasses.count(n)) return true; return false; }
	bool dtorDirect(TypeP t) { std::set<std::string> s; typeClasses(t, s); for (auto &n : s) if (dtorClasses.count(n)) return true; return false; }
	void checkDestructors(const std::vector<Stmt *> &program, const std::vector<FuncStmt *> &funcs) {
		std::vector<CInfo *> ds;
		for (CInfo *ci : classOrder)
			for (FuncStmt *f : ci->methods)
				if (f->name == "__destruct__") ds.push_back(ci);
		if (ds.empty()) return;
		for (CInfo *c : ds) dtorClasses.insert(c->name);
		FuncStmt *dt0 = nullptr;
		for (FuncStmt *f : ds[0]->methods) if (f->name == "__destruct__") dt0 = f;
		auto bad = [&](const std::string &why, int line, int col) { unsup("__destruct__ outside the matched shapes: " + why, line, col); };
		if (!mods.empty()) bad("a file with imports of strict modules", dt0->line, dt0->col);
		std::vector<FuncStmt *> all = funcs;
		for (CInfo *ci : classOrder) for (FuncStmt *f : ci->methods) all.push_back(f);
		// the holders: a class with a destructor, or with a field that can hold one (a fixpoint over the field types; a field of a base class counts for its descendants)
		holderClasses = dtorClasses;
		for (bool changed = true; changed;) {
			changed = false;
			for (CInfo *ci : classOrder) {
				if (holderClasses.count(ci->name)) continue;
				for (LetStmt *l : allFields(*ci)) if (dtorHolds(l->sty)) { holderClasses.insert(ci->name); changed = true; break; }
				if (!holderClasses.count(ci->name)) for (CInfo *pp : ci->parents) if (holderClasses.count(pp->name)) { holderClasses.insert(ci->name); changed = true; break; }
			}
		}
		for (CInfo *d : ds) {
			FuncStmt *dt = nullptr;
			for (FuncStmt *f : d->methods) if (f->name == "__destruct__") dt = f;
			// LT8I: a single-inheritance family whose classes hold no object that has a destructor (only scalars, strings, lists of scalars): the C++ destructors run
			// derived first and `ddead` is one flag of the object, so the most derived __destruct__ runs once (its super().__destruct__() is an ordinary call)
			auto simpleFamily = [&](CInfo *c) {
				std::vector<CInfo *> fam;
				for (CInfo *x : c->mro) fam.push_back(x);
				for (CInfo *x : classOrder) if (x != c && isAncestor(c, x)) for (CInfo *y : x->mro) fam.push_back(y);
				for (CInfo *x : fam) {
					if (x->fam || x->parents.size() > 1) return false;
					for (LetStmt *l : allFields(*x)) if (dtorHolds(l->sty) || kindOf(l->sty) == K::O || kindOf(l->sty) == K::LO || kindOf(l->sty) == K::G) return false;
				}
				return true;
			};
			if ((d->mro.size() > 1 || !d->errRoot.empty()) && !simpleFamily(d)) bad("a derived class", dt->line, dt->col);
			for (CInfo *ci : classOrder) if (ci != d && isAncestor(d, ci) && !simpleFamily(d)) bad("a class with a derived class", dt->line, dt->col);
			if (!dt->params.empty()) bad("destructor with parameters", dt->line, dt->col);
			// LT8K: a destructor that keeps `self` (`saved.append(self)`) brings the object back: op_dec runs the destructor before it deletes (ys_predtor) and keeps an object that is held again
		}
		// the fields of a holder: the ones that hold an object with a destructor go newest first (release_kids), the rest are cleared after them in no defined order (the VM's hash map)
		for (CInfo *ci : classOrder) {
			if (!holderClasses.count(ci->name)) continue;
			int others = 0;
			for (LetStmt *l : allFields(*ci)) if (dtorHolds(l->sty) && !(kindOf(l->sty) == K::O && dtorDirect(l->sty))) others++;
			if (others > 1) bad("a class with two fields that hold objects with a destructor in a container (the VM clears them in no fixed order)", ci->decl ? ci->decl->line : 0, ci->decl ? ci->decl->col : 0);
		}
		// a cycle of holders: the VM collects it with its garbage collector (at a call or a loop turn once 50000 objects were made). The members of such a cycle
		// register with the runtime (ys::CReg) and a trial-deletion collector (strict_rt.cpp gc_collect) frees them at the same kind of point.
		{
			std::map<std::string, std::set<std::string>> edge;
			for (CInfo *ci : classOrder) {
				if (!holderClasses.count(ci->name)) continue;
				std::set<std::string> m;
				for (CInfo *x : ci->mro) for (LetStmt *l : allFields(*x)) typeClasses(l->sty, m);
				for (auto &n : m) {
					for (auto &kv : classes) if (holderClasses.count(kv.first) && (kv.first == n || classRelated(kv.first, n))) edge[ci->name].insert(kv.first);
				}
			}
			for (CInfo *ci : classOrder) {
				if (!holderClasses.count(ci->name)) continue;
				std::set<std::string> seen;
				std::vector<std::string> work(edge[ci->name].begin(), edge[ci->name].end());
				bool cyc = false;
				while (!work.empty() && !cyc) {
					std::string n = work.back();
					work.pop_back();
					if (n == ci->name) { cyc = true; break; }
					if (seen.insert(n).second) for (auto &m : edge[n]) work.push_back(m);
				}
				if (!cyc) continue;
				int line = ci->decl ? ci->decl->line : 0, col = ci->decl ? ci->decl->col : 0;
				if (ci->fam || ci->mro.size() > 1) bad("a class in a cycle of objects that is part of a hierarchy", line, col);
				for (CInfo *o : classOrder) if (o != ci && isAncestor(ci, o)) bad("a class in a cycle of objects that has a derived class", line, col);
				for (LetStmt *l : allFields(*ci)) {
					std::set<std::string> fc;
					typeClasses(l->sty, fc);
					K fk = kindOf(l->sty);
					if (!fc.empty() && fk != K::O && fk != K::LO) bad("a class in a cycle of objects with a field of type " + l->sty->str(), l->line, l->col);
				}
				cycClasses.insert(ci->name);
			}
			gcOn = !cycClasses.empty();
		}
		// an error in a destructor is a Warning that the VM shows (or hands to a waiting `catch Warning`: not matched)
		bool canFail = false, catchesWarn = false;
		for (CInfo *d : ds) {
			FuncStmt *dt = nullptr;
			for (FuncStmt *f : d->methods) if (f->name == "__destruct__") dt = f;
			visitStmts(dt->body, [&](Stmt *st) {
				if (st->type != StmtType::EXPR && st->type != StmtType::ASSIGN && st->type != StmtType::LET && st->type != StmtType::IF) canFail = true;
			}, [&](Expr *x) {
				switch (x->type) {
				case ExprType::NUMBER: case ExprType::STRING: case ExprType::BOOL: case ExprType::VAR: case ExprType::GET: case ExprType::FSTRING: break;
				case ExprType::BINARY: { auto op = static_cast<BinExpr *>(x)->op; if (op != TokenType::PLUS && op != TokenType::MINUS && op != TokenType::STAR && op != TokenType::STRICT_EQ && op != TokenType::STRICT_NEQ && op != TokenType::LT && op != TokenType::GT && op != TokenType::LTE && op != TokenType::GTE) canFail = true; break; }
				case ExprType::CALL: { const std::string &n = static_cast<CallExpr *>(x)->name; if (n != "println" && n != "print" && n != "string" && n != "length") canFail = true; break; }
				default: canFail = true;
				}
			});
		}
		for (FuncStmt *f : all)
			visitStmts(f->body, [&](Stmt *st) {
				if (st->type != StmtType::TRY) return;
				auto *ts = static_cast<TryStmt *>(st);
				for (auto &c : ts->catches) {
					if (c.types.empty()) catchesWarn = true;
					for (auto &n : c.types) if (n == "Error" || isWarnName(n)) catchesWarn = true;
				}
			}, [](Expr *) {});
		pendOn = canFail && catchesWarn; // a failing destructor under such a catch waits for the end of the try or a return
		// a `return` / `break` / `continue` out of a try with finally runs the finally BEFORE the locals of the try die in the VM (a normal end or a throw: after them, as in C++);
		// natively the jump destroys the locals first, so a try like that that has a local holding an object with a destructor is not matched
		for (FuncStmt *f : all)
			visitStmts(f->body, [&](Stmt *st) {
				if (st->type != StmtType::TRY) return;
				auto *ts = static_cast<TryStmt *>(st);
				if (ts->finallyBlock.empty()) return;
				bool jump = false, held = false;
				auto scan = [&](std::vector<Stmt *> &b) {
					visitStmts(b, [&](Stmt *x) {
						if (x->type == StmtType::RETURN || x->type == StmtType::BREAK || x->type == StmtType::CONTINUE) jump = true;
						if (x->type == StmtType::LET && static_cast<LetStmt *>(x)->sty && dtorHolds(static_cast<LetStmt *>(x)->sty)) held = true;
					}, [](Expr *) {});
				};
				scan(ts->tryBlock);
				for (auto &c : ts->catches) scan(c.body);
				if (jump && held) bad("a return / break / continue out of a try with finally that holds an object with a destructor (the VM runs the finally before the locals die)", st->line, st->col);
			}, [](Expr *) {});
		for (FuncStmt *f : all)
			visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) {
				if (x->type == ExprType::LAMBDA) bad("a lambda in the file", x->line, x->col);
				if (x->type == ExprType::CALL && static_cast<CallExpr *>(x)->name == "main" ) bad("a call of main", x->line, x->col);
			});
		for (Stmt *st : program)
			if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->value) visit(static_cast<LetStmt *>(st)->value, [&](Expr *x) { if (x->type == ExprType::LAMBDA) bad("a lambda in the file", x->line, x->col); });
		// a temporary that holds an object with a destructor lives to the end of the statement in C++ and dies as soon as nothing holds it in the VM: only the positions where
		// nothing can happen in between are native (the whole value of a let / assignment / return / expression statement, the elements of a list literal there, one argument of
		// such a call, the receiver of such a call)
		auto producer = [&](Expr *x) {
			if (!x->sty || !dtorHolds(x->sty)) return false;
			return x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL || x->type == ExprType::LIST || (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::DEEP);
		};
		auto checkBody = [&](std::vector<Stmt *> &body) {
			std::set<Expr *> okE;
			std::function<void(Expr *, int)> allow = [&](Expr *e, int depth) {
				if (!e) return;
				okE.insert(e);
				if (e->type == ExprType::LIST) { for (Expr *el : static_cast<ListExpr *>(e)->elements) allow(el, depth); return; }
				if (e->type == ExprType::BINARY && static_cast<BinExpr *>(e)->op == TokenType::STAR && static_cast<BinExpr *>(e)->left->type == ExprType::LIST) { allow(static_cast<BinExpr *>(e)->left, depth); return; } // `[obj] * n`: the result holds the objects, the literal only drops its handles
				if (depth > 0) return;
				if (e->type == ExprType::CALL) {
					int n = 0;
					for (Expr *a : static_cast<CallExpr *>(e)->args) if (producer(a)) n++;
					const std::string &cn = static_cast<CallExpr *>(e)->name;
					if (cn == "println" || cn == "print") return; // a built-in print of a temporary: not matched
					for (Expr *a : static_cast<CallExpr *>(e)->args) allow(a, 1);
				} else if (e->type == ExprType::METHOD_CALL) {
					auto *m = static_cast<MethodCallExpr *>(e);
					int n = producer(m->object) ? 1 : 0;
					for (Expr *a : m->args) if (producer(a)) n++;
					allow(m->object, 1);
					for (Expr *a : m->args) allow(a, 1);
				} else if (e->type == ExprType::GET) allow(static_cast<GetExpr *>(e)->object, 1);
			};
			visitStmts(body, [&](Stmt *st) {
				switch (st->type) {
				case StmtType::LET: allow(static_cast<LetStmt *>(st)->value, 0); break;
				case StmtType::ASSIGN: allow(static_cast<AssignStmt *>(st)->value, 0); break;
				case StmtType::RETURN: allow(static_cast<ReturnStmt *>(st)->value, 0); break;
				case StmtType::EXPR: allow(static_cast<ExprStmt *>(st)->expr, 0); break;
				case StmtType::THROW: if (static_cast<ThrowStmt *>(st)->errorType.empty()) allow(static_cast<ThrowStmt *>(st)->message, 0); break; // LT8K: `throw E(...)`: the new object goes into the thrown error
				default: break;
				}
			}, [](Expr *) {});
			visitStmts(body, [](Stmt *) {}, [&](Expr *x) {
				if (producer(x) && !okE.count(x)) bad("a temporary object in the middle of an expression (the VM destroys it earlier than C++ would)", x->line, x->col);
			});
		};
		for (FuncStmt *f : all) checkBody(f->body);
		// a temporary passed as an argument is held by the caller's expression in C++ and by nothing but the parameter in the VM: a function that rebinds that parameter
		// would destroy the object there in the VM and not in C++
		for (FuncStmt *f : all)
			for (auto &pm : f->params) {
				if (!pm.sty || !dtorHolds(pm.sty)) continue;
				visitStmts(f->body, [&](Stmt *st) {
					if (st->type == StmtType::ASSIGN) { Expr *t = static_cast<AssignStmt *>(st)->target; if (t->type == ExprType::VAR && static_cast<VarExpr *>(t)->name == pm.name) bad("a function that assigns to its parameter '" + pm.name + "' that can hold an object with a destructor", st->line, st->col); }
					if (st->type == StmtType::MULTI_ASSIGN) for (auto *t : static_cast<MultiAssignStmt *>(st)->targets) if (t->type == ExprType::VAR && static_cast<VarExpr *>(t)->name == pm.name) bad("a function that assigns to its parameter '" + pm.name + "' that can hold an object with a destructor", st->line, st->col);
				}, [](Expr *) {});
			}
		{ // the top-level statements: the same rule for a let
			std::vector<Stmt *> tl;
			for (Stmt *st : program) if (st->type == StmtType::LET || st->type == StmtType::EXPR || st->type == StmtType::ASSIGN) tl.push_back(st);
			checkBody(tl);
		}
	}

	// ---------------------------------------------------------------------------------------------- classes
	void emitClass(CInfo &ci, std::string &fwd, std::string &structs, std::string &d) {
		const std::string C = "C_" + ci.name;
		fwd += "struct " + C + ";\n";
		if (ci.fam) fwd += "namespace ys { template <> struct IsFam<" + C + "> : std::true_type {}; }\n";
		const bool isErr = isErrC(&ci);
		bool hasDtor = false;
		for (FuncStmt *f : ci.methods) if (f->name == "__destruct__") hasDtor = true;
		if (ci.fam) { // multiple-inheritance family: what the run-time MRO machinery does not model is refused
			if (hasDtor) unsup("__destruct__ in a class of a multiple-inheritance family", ci.decl->line, ci.decl->col);
			if (!staticNames(&ci).empty()) unsup("static field in a class of a multiple-inheritance family", ci.decl->line, ci.decl->col);
			if (copyClasses.count(ci.name)) unsup("__copy__ in a class of a multiple-inheritance family", ci.decl->line, ci.decl->col);
			for (FuncStmt *f : ci.methods) if (f->name == "__clone__") unsup("__clone__ in a class of a multiple-inheritance family", f->line, f->col);
		}
		std::string baseList;
		if (ci.fam) {
			for (CInfo *p : ci.parents) baseList += (baseList.empty() ? "" : ", ") + std::string("virtual C_") + p->name;
			if (baseList.empty()) baseList = ci.errRoot.empty() ? "virtual ys::Obj" : "virtual ys::ErrObj";
		} else baseList = ci.par ? "C_" + ci.par->name : ci.errRoot.empty() ? std::string("ys::Obj") : std::string("ys::ErrObj");
		std::string st = "struct " + C + " : " + baseList + (hasDtor && !ancHasDtor(&ci) ? ", ys::DReg" : "") + (cycClasses.count(ci.name) ? ", ys::CReg" : "") + " {\n";
		if (ci.fam) st += std::string("    ") + (ci.parents.empty() ? "virtual " : "") + "int ys_cid() const" + (ci.parents.empty() ? "" : " override") + " { return " + std::to_string(ci.cid) + "; }\n";
		for (LetStmt *l : allFields(ci)) {
			K k = kindOf(l->sty);
			if (dupField.count(l)) continue;
			if (bigT(l->sty)) unsup("bigint field (the VM locks such a field to int)", l->line, l->col);
			if (k == K::N && l->sty->k == TK::None) { st += "    std::nullptr_t f_" + l->name.substr(5) + "{};\n"; continue; } // a field of type None (8G): only None fits
			if (!(k == K::I || k == K::F || k == K::FX || k == K::B || k == K::S || k == K::LI || k == K::LF || k == K::LB || k == K::O || k == K::LO || k == K::G || k == K::P || k == K::U || k == K::NM || k == K::ER || k == K::CL || k == K::FN || (k == K::D && dictScalar(l->sty)) || (k == K::RG && (l->sty->k == TK::Bytes || l->sty->k == TK::Tuple))))
				unsup("field of type " + l->sty->str(), l->line, l->col);
			st += "    " + cppK(k, l->sty) + " f_" + l->name.substr(5) + "{};\n";
			if (trackedOwners.count(ci.name)) {
				std::string n = l->name.substr(5);
				st += "    bool h_" + n + " = true;\n    " + C + " *ys_ck_" + n + "(int l, int c) { if (!h_" + n + ") ys::raise(\"AttributeError\", std::string(\"Instance of '\") + ys_cname() + \"' has no attribute '" + n + "'\", l, c); return this; }\n";
			}
		}
		st += "    void ys_init_" + ci.name + "();\n";
		for (FuncStmt *f : ci.methods) { // 8G: a default another override changes is read through a virtual of the run-time class (ch09/ex76)
			if (f->name == "__construct__") continue;
			for (size_t i = 0; i < f->params.size(); i++) {
				if (!dfltDiff(f, i)) continue;
				if (ci.fam) unsup("a method whose override has another default value for a parameter (multiple inheritance)", f->line, f->col);
				const ParamSpec &p = f->params[i];
				K pk = kindOf(p.sty);
				if (!(pk == K::I || pk == K::F || pk == K::B || pk == K::S) || bigT(p.sty) || p.mode != CopyMode::SHALLOW) unsup("a method whose override has another default value for a parameter", f->line, f->col);
				bool ov = false;
				for (size_t xi = 1; xi < ci.mro.size(); xi++) for (FuncStmt *g : ci.mro[xi]->methods) if (g->name == f->name && g->params.size() == f->params.size()) ov = true;
				std::string dn = "ys_dflt_" + f->name + "_" + std::to_string(i);
				st += "    " + std::string(ov ? "" : "virtual ") + cppK(pk, p.sty) + " " + dn + "()" + (ov ? " override" : "") + ";\n";
				d += cppK(pk, p.sty) + " " + C + "::" + dn + "() { return " + conv(ex(p.defaultValue), pk, Sink{"ys::S_PARAM", p.name, f->line, f->col}, f->line, f->col, p.sty) + "; }\n";
			}
		}
		for (FuncStmt *f : ci.methods) {
			FnInfo &fi = fns[f];
			st += std::string("    ") + (fi.isVirtual ? "virtual " : "") + (fi.isCtor ? std::string("void") : fi.wide ? std::string("ys::Num") : cppK(fi.ret, fi.retTy) + (fi.retFld ? " &" : "")) + " " + fi.cpp + "(" + fi.params + ");\n";
			if (fi.retFld && fi.isVirtual) unsup("a method returning a reference that is overridden", f->line, f->col);
		}
		if (ci.fam) { // every method is virtual in a family; a class that does not define the winner of the MRO forwards to it (C++ needs one final overrider)
			std::set<std::string> seen;
			for (FuncStmt *f : ci.methods) seen.insert(fns[f].cpp);
			for (size_t xi = 1; xi < ci.mro.size(); xi++)
				for (FuncStmt *f : ci.mro[xi]->methods) {
					FnInfo &fi = fns[f];
					if (fi.isCtor || seen.count(fi.cpp)) continue;
					seen.insert(fi.cpp);
					std::string args;
					for (size_t k = 0; k < fi.argNames.size(); k++) args += (k ? ", " : "") + fi.argNames[k];
					st += "    " + std::string(fi.wide ? std::string("ys::Num") : cppK(fi.ret, fi.retTy)) + " " + fi.cpp + "(" + fi.params + ") override { return C_" + ci.mro[xi]->name + "::" + fi.cpp + "(" + args + "); }\n";
				}
		}
		{ // static fields (S13): a slot of this class per visible field; a read walks up to the first class with a slot; `obj.f` goes through the run-time class
			for (const std::string &n : staticNames(&ci)) {
				LetStmt *dl = staticDecl(&ci, n), *own = nullptr;
				for (LetStmt *l : ci.statics) if (l->name == "obj." + n) own = l;
				K k = kindOf(dl->sty);
				std::string T = cppK(k, dl->sty), slot = "ss_" + ci.name + "_" + n;
				const bool lstS = isList(k) || k == K::G;
				const std::string TR = lstS ? T + " &" : T; // a list static is read as the slot itself: an in-place change reaches every class that shares it
				bool first = true;
				if (ci.par) for (const std::string &pn : staticNames(ci.par)) if (pn == n) first = false;
				std::string init;
				if (own) {
					push();
					FnInfo initFi;
					initFi.cls = &ci;
					initFi.leaf = true;
					cur = &initFi;
					Sink sk0{"ys::S_FIELD", n, own->line, own->col};
					init = convE(own->value, k, sk0, own->sty);
					cur = nullptr;
					pop();
				}
				fwd += "inline ys::SSlot<" + T + "> " + slot + (own ? "{true, " + init + "}" : std::string()) + ";\n";
				fwd += "inline " + TR + " sget_" + ci.name + "_" + n + "() { return " + (own ? slot + ".v" : slot + ".has ? " + slot + ".v : sget_" + ci.par->name + "_" + n + "()") + "; }\n";
				fwd += "inline void sset_" + ci.name + "_" + n + "(" + T + " v) { " + slot + ".has = true; " + slot + ".v = std::move(v); " + slot + ".lit = true; }\n";
				// ruling 6 (2026-12-14): `instance.f = v` writes the slot of the nearest class (from the run-time class up) that has one, as the VM writes the class that declares the field
				fwd += "inline void sthr_" + ci.name + "_" + n + "(" + T + " v) { " + (own || first ? std::string() : "if (!" + slot + ".has) return sthr_" + ci.par->name + "_" + n + "(std::move(v)); ") + slot + ".has = true; " + slot + ".v = std::move(v); " + slot + ".lit = true; }\n";
				if (k == K::S) {
					// `+=` on a string (probed: docs/strict-mode-log-s13.md): a slot's string starts as the program's constant (`lit`); the first `+=` makes a new string, the later ones append IN
					// PLACE. A class with no slot of its own takes a copy of the result; when the owner's string is no longer the constant, the append changes the owner's string too.
					const std::string cn = ci.name + "_" + n, pn = ci.par ? ci.par->name + "_" + n : "";
					bool top = own || first;
					fwd += "inline bool slit_" + cn + "() { return " + (top ? slot + ".lit" : slot + ".has ? " + slot + ".lit : slit_" + pn + "()") + "; }\n";
					fwd += "inline void sinp_" + cn + "(const std::string &x) { " + (top ? slot + ".v += x; " + slot + ".lit = false;" : "if (" + slot + ".has) { " + slot + ".v += x; " + slot + ".lit = false; } else sinp_" + pn + "(x);") + " }\n";
					fwd += "inline void sapp_" + cn + "(const std::string &x) { " + (top ? slot + ".v += x; " + slot + ".lit = false;" : "if (" + slot + ".has) { " + slot + ".v += x; " + slot + ".lit = false; return; } " + slot + ".v = sget_" + pn + "() + x; " + slot + ".has = true; " + slot + ".lit = false;") + " }\n";
					st += std::string("    ") + (first ? "virtual " : "") + "void ys_sapp_" + n + "(const std::string &x)" + (first ? "" : " override") + ";\n";
					d += "void " + C + "::ys_sapp_" + n + "(const std::string &x) { sapp_" + cn + "(x); }\n";
				}
				st += std::string("    ") + (first ? "virtual " : "") + TR + " ys_sget_" + n + "() const" + (first ? "" : " override") + ";\n";
				st += std::string("    ") + (first ? "virtual " : "") + "void ys_sset_" + n + "(" + T + " v)" + (first ? "" : " override") + ";\n";
				st += std::string("    ") + (first ? "virtual " : "") + "void ys_sthr_" + n + "(" + T + " v)" + (first ? "" : " override") + ";\n";
				d += "void " + C + "::ys_sthr_" + n + "(" + T + " v) { sthr_" + ci.name + "_" + n + "(std::move(v)); }\n";
				d += TR + " " + C + "::ys_sget_" + n + "() const { return sget_" + ci.name + "_" + n + "(); }\n";
				d += "void " + C + "::ys_sset_" + n + "(" + T + " v) { sset_" + ci.name + "_" + n + "(std::move(v)); }\n";
			}
		}
		if (copyClasses.count(ci.name)) {
			FuncStmt *hf = nullptr;
			for (FuncStmt *f : ci.methods) if (f->name == "__copy__") hf = f;
			st += hf->retSty && hf->retSty->k == TK::None ? "    ys::op<" + C + "> ys_hk_copy() { " + fns[hf].cpp + "(); return nullptr; }\n" // the hook returns nothing: the copy is None (ch10/copy5)
			    : "    ys::op<" + C + "> ys_hk_copy() { return " + fns[hf].cpp + "(); }\n";
		}
		{ // ruling 2: the destructor runs once (a sweep at exit may have run it), then the fields that hold objects with a destructor go newest first
			std::string kidsRel, dk;
			for (LetStmt *l : allFields(ci)) {
				if (kindOf(l->sty) != K::O) continue;
				if (dtorDirect(l->sty)) kidsRel += (kidsRel.empty() ? "" : ", ") + std::string("ys::kid_of(f_") + l->name.substr(5) + ")";
				dk += "        if (f_" + l->name.substr(5) + ") o.push_back(f_" + l->name.substr(5) + ");\n";
			}
			if (hasDtor) {
				FuncStmt *df = nullptr;
				for (FuncStmt *f : ci.methods) if (f->name == "__destruct__") df = f;
				st += "    ys::Obj *ys_dobj() override { return this; }\n    bool ys_predtor() override { ys_run_dtor(); return true; }\n";
				st += "    void ys_run_dtor() override { if (ddead) return; ddead = true; try { static const std::vector<const char *> _all = {\"Error\"}; ys::TryReg _tr(&_all); " + fns[df].cpp + "(); } catch (ys::Error &_de) { ys::dtor_failed(" + quote(dn(ci.name)) + ", _de); } }\n";
				st += "    void ys_dkids(std::vector<ys::op<ys::Obj>> &o) override;\n"; // out of line: the field classes are complete there
				d += "void " + C + "::ys_dkids(std::vector<ys::op<ys::Obj>> &o) {\n" + dk + "}\n";
			}
			if (cycClasses.count(ci.name)) { // the cycle collector: the objects held directly, and the way to let go of them
				std::string ck, cc;
				for (LetStmt *l : allFields(ci)) {
					K fk = kindOf(l->sty);
					const std::string f = "f_" + l->name.substr(5);
					if (fk == K::O) { ck += "    if (" + f + ") o.push_back(" + f + ".get());\n"; cc += "    " + f + " = nullptr;\n"; }
					else if (fk == K::LO) { ck += "    for (auto &e : " + f + ") if (e) o.push_back(e.get());\n"; cc += "    { auto _t = std::move(" + f + "); " + f + ".clear(); }\n"; }
				}
				st += "    ys::Obj *ys_cobj() override { return this; }\n    void ys_ckids(std::vector<ys::Obj *> &o) override;\n    void ys_cclear() override;\n";
				d += "void " + C + "::ys_ckids(std::vector<ys::Obj *> &o) {\n" + ck + "}\nvoid " + C + "::ys_cclear() {\n" + cc + "}\n";
			}
			// a chain of objects of one class (`next`, `left`, `right`) would be destroyed by recursion, one C++ frame per link: the last such field is unlinked in a loop,
			// a link at a time while this object holds the only reference to it (the order of destruction is not observable without `__destruct__`)
			std::string chain;
			if (!hasDtor && kidsRel.empty())
				for (LetStmt *l : ci.fields)
					if (kindOf(l->sty) == K::O && cppT(l->sty) == "ys::op<" + C + ">") chain = "f_" + l->name.substr(5);
			if (!chain.empty()) {
				st += "    ~" + C + "();\n";
				d += C + "::~" + C + "() { while (" + chain + " && " + chain + ".use_count() == 1) { auto _n = std::move(" + chain + "); " + chain + " = std::move(_n->" + chain + "); } }\n";
			} else if (hasDtor || !kidsRel.empty()) {
				st += "    ~" + C + "();\n";
				d += C + "::~" + C + "() {" + (hasDtor ? " ys_run_dtor();" : "") + (kidsRel.empty() ? "" : " ys::release_kids({" + kidsRel + "});") + " }\n";
			}
		}
		if (isErr) st += "    std::vector<std::string> ys_lineage() const override;\n";
		st += "    const char *ys_cname() const override { return " + quote(dn(ci.name)) + "; }\n";
		st += "    const ys::ClassId *ys_clsid() const override;\n";
		if (gHashCls.count(ci.name)) st += "    std::size_t ys_vhash() const override;\n";
		st += "    bool ys_ideq(const ys::Obj &) const override;\n    std::string ys_str() const override;\n" + std::string(hasInspect(ci) ? "    std::string ys_lstr() const override;\n" : "") + "    ys::op<ys::Obj> ys_clone(ys::Memo &) const override;\n    void ys_deepen_" + ci.name + "(ys::Memo &);\n};\n";
		structs += st;
		// field initialisers: run at the start of every constructor of this class (docs/strict-mode-log-s5.md)
		{
			push();
			FnInfo initFi;
			initFi.cls = &ci;
			initFi.leaf = true;
			cur = &initFi;
			zeroSign = 0;
			std::string body;
			if (!ci.errRoot.empty()) body += "    this->f_message = std::string(); this->f_code = ys::err_code(" + quote(ci.errRoot) + "); this->f_line = 0; this->f_col = 0;\n";
			for (LetStmt *l : ci.fields) {
				K k = kindOf(l->sty);
				if (k == K::G && l->value->type != ExprType::LIST) unsup("list-of-strings field initialised from a non-literal (element sharing not probed)", l->line, l->col);
				Sink sk{"ys::S_FIELD", l->name.substr(5), l->line, l->col};
				body += "    this->f_" + l->name.substr(5) + " = " + convE(l->value, k, sk, l->sty) + ";\n";
			}
			cur = nullptr;
			pop();
			d += "void " + C + "::ys_init_" + ci.name + "() {\n" + body + "}\n";
		}
		// printing: __display__ else __to_string__ (the nearest definition of each, the VM's lookup order), else `<C instance>`
		{
			FuncStmt *disp = nullptr, *tos = nullptr;
			for (CInfo *x : ci.mro) if (!disp)
				for (FuncStmt *f : x->methods) if (f->name == "__display__" && f->params.empty()) { disp = f; break; }
			for (CInfo *x : ci.mro) if (!tos)
				for (FuncStmt *f : x->methods) if (f->name == "__to_string__" && f->params.empty()) { tos = f; break; }
			FuncStmt *use = disp ? disp : isErr ? nullptr : tos; // an error instance ignores __to_string__ (probed)
			d += "std::string " + C + "::ys_str() const {\n";
			if (use && kindOf(use->retSty) != K::S) d += "    ys::DispGuard _dg;\n    const_cast<" + C + " *>(this)->C_" + fns[use].cls->name + "::" + fns[use].cpp + "();\n    ys::raise(\"TypeError\", " + quote(use->name + "() must return a string, got " + vmTypeName(use->retSty, use->line, use->col)) + ", ys::g_disp_line, ys::g_disp_col);\n";
			else if (use) d += "    ys::DispGuard _dg;\n    return const_cast<" + C + " *>(this)->C_" + fns[use].cls->name + "::" + fns[use].cpp + "();\n";
			else if (isErr) d += "    return ys::fmt_err(*this, " + quote(dn(ci.name)) + ");\n";
			else d += "    return \"<" + dn(ci.name) + " instance>\";\n";
			d += "}\n";
			if (hasInspect(ci)) { // LT-B4: inside a container the VM shows __inspect__ (else __display__)
				FuncStmt *insp = nullptr;
				for (CInfo *x : ci.mro) if (!insp)
					for (FuncStmt *f : x->methods) if (f->name == "__inspect__" && f->params.empty()) { insp = f; break; }
				if (!insp || isErr) unsup("__inspect__ with parameters or in an error class", ci.decl ? ci.decl->line : 0, 0);
				if (kindOf(insp->retSty) != K::S) d += "std::string " + C + "::ys_lstr() const {\n    ys::DispGuard _dg;\n    const_cast<" + C + " *>(this)->C_" + fns[insp].cls->name + "::" + fns[insp].cpp + "();\n    ys::raise(\"TypeError\", " + quote("__inspect__() must return a string, got " + vmTypeName(insp->retSty, insp->line, insp->col)) + ", ys::g_disp_line, ys::g_disp_col);\n}\n";
				else d += "std::string " + C + "::ys_lstr() const {\n    ys::DispGuard _dg;\n    return const_cast<" + C + " *>(this)->C_" + fns[insp].cls->name + "::" + fns[insp].cpp + "();\n}\n";
			}
		}
		if (gHashCls.count(ci.name)) { // the VM's ValueHash of an instance (objects.cpp): the class name, then the xor of one hash per (field name, field value) pair
			d += "std::size_t " + C + "::ys_vhash() const {\n    std::size_t fx = 0, ph;\n";
			for (LetStmt *l : allFields(ci)) {
				std::string n = l->name.substr(5);
				TypeP ft = l->sty;
				std::string vh = ft->k == TK::Int ? "std::hash<long long>{}(f_" + n + ")" : ft->k == TK::Float ? "std::hash<double>{}(f_" + n + ")" : ft->k == TK::Bool ? "std::hash<bool>{}(f_" + n + ")" : "std::hash<std::string>{}(f_" + n + ")";
				d += "    ph = std::hash<std::string>{}(" + quote(n) + ");\n    ph ^= (" + vh + " + 0x9e3779b9) + 0x9e3779b9 + (ph << 6) + (ph >> 2);\n    fx ^= ph;\n";
			}
			d += "    std::size_t seed = 0;\n    seed ^= std::hash<std::string>{}(" + quote(dn(ci.name)) + ") + 0x9e3779b9 + (seed << 6) + (seed >> 2);\n    seed ^= fx + 0x9e3779b9 + (seed << 6) + (seed >> 2);\n    return seed;\n}\n";
		}
		// `===` on objects compares the class and every field, deeply (the VM's strictEquals; probed in docs/strict-mode-log-s5.md)
		{
			d += "bool " + C + "::ys_ideq(const ys::Obj &o) const {\n    if (typeid(*this) != typeid(o)) return false;\n    auto &x = " + (ci.fam ? "dynamic_cast" : "static_cast") + "<const " + C + " &>(o);\n    return true";
			std::vector<CInfo *> chain;
			chain.assign(ci.mro.rbegin(), ci.mro.rend());
			if (isErr) d += " && f_message == x.f_message && f_code == x.f_code && f_line == x.f_line && f_col == x.f_col";
			for (CInfo *x : chain)
				for (LetStmt *l : allFields(*x)) d += " && ys::feq(f_" + l->name.substr(5) + ", x.f_" + l->name.substr(5) + ")";
			d += ";\n}\n";
		}
		if (isErr) { // the class, its user ancestors, then the built-in ones (the VM's class chain of an error instance)
			std::string lin;
			std::string root;
			for (CInfo *x : ci.mro) { lin += (lin.empty() ? "" : ", ") + quote(dn(x->name)); if (!x->errRoot.empty()) root = x->errRoot; }
			for (std::string b = root; !b.empty();) {
				lin += ", " + quote(b);
				const ErrorTypeInfo *ei = findErrorType(b);
				b = ei ? ei->parent : std::string();
			}
			d += "std::vector<std::string> " + C + "::ys_lineage() const { return {" + lin + "}; }\n";
		}
		// `$x` of a class with a `__clone__` hook (S17): the hook's result is the copy (once per original: the memo), the fields are not touched
		FuncStmt *cloneHook = nullptr;
		for (FuncStmt *f : ci.methods) if (f->name == "__clone__") cloneHook = f;
		if (cloneHook) {
			bool kin = ci.par != nullptr || !ci.errRoot.empty();
			for (auto &kv : classes) if (kv.second.par == &ci) kin = true;
			if (kin) unsup("__clone__ in a class that inherits or is inherited (the result type would not be the class)", cloneHook->line, cloneHook->col);
			const bool cloneNone = cloneHook->retSty && cloneHook->retSty->k == TK::None && cloneHook->params.empty(); // LT3: the hook runs, then the VM raises (probed: clone_noreturn)
			if (!cloneNone && (!cloneHook->params.empty() || !cloneHook->retSty || cloneHook->retSty->k != TK::Class || cloneHook->retSty->name != ci.name)) unsup("__clone__ that does not return its own class", cloneHook->line, cloneHook->col);
			visitStmts(cloneHook->body, [](Stmt *) {}, [&](Expr *x) {
				if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::DEEP && static_cast<OwnershipExpr *>(x)->expr->type == ExprType::VAR && static_cast<VarExpr *>(static_cast<OwnershipExpr *>(x)->expr)->name == "self")
					unsup("__clone__ that copies self", x->line, x->col);
			});
			if (cloneNone) d += "ys::op<ys::Obj> " + C + "::ys_clone(ys::Memo &) const {\n    const_cast<" + C + " *>(this)->C_" + ci.name + "::" + fns[cloneHook].cpp + "();\n    ys::raise(\"TypeError\", \"__clone__ must return the new object (it returned nothing)\", ys::g_clone_line, ys::g_clone_col);\n}\n";
			else
			d += "ys::op<ys::Obj> " + C + "::ys_clone(ys::Memo &m) const {\n    ys::op<" + C + "> r = const_cast<" + C + " *>(this)->C_" + ci.name + "::" + fns[cloneHook].cpp + "();\n    m.m[this] = r;\n    return r;\n}\n";
			d += "void " + C + "::ys_deepen_" + ci.name + "(ys::Memo &) {}\n";
			// `c++` as a value: the VM copies the old value field by field, without running the hook (probed: ch10/inc4)
			d += "static ys::op<" + C + "> ys_plain_" + ci.name + "(const ys::op<" + C + "> &p) {\n    if (!p) return nullptr;\n    ys::Memo m;\n    auto o = ys::omk<" + C + ">(*p);\n    m.m[p.get()] = o;\n";
			for (LetStmt *l : allFields(ci)) {
				K k = kindOf(l->sty);
				if (k == K::O || k == K::LO) d += "    o->f_" + l->name.substr(5) + " = ys::dp(o->f_" + l->name.substr(5) + ", m);\n";
				else if (k == K::G) d += "    o->f_" + l->name.substr(5) + " = ys::deep(o->f_" + l->name.substr(5) + ");\n";
			}
			d += "    return o;\n}\n";
			protos += "static ys::op<" + C + "> ys_plain_" + ci.name + "(const ys::op<" + C + "> &);\n";
		} else
		// `$x`: a copy of the object whose object fields are copied too
		{
			d += "ys::op<ys::Obj> " + C + "::ys_clone(ys::Memo &m) const {\n    auto o = ys::omk<" + C + ">(*this);\n    m.m[this] = o;\n";
			std::vector<CInfo *> chain;
			chain.assign(ci.mro.rbegin(), ci.mro.rend());
			for (CInfo *x : chain) d += "    o->ys_deepen_" + x->name + "(m);\n";
			d += "    return o;\n}\n";
			d += "void " + C + "::ys_deepen_" + ci.name + "(ys::Memo &m) {\n";
			std::vector<LetStmt *> dfl = allFields(ci);
			for (LetStmt *l : dfl) {
				K k = kindOf(l->sty);
				if (k == K::O || k == K::LO) d += "    f_" + l->name.substr(5) + " = ys::dp(f_" + l->name.substr(5) + ", m);\n";
				else if (k == K::G) d += "    f_" + l->name.substr(5) + " = ys::deep(f_" + l->name.substr(5) + ");\n";
			}
			d += "}\n";
		}
		// factories: argument evaluation, then the object, then the constructor
		std::vector<FuncStmt *> cts = effectiveCtors(&ci);
		if (cts.empty()) {
			ci.factories[nullptr] = "new_" + ci.name + "_0";
			std::string inits;
			std::vector<CInfo *> chain;
			chain.assign(ci.mro.rbegin(), ci.mro.rend());
			for (CInfo *x : chain) inits += "    o->ys_init_" + x->name + "();\n";
			d += "static ys::op<" + C + "> new_" + ci.name + "_0() {\n" + (gcOn ? "    ys::gc_poll();\n" : "") + "    auto o = ys::omk<" + C + ">();\n" + (gcOn ? "    ys::gc_tick();\n" : "") + inits + "    return o;\n}\n";
			protos += "static ys::op<" + C + "> new_" + ci.name + "_0();\n";
		}
		for (size_t i = 0; i < cts.size(); i++) {
			FnInfo &fi = fns[cts[i]];
			std::string nm = "new_" + ci.name + "_" + std::to_string(i);
			ci.factories[cts[i]] = nm;
			std::string args;
			for (size_t k = 0; k < fi.argNames.size(); k++) args += (k ? ", " : "") + fi.argNames[k];
			std::string sig = "static ys::op<" + C + "> " + nm + "(" + fi.params + ")";
			protos += sig + ";\n";
			d += sig + " {\n" + (gcOn ? "    ys::gc_poll();\n" : "") + "    auto o = ys::omk<" + C + ">();\n" + (gcOn ? "    ys::gc_tick();\n" : "");
			for (CInfo *sk : ci.mro) // a class whose constructor skips super().__construct__ (this one or an ancestor): the fields above it do not exist yet
				if (sk->skipSuper)
					for (size_t xi = 1; xi < sk->mro.size(); xi++)
						for (LetStmt *l : allFields(*sk->mro[xi])) d += "    o->h_" + l->name.substr(5) + " = false;\n";
			if (fi.cls != &ci) d += "    o->ys_init_" + ci.name + "();\n"; // inherited constructor: this class's initialisers first
			else if (ci.mro.size() > 1 && !ancHasCtor(&ci)) { // no ancestor constructor: their initialisers run first, root first
				std::vector<CInfo *> chain;
				chain.assign(ci.mro.rbegin(), ci.mro.rend() - 1);
				for (CInfo *x : chain) d += "    o->ys_init_" + x->name + "();\n";
			}
			d += "    o->" + std::string(fi.cls != &ci ? "C_" + fi.cls->name + "::" : "") + fi.cpp + "(" + args + ");\n    return o;\n}\n";
		}
		for (FuncStmt *f : ci.methods) emitFunc(fns[f]);
	}

	bool usesLibs = false; // a library with a signature file is imported: its objects are the VM's, their __destruct__ runs through the VM
	bool libImport(ImportStmt *im) {
		if (!strictLibrary(im->libName)) return false;
		usesLibs = true;
		return true;
	}
	void topStmt(Stmt *s) {
		switch (s->type) {
		case StmtType::FUNC:
			if (static_cast<FuncStmt *>(s)->hasCaptures) unsup("a capture list on a top-level function (only `define lambda function<<...>>` closures are native)", s->line, s->col);
			return;
		case StmtType::CLASS: return;
		case StmtType::IMPORT: {
			auto *im = static_cast<ImportStmt *>(s);
			static const std::set<std::string> ok = {"Math", "Random", "Time", "Os", "System", "Regex", "FileStream", "Vector", "Events", "Serial", "Ffi", "Process", "Json", "Hash", "Encoding", "Csv", "Itertools", "Collections"};
			if (modId.count(im->libName)) { top += "    " + fileImport(im, false) + "\n"; return; }
			if (!ok.count(im->libName) && !libImport(im)) unsup("import of " + im->libName, s->line, s->col);
			return;
		}
		case StmtType::LET: {
			auto *l = static_cast<LetStmt *>(s);
			if (l->name.compare(0, 7, "__ffib_") == 0 || l->name.compare(0, 7, "__ffis_") == 0) { ffiTop(l); return; }
			checkNoCalls(l->value, s);
			std::string body;
			letStmt(l, body, true);
			top += body;
			return;
		}
		case StmtType::MULTI_LET: {
			auto *l = static_cast<MultiLetStmt *>(s);
			for (auto *v : l->values) checkNoCalls(v, s);
			std::string body;
			multiLet(l, body, true);
			top += body;
			return;
		}
		case StmtType::ASSIGN: { // LT3: the second `let g` of the file (see run())
			auto *a = static_cast<AssignStmt *>(s);
			if (!topRebind.count(a)) unsup("top-level statement", s->line, s->col);
			checkNoCalls(a->value, s);
			VarInfo *vi = find(static_cast<VarExpr *>(a->target)->name);
			if (!vi || !vi->global || vi->dyn || vi->boxed || vi->isAlias) unsup("a global declared twice", s->line, s->col);
			Em e = ex(a->value);
			if (e.big && !safeInt(a->value)) unsup("a global declared again with a value that can leave 64 bits", s->line, s->col);
			Sink sk{vi->locked ? "ys::S_LOCKED" : "ys::S_TYPED", static_cast<VarExpr *>(a->target)->name, a->line, a->col};
			top += "    " + vi->cpp + " = " + conv(e, vi->k, sk, a->line, a->col, vi->ty) + ";\n";
			return;
		}
		default: unsup("top-level statement", s->line, s->col);
		}
	}
	// S25: a call in a top-level initialiser of the main file. The VM runs the top level in order: what the call reaches (by name: every function of that name,
	// every constructor of a class, every magic method) must already be defined, and every global it names must already be declared (otherwise the VM raises
	// NameError and the native program would read the zero-initialised global).
	const std::vector<Stmt *> *mainTop = nullptr;
	// S25: a function defined in a function body (no capture list): hoisted to a plain function. The VM defines it when the statement runs and only the code of the enclosing
	// function can call it (probed: another function's call of the name is a NameError), so it must be a direct statement of the body and every call of it must come after
	// the `define` inside that body.
	std::set<FuncStmt *> nestedOk;
	void hoistNested(const std::vector<Stmt *> &program, std::vector<FuncStmt *> &funcs) {
		std::vector<FuncStmt *> roots = funcs;
		for (Stmt *st : program) if (st->type == StmtType::CLASS) {
			auto *c = static_cast<ClassStmt *>(st);
			for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody}) for (Stmt *ms : *body) if (ms->type == StmtType::FUNC) roots.push_back(static_cast<FuncStmt *>(ms));
		}
		std::vector<FuncStmt *> outers = funcs; // top-level functions, then the nested ones found (a nested function may hold another)
		for (size_t oi = 0; oi < outers.size(); oi++) {
			FuncStmt *outer = outers[oi];
			std::vector<FuncStmt *> found;
			visitStmts(outer->body, [&](Stmt *st) { if (st->type == StmtType::FUNC) found.push_back(static_cast<FuncStmt *>(st)); }, [](Expr *) {});
			for (FuncStmt *n : found) {
				size_t idx = 0;
				bool direct = false;
				for (size_t i = 0; i < outer->body.size(); i++) if (outer->body[i] == n) { direct = true; idx = i; }
				if (!direct) unsup("function defined inside a block of a function", n->line, n->col);
				if (n->hasCaptures) unsup("a capture list on a nested function `define function name<<...>>` (only `define lambda function<<...>>` closures are native; use a lambda or run it with ymm)", n->line, n->col);
				std::set<const Expr *> okCalls;
				std::vector<Stmt *> after(outer->body.begin() + idx, outer->body.end());
				visitStmts(after, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::CALL) okCalls.insert(x); });
				int total = 0, ok = 0;
				for (FuncStmt *r : roots) visitStmts(r->body, [](Stmt *) {}, [&](Expr *x) {
					if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == n->name) unsup("a nested function used as a value", x->line, x->col);
					if (x->type == ExprType::CALL && static_cast<CallExpr *>(x)->res && static_cast<CallExpr *>(x)->res->decl == n) { total++; if (okCalls.count(x)) ok++; }
				});
				if (total != ok) unsup("call of a nested function outside its function or before its definition (the VM raises NameError)", n->line, n->col);
				nestedOk.insert(n);
				funcs.push_back(n);
				outers.push_back(n);
				roots.push_back(n);
			}
		}
		rootFuncs = roots;
		progRef = &program;
	}
	// S25: a global list of ints / floats that no code of the program ever resizes, reassigns, aliases or passes on: its elements never move, so `return @g[i]` can hand
	// out a C++ reference (every mention is an index, a length / print / println argument or a method that does not change the list)
	std::vector<FuncStmt *> rootFuncs;
	const std::vector<Stmt *> *progRef = nullptr;
	std::map<std::string, bool> frozenCache;
	bool globalListFrozen(const std::string &g) {
		auto it = frozenCache.find(g);
		if (it != frozenCache.end()) return it->second;
		bool ok = mods.empty() && progRef;
		LetStmt *decl = nullptr;
		if (ok) for (Stmt *st : *progRef) {
			if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->name == g) { if (decl) ok = false; decl = static_cast<LetStmt *>(st); }
			if (st->type == StmtType::MULTI_LET) for (auto &n : static_cast<MultiLetStmt *>(st)->names) if (n == g) ok = false;
		}
		if (ok && (!decl || !decl->sty || bigT(decl->sty) || constNames.count(g))) ok = false;
		if (ok) { K gk = kindOf(decl->sty); if (!(gk == K::LI || gk == K::LF)) ok = false; }
		std::set<Expr *> good;
		auto scan = [&](const std::vector<Stmt *> &body) {
			visitStmts(body, [&](Stmt *st) {
				if (st->type == StmtType::DELETE || st->type == StmtType::MULTI_ASSIGN || st->type == StmtType::MULTI_LET) ok = false;
				if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->name == g && st != decl) ok = false;
				if (st->type == StmtType::FOR_EACH) for (auto &n : static_cast<ForEachStmt *>(st)->loopVars) if (n == g) ok = false;
			}, [&](Expr *x) {
				if (x->type == ExprType::LAMBDA) ok = false;
				if (x->type == ExprType::INDEX) {
					auto *ix = static_cast<IndexExpr *>(x);
					if (ix->base->type == ExprType::VAR && ix->index->type != ExprType::RANGE && ix->index->type != ExprType::SLICE) good.insert(ix->base);
				} else if (x->type == ExprType::CALL) {
					auto *c = static_cast<CallExpr *>(x);
					if (!c->callee && c->res && c->res->kind == Resolved::Builtin && (c->name == "println" || c->name == "print" || c->name == "length")) for (auto *a : c->args) good.insert(a);
				} else if (x->type == ExprType::METHOD_CALL) {
					auto *m = static_cast<MethodCallExpr *>(x);
					if (m->res && m->res->kind == Resolved::BuiltinMethod && !m->res->sig.empty() && m->res->sig[0] != '!') good.insert(m->object);
				}
			});
			visitStmts(body, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == g && !good.count(x)) ok = false; });
		};
		if (ok) {
			for (FuncStmt *r : rootFuncs) {
				for (auto &p : r->params) if (p.name == g) ok = false;
				scan(r->body);
			}
			for (Stmt *st : *progRef) if (st->type != StmtType::FUNC && st->type != StmtType::CLASS) scan({st});
		}
		return frozenCache[g] = ok;
	}
	// `@g[i]` / `g[i]` of such a global in the return of `f`
	bool globalElemRet(const FuncStmt *f, Expr *v) {
		if (v->type != ExprType::INDEX) return false;
		auto *ix = static_cast<IndexExpr *>(v);
		if (ix->base->type != ExprType::VAR || ix->index->type == ExprType::RANGE || ix->index->type == ExprType::SLICE) return false;
		const std::string &g = static_cast<VarExpr *>(ix->base)->name;
		bool shadow = false;
		for (auto &p : f->params) if (p.name == g) shadow = true;
		visitStmts(f->body, [&](Stmt *st) {
			if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->name == g) shadow = true;
			if (st->type == StmtType::FOR_EACH) for (auto &n : static_cast<ForEachStmt *>(st)->loopVars) if (n == g) shadow = true;
		}, [](Expr *) {});
		return !shadow && globalListFrozen(g);
	}
	std::set<const CallExpr *> nameErrCalls; // top-level initialiser calls of a function defined later: NameError when run
	void checkNoCalls(Expr *e, Stmt *at = nullptr) {
		visit(e, [&](Expr *x) {
			if (x->type == ExprType::METHOD_CALL) unsup("call in a top-level initialiser", x->line, x->col);
			if (x->type != ExprType::CALL) return;
			auto *c = static_cast<CallExpr *>(x);
			if (!mainTop || !at || !c->res) unsup("call in a top-level initialiser", x->line, x->col);
			auto k = c->res->kind;
			if (k == Resolved::Builtin || k == Resolved::ModuleFunction) return;
			if (k != Resolved::UserFunction && k != Resolved::Constructor) unsup("call in a top-level initialiser", x->line, x->col);
			std::map<std::string, int> defAt, declAt; // functions and classes: the line of their `define`; globals: the line of their `let`
			std::vector<std::pair<FuncStmt *, int>> all;
			for (Stmt *st : *mainTop) {
				if (st->type == StmtType::FUNC) { defAt[static_cast<FuncStmt *>(st)->name] = st->line; all.push_back({static_cast<FuncStmt *>(st), st->line}); }
				else if (st->type == StmtType::CLASS) {
					auto *cs = static_cast<ClassStmt *>(st);
					defAt[cs->name] = st->line;
					for (auto *body : {&cs->publicBody, &cs->privateBody, &cs->protectedBody})
						for (Stmt *ms : *body) if (ms->type == StmtType::FUNC) all.push_back({static_cast<FuncStmt *>(ms), st->line});
				} else if (st->type == StmtType::LET) { if (!declAt.count(static_cast<LetStmt *>(st)->name)) declAt[static_cast<LetStmt *>(st)->name] = st->line; }
				else if (st->type == StmtType::MULTI_LET) for (auto &n : static_cast<MultiLetStmt *>(st)->names) if (!declAt.count(n)) declAt[n] = st->line;
			}
			if (k == Resolved::UserFunction && defAt.count(c->name) && defAt[c->name] >= at->line && !classes.count(c->name)) {
				// the function is defined after this line: the VM raises NameError here (functions are not hoisted); the arguments must not run code first
				bool plain = true;
				for (auto *a : c->args) visit(a, [&](Expr *y) { if (y->type == ExprType::CALL || y->type == ExprType::METHOD_CALL || y->type == ExprType::SPREAD) plain = false; });
				if (plain) { nameErrCalls.insert(c); return; }
			}
			std::set<const FuncStmt *> seen;
			std::vector<std::pair<FuncStmt *, int>> todo;
			auto addName = [&](const std::string &n) {
				bool cls = classes.count(n) > 0;
				for (auto &fl : all) if (fl.first->name == n || (cls && fl.first->name == "__construct__")) todo.push_back(fl);
			};
			addName(c->name);
			for (auto &fl : all) { const std::string &n = fl.first->name; if (n.size() > 4 && n.compare(0, 2, "__") == 0 && n != "__construct__" && n != "__destruct__") todo.push_back(fl); }
			while (!todo.empty()) {
				auto fl = todo.back();
				todo.pop_back();
				if (!seen.insert(fl.first).second) continue;
				if (fl.second >= at->line) unsup("call in a top-level initialiser of a function defined later (the VM raises NameError)", x->line, x->col);
				visitStmts(fl.first->body, [](Stmt *) {}, [&](Expr *y) {
					if (y->type == ExprType::VAR) {
						auto &n = static_cast<VarExpr *>(y)->name;
						if (declAt.count(n) && declAt[n] >= at->line) unsup("call in a top-level initialiser that reads a global declared later", x->line, x->col);
						if (defAt.count(n) && defAt[n] >= at->line) unsup("call in a top-level initialiser of a function defined later (the VM raises NameError)", x->line, x->col);
					} else if (y->type == ExprType::CALL) addName(static_cast<CallExpr *>(y)->name);
					else if (y->type == ExprType::METHOD_CALL) addName(static_cast<MethodCallExpr *>(y)->method);
				});
			}
			if (defAt.count(c->name) && defAt[c->name] >= at->line) unsup("call in a top-level initialiser of a function defined later (the VM raises NameError)", x->line, x->col);
		});
	}

	// ---------------------------------------------------------------------------------------------- functions
	// ---- closures (docs/closures.md) ----
	static void usedNames(const std::vector<Stmt *> &body, std::set<std::string> &out) { // every variable name a body mentions, nested closures included
		visitStmts(body, [](Stmt *) {}, [&](Expr *x) {
			if (x->type == ExprType::VAR) out.insert(static_cast<VarExpr *>(x)->name);
			else if (x->type == ExprType::LAMBDA) usedNames(static_cast<LambdaExpr *>(x)->body, out);
		});
	}
	// the names that the closures made in `body` hold by reference. A non-const `@a` counts as written whenever the closure runs (the lint guarantees the body writes it on some path),
	// so an analysis of the enclosing function that looks for writes must count every capture of that kind as one.
	static std::set<std::string> capRefNames(const std::vector<Stmt *> &body, bool withConst) {
		std::set<std::string> r;
		visitStmts(body, [](Stmt *) {}, [&](Expr *x) {
			if (x->type != ExprType::LAMBDA) return;
			auto *l = static_cast<LambdaExpr *>(x);
			for (auto &c : l->captures)
				if (c.mode == CopyMode::REF && (withConst || !c.isConst)) { if (c.wildcard) usedNames(l->body, r); else r.insert(c.name); }
		});
		return r;
	}
	static std::set<std::string> capWritten(const std::vector<Stmt *> &body) { return capRefNames(body, false); }
	// the closure only lives where it was made: called at once, or bound by `let f = <lambda>` where `f` is only ever called
	static bool lamLocal(const std::vector<Stmt *> &body, LambdaExpr *l) {
		bool iife = false;
		LetStmt *home = nullptr;
		visitStmts(body, [&](Stmt *st) { if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->value == l) home = static_cast<LetStmt *>(st); },
			[&](Expr *x) { if (x->type == ExprType::CALL && static_cast<CallExpr *>(x)->callee == l) iife = true; });
		if (iife) return true;
		if (!home) return false;
		bool safe = true;
		int lets = 0;
		visitStmts(body, [&](Stmt *st) { if (st->type == StmtType::LET && static_cast<LetStmt *>(st)->name == home->name) lets++; }, [&](Expr *x) {
			if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == home->name) safe = false;
			if (x->type == ExprType::LAMBDA) {
				auto *o = static_cast<LambdaExpr *>(x);
				for (auto &c : o->captures) {
					if (c.name == home->name) safe = false;
					if (c.wildcard) { std::set<std::string> u; usedNames(o->body, u); if (u.count(home->name)) safe = false; }
				}
			}
		});
		return safe && lets == 1;
	}
	// the variables of this body that a closure which may outlive the call holds by reference: they are declared in a heap box
	std::set<std::string> capBox;
	std::set<std::string> capBoxScan(const std::vector<Stmt *> &body) {
		std::set<std::string> r;
		visitStmts(body, [](Stmt *) {}, [&](Expr *x) {
			if (x->type != ExprType::LAMBDA) return;
			auto *l = static_cast<LambdaExpr *>(x);
			bool anyRef = false;
			for (auto &c : l->captures) anyRef |= c.mode == CopyMode::REF;
			if (!anyRef || lamLocal(body, l)) return;
			for (auto &c : l->captures) if (c.mode == CopyMode::REF) { if (c.wildcard) usedNames(l->body, r); else r.insert(c.name); }
		});
		return r;
	}
	bool capBoxParam(const ParamSpec &p) { return capBox.count(p.name) && p.mode != CopyMode::REF && !p.isVariadic && !p.isKwargs && !bigT(p.sty) && !(isCellKind(kindOf(p.sty)) && boxedNames.count(p.name)); }

	// LT8E: every change the statements make to the variable n is `n = v` or `n += v` of the name itself (the VM's string loop keeps the object it started on: an append or a new
	// string is not seen; an in-place method, an index store or a reference could be)
	bool strPlainWrites(const std::vector<Stmt *> &body, const std::string &n) {
		bool ok = true;
		auto rootIs = [&](Expr *e) {
			while (e && (e->type == ExprType::INDEX || e->type == ExprType::GET)) e = e->type == ExprType::INDEX ? static_cast<IndexExpr *>(e)->base : static_cast<GetExpr *>(e)->object;
			return e && e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == n;
		};
		for (auto &w : capWritten(body)) if (w == n) ok = false;
		visitStmts(body, [&](Stmt *st) {
			if (st->type == StmtType::ASSIGN) { Expr *t = static_cast<AssignStmt *>(st)->target; if (rootIs(t) && t->type != ExprType::VAR) ok = false; }
			else if (st->type == StmtType::DELETE) { if (rootIs(static_cast<DeleteStmt *>(st)->target)) ok = false; }
			else if (st->type == StmtType::MULTI_ASSIGN) { for (auto *t : static_cast<MultiAssignStmt *>(st)->targets) if (rootIs(t)) ok = false; }
		}, [&](Expr *x) {
			if (x->type == ExprType::METHOD_CALL && rootIs(static_cast<MethodCallExpr *>(x)->object)) ok = false;
			else if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF && rootIs(static_cast<OwnershipExpr *>(x)->expr)) ok = false;
			else if (x->type == ExprType::LAMBDA) ok = false;
			else if (x->type == ExprType::CALL) {
				auto *c = static_cast<CallExpr *>(x);
				if (c->res && c->res->decl)
					for (size_t i = 0; i < c->args.size() && i < c->res->decl->params.size(); i++)
						if (c->res->decl->params[i].mode == CopyMode::REF && rootIs(c->args[i])) ok = false;
			}
		});
		return ok;
	}
	std::set<std::string> mutatedNames(const std::vector<Stmt *> &body) {
		std::set<std::string> m;
		for (auto &n : capWritten(body)) m.insert(n);
		auto root = [&](Expr *e) {
			while (e && (e->type == ExprType::INDEX || e->type == ExprType::GET)) e = e->type == ExprType::INDEX ? static_cast<IndexExpr *>(e)->base : static_cast<GetExpr *>(e)->object;
			if (e && e->type == ExprType::VAR) m.insert(static_cast<VarExpr *>(e)->name);
		};
		visitStmts(body, [&](Stmt *s) {
			if (s->type == StmtType::ASSIGN) root(static_cast<AssignStmt *>(s)->target);
			else if (s->type == StmtType::DELETE) root(static_cast<DeleteStmt *>(s)->target);
			else if (s->type == StmtType::MULTI_ASSIGN) for (auto *t : static_cast<MultiAssignStmt *>(s)->targets) root(t);
			else if (s->type == StmtType::FOR_EACH) {
				auto *f = static_cast<ForEachStmt *>(s);
				for (auto *c : f->collections) root(c); // a loop over the parameter reads it; conservative only for refs
			}
		}, [&](Expr *x) {
			if (x->type == ExprType::METHOD_CALL) root(static_cast<MethodCallExpr *>(x)->object);
			else if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF) root(static_cast<OwnershipExpr *>(x)->expr);
			else if (x->type == ExprType::INC_DEC) root(static_cast<IncDecExpr *>(x)->expr);
			else if (x->type == ExprType::CALL) {
				auto *c = static_cast<CallExpr *>(x);
				if (c->res && c->res->decl)
					for (size_t i = 0; i < c->args.size() && i < c->res->decl->params.size(); i++)
						if (c->res->decl->params[i].mode == CopyMode::REF) root(c->args[i]);
			}
		});
		return m;
	}

	// `*xs: T` is a tuple at run time. Natively it is a list[T] that the body may only iterate, index, and take the length of
	// (anything else would print or behave as a list): variadicGuard checks that and gives every use of the name the list type.
	TypeP kwargsDict(const ParamSpec &p) { // `**kw: T` is a dict[str, T] (run-time dict, insertion order of the call's keywords)
		if (!p.isKwargs || !p.sty || p.mode == CopyMode::REF || bigT(p.sty) || p.sty->k == TK::Enum) return nullptr;
		K k = kindOf(p.sty);
		if (!(k == K::I || k == K::F || k == K::B || k == K::S || k == K::U)) return nullptr;
		TypeP d = tDict(tStr(), p.sty);
		return kindOf(d) == K::D ? d : nullptr;
	}
	bool dictScalar(TypeP t) { // dict[int | str, int | float | bool | str]: a table of plain values
		if (!t || t->k != TK::Dict || t->args.size() != 2 || bigT(t->args[0]) || bigT(t->args[1])) return false;
		K kk = kindOf(t->args[0]), vk = kindOf(t->args[1]);
		return (kk == K::I || kk == K::S) && (vk == K::I || vk == K::F || vk == K::B || vk == K::S);
	}
	TypeP variadicList(const ParamSpec &p) {
		if (!p.isVariadic || !p.sty || bigT(p.sty) || p.sty->k == TK::Enum) return nullptr;
		K k = kindOf(p.sty);
		return (k == K::I || k == K::F || k == K::B || k == K::S || (k == K::U && kindOf(tList(p.sty)) == K::G)) ? tList(p.sty) : nullptr; // LT8B: a union of scalars / lists: a list of shared cells
	}
	std::set<Expr *> varTuple; // S23: a variadic parameter that is an argument of println / print / typeof: shown as the tuple it is in the VM
	void variadicGuard(FuncStmt *f, const std::string &name, TypeP lt) {
		std::set<Expr *> ok;
		auto isVar = [&](Expr *e) { return e && e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == name; };
		auto allow = [&](Expr *e) { if (isVar(e)) ok.insert(e); };
		visitStmts(f->body, [&](Stmt *st) {
			if (st->type == StmtType::FOR_EACH) for (auto *c : static_cast<ForEachStmt *>(st)->collections) allow(c);
		}, [&](Expr *x) {
			if (x->type == ExprType::CALL && static_cast<CallExpr *>(x)->name == "length" &&static_cast<CallExpr *>(x)->args.size() == 1 && !static_cast<CallExpr *>(x)->callee) allow(static_cast<CallExpr *>(x)->args[0]);
			else if (x->type == ExprType::CALL && !static_cast<CallExpr *>(x)->callee && (static_cast<CallExpr *>(x)->name == "println" || static_cast<CallExpr *>(x)->name == "print" || static_cast<CallExpr *>(x)->name == "typeof")) // S23: printed as a tuple
			{ for (Expr *a : static_cast<CallExpr *>(x)->args) if (isVar(a)) { ok.insert(a); varTuple.insert(a); } }
			else if (x->type == ExprType::CALL && !static_cast<CallExpr *>(x)->callee && static_cast<CallExpr *>(x)->name == "list" && static_cast<CallExpr *>(x)->args.size() == 1) allow(static_cast<CallExpr *>(x)->args[0]); // 8L: `list(songs)`: a copy of the list
			else if (x->type == ExprType::INDEX) allow(static_cast<IndexExpr *>(x)->base);
			else if (x->type == ExprType::METHOD_CALL && static_cast<MethodCallExpr *>(x)->method == "to_list" && static_cast<MethodCallExpr *>(x)->args.empty()) allow(static_cast<MethodCallExpr *>(x)->object);
			else if (x->type == ExprType::COMPREHENSION) {
				auto *c = static_cast<CompExpr *>(x);
				allow(c->iterable);
				for (auto &cl : c->rest) allow(cl.iterable);
			}
		});
		std::vector<Expr *> uses;
		visitStmts(f->body, [&](Stmt *st) {
			auto root = [&](Expr *e) {
				while (e && e->type == ExprType::INDEX) e = static_cast<IndexExpr *>(e)->base;
				if (isVar(e)) unsup("a variadic parameter that is assigned to", st->line, st->col);
			};
			if (st->type == StmtType::ASSIGN) root(static_cast<AssignStmt *>(st)->target);
			else if (st->type == StmtType::DELETE) root(static_cast<DeleteStmt *>(st)->target);
			else if (st->type == StmtType::MULTI_ASSIGN) for (auto *t : static_cast<MultiAssignStmt *>(st)->targets) root(t);
		}, [&](Expr *x) { if (isVar(x)) uses.push_back(x); });
		for (Expr *u : uses) {
			if (!ok.count(u)) unsup("a variadic parameter used as a whole (only a loop, an index and length() are native)", u->line, u->col);
			u->sty = lt;
		}
	}
	std::string paramDecl(const ParamSpec &p, const std::set<std::string> &mut, int line, int col) {
		K k = kindOf(p.sty);
		if (k == K::N && p.sty && p.sty->k == TK::None && p.mode != CopyMode::REF && !p.isVariadic && !p.isKwargs) return "std::nullptr_t v_" + p.name; // LT2: a parameter of type None
		if (k == K::X || k == K::N || k == K::TO || objKeyed(p.sty)) unsup("parameter type " + (p.sty ? p.sty->str() : std::string("?")), line, col);
		if (k == K::VC || k == K::TL) unsup("vector or list-tuple parameter", line, col);
		if ((p.isVariadic || p.isKwargs) && k != K::I && k != K::F && k != K::B && k != K::S && !(k == K::U && (variadicList(p) || kwargsDict(p)))) unsup("variadic parameter of type " + p.sty->str(), line, col);
		if (p.isKwargs) {
			TypeP dt = kwargsDict(p);
			if (!dt) unsup("keyword-collecting parameter of type " + (p.sty ? p.sty->str() : std::string("?")), line, col);
			return (mut.count(p.name) ? cppT(dt) + " v_" : "const " + cppT(dt) + " &v_") + p.name;
		}
		if (p.isVariadic) {
			TypeP lt = variadicList(p);
			if (!lt) unsup("variadic parameter of type " + (p.sty ? p.sty->str() : std::string("?")), line, col);
			return cppT(lt) + " v_" + p.name; // the callee owns a copy of the arguments
		}
		std::string t = cppK(k, p.sty);
		bool boxed = isCellKind(k) && boxedNames.count(p.name);
		if (p.mode == CopyMode::DEEP && k == K::G && deepScalarList(p.sty) && !boxed && !capBoxParam(p)) { /* 8D: the callee copies the cells at the top of its body (prologue) */ }
		else if (p.mode == CopyMode::DEEP && (k == K::G || k == K::D || k == K::SE || k == K::FN)) unsup("a `$` parameter that holds objects or shared cells (the VM copies the argument, with its __clone__ hook)", line, col); // S17: it was passed as the caller's object
		if (bigT(p.sty)) {
			if (p.mode == CopyMode::REF) unsup("a reference parameter of type bigint", line, col);
			return "ys::I pi_" + p.name; // owned by the callee: turned into a ys::IOwn (a BigInt) at the top of its body
		}
		if (p.mode == CopyMode::REF) {
			if (boxed) unsup("a reference parameter that is put in a list", line, col);
			if (constRefP.count(&p) || (p.isConst && k == K::U)) return "const " + t + " &v_" + p.name; // 8J: `@const x: int | list[int]`: the call binds a converted copy
			return t + " &v_" + p.name;
		}
		if (capBoxParam(p)) return t + " pi_" + p.name; // moved into a heap box at the top of the function (a closure holds it by reference)
		if (k == K::D || k == K::T || k == K::SE || k == K::FN || k == K::NM || k == K::U) return mut.count(p.name) ? t + " v_" + p.name : "const " + t + " &v_" + p.name;
		if (boxed) return t + " pi_" + p.name; // copied into a shared cell at the top of the function
		if (isCellKind(k)) return mut.count(p.name) ? t + " v_" + p.name : "const " + t + " &v_" + p.name;
		return t + " v_" + p.name;
	}

	static bool deepScalarList(TypeP t) { // list[str], list[list[int]], ...: shared cells without objects
		if (!t || t->k != TK::List || t->args.size() != 1) return false;
		TypeP e = t->args[0];
		return e && (e->k == TK::Str || e->k == TK::Int || e->k == TK::Float || e->k == TK::Bool || deepScalarList(e));
	}
	std::set<std::string> intRangeVars; // S21: const range variables whose bounds are all ints (the checker types every element of a range as int; a float range would print floats)
	bool intRangeExpr(Expr *e) {
		auto isInt = [&](Expr *x) { return !x || (x->sty && (x->sty->k == TK::Int)); };
		if (e->type == ExprType::RANGE) { auto *r = static_cast<RangeExpr *>(e); return isInt(r->start) && isInt(r->end) && isInt(r->step); }
		if (e->type == ExprType::CALL) { auto *c = static_cast<CallExpr *>(e); if (c->name != "range" || c->callee) return false; for (auto *a : c->args) if (!isInt(a)) return false; return true; }
		if (e->type == ExprType::VAR) return intRangeVars.count(static_cast<VarExpr *>(e)->name) > 0;
		return false;
	}
	// S22: the checker types a range's elements from its bounds (`range[int]` / `range[float]`); a declared `range` (no element type) is still refused where its elements matter
	bool rangeKnown(Expr *e) { if (e->type == ExprType::METHOD_CALL && (static_cast<MethodCallExpr *>(e)->method == "reverse" || static_cast<MethodCallExpr *>(e)->method == "copy") && rangeKnown(static_cast<MethodCallExpr *>(e)->object)) return true; /* 8L: a reversed range keeps its bounds' type */ return (e->sty && (e->sty->k == TK::Class || e->sty->k == TK::Bytes)) || (e->sty && e->sty->k == TK::Range && !e->sty->args.empty()) || intRangeExpr(e); }
	// S24: the copy of a plain function whose parameters in `mask` are reference parameters (for the call sites that write `@` there)
	std::map<std::pair<const FuncStmt *, unsigned>, FuncStmt *> variantF;
	std::vector<FuncStmt *> pendingVariants;
	FnInfo *refVariant(FnInfo &base, unsigned mask, int line, int col) {
		auto key = std::make_pair((const FuncStmt *)base.f, mask);
		auto it = variantF.find(key);
		if (it != variantF.end()) return &fns[it->second];
		if (base.cls || base.f->isCached || base.retRef || base.retElem >= 0 || base.f->returnsRef || base.f->hasCaptures || !base.f->defaultRetArgs.empty()) unsup("an @ argument to a parameter that is not a reference parameter (this function)", line, col);
		FuncStmt *nf = new FuncStmt(*base.f);
		for (size_t i = 0; i < nf->params.size() && i < 31; i++) if (mask & (1u << i)) nf->params[i].mode = CopyMode::REF;
		FnInfo fi = base;
		fi.f = nf;
		fi.cpp = base.cpp + "_r" + std::to_string(mask);
		fi.params.clear();
		fi.argNames.clear();
		fi.cref.clear();
		prepFn(fi);
		if (funcFile.count(base.f)) funcFile[nf] = funcFile[base.f];
		fns[nf] = fi;
		variantF[key] = nf;
		pendingVariants.push_back(nf);
		return &fns[nf];
	}
	// LT1: the copy of a plain function whose reference parameters in `mask` are bound to a const variable of the caller: reads work, a write raises ConstError
	std::set<const ParamSpec *> constRefP; // LT1: the reference parameters (of a constVariant copy) bound to a const variable of the caller
	FnInfo *constVariant(FnInfo &base, unsigned mask, int line, int col) {
		auto key = std::make_pair((const FuncStmt *)base.f, 0x80000000u | mask);
		auto it = variantF.find(key);
		if (it != variantF.end()) return &fns[it->second];
		if (base.cls || base.f->isCached || base.retRef || base.retElem >= 0 || base.f->returnsRef || base.f->hasCaptures || !base.f->defaultRetArgs.empty()) unsup("a const variable passed with @ (the VM raises ConstError)", line, col);
		for (size_t i = 0; i < base.f->params.size() && i < 31; i++) if (mask & (1u << i)) {
			const std::string &pn = base.f->params[i].name;
			bool bad = false;
			visitStmts(base.f->body, [&](Stmt *st) {
				if (st->type == StmtType::ASSIGN) { auto *a = static_cast<AssignStmt *>(st); if (a->target->type == ExprType::VAR && static_cast<VarExpr *>(a->target)->name == pn && a->op != TokenType::ASSIGN) { Expr *r = a->value; if (!(r->type == ExprType::NUMBER || r->type == ExprType::STRING || r->type == ExprType::BOOL || r->type == ExprType::VAR)) bad = true; } }
				if (st->type == StmtType::MULTI_ASSIGN || st->type == StmtType::FUNC) bad = true;
			}, [&](Expr *x) {
				if (x->type == ExprType::LAMBDA || x->type == ExprType::OWNERSHIP || x->type == ExprType::INC_DEC) bad = true;
				if (x->type == ExprType::METHOD_CALL && static_cast<MethodCallExpr *>(x)->object->type == ExprType::VAR && static_cast<VarExpr *>(static_cast<MethodCallExpr *>(x)->object)->name == pn) bad = true;
			});
			if (bad) unsup("a const variable passed with @ to a parameter the function uses in another way than reading or assigning", line, col);
		}
		FuncStmt *nf = new FuncStmt(*base.f);
		for (size_t i = 0; i < nf->params.size() && i < 31; i++) if (mask & (1u << i)) constRefP.insert(&nf->params[i]);
		FnInfo fi = base;
		fi.f = nf;
		fi.cpp = base.cpp + "_c" + std::to_string(mask);
		fi.params.clear();
		fi.argNames.clear();
		fi.cref.clear();
		prepFn(fi);
		if (funcFile.count(base.f)) funcFile[nf] = funcFile[base.f];
		fns[nf] = fi;
		variantF[key] = nf;
		pendingVariants.push_back(nf);
		return &fns[nf];
	}
	// speed 3b: value-range facts (strict_range.hpp), accumulated over the functions emitted so far (the nodes are unique to their function)
	rng::Facts rf;
	bool proofsOn = std::getenv("YS_NO_PROOFS") == nullptr;
	std::map<const void *, std::string> verFlags; // B8: accesses a counted loop proved inside the list once, before the loop: IndexExpr -> the name of its flag
	std::map<const FuncStmt *, std::pair<int, long long>> recInfo; // B4: functions whose depth is bounded by a decreasing int parameter: (parameter, lowest value at a self call)
	std::map<std::string, std::set<size_t>> refPosMap;
	bool refPosBuilt = false;
	void computeFacts(FuncStmt *f) {
		if (!proofsOn) return;
		if (!refPosBuilt) {
			refPosBuilt = true;
			for (auto &kv : fns) for (size_t i = 0; i < kv.first->params.size(); i++) if (kv.first->params[i].mode == CopyMode::REF) refPosMap[kv.first->name].insert(i);
		}
		rng::Hooks h;
		h.refParam = [&](const std::string &n, size_t pos) { auto it = refPosMap.find(n); return it != refPosMap.end() && it->second.count(pos) > 0; };
		bool userCode = false, userNoSelf = false; // anything that can run user code or hold an object: a list parameter could then be changed behind the function's back
		visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) {
			if (x->sty && (x->sty->k == TK::Class || x->sty->k == TK::ClassObj)) userCode = true;
			if (x->sty && (x->sty->k == TK::Class || x->sty->k == TK::ClassObj)) userNoSelf = true;
			if ((x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL || x->type == ExprType::BINARY || x->type == ExprType::LAMBDA) && x->res && x->res->kind != Resolved::Builtin && x->res->kind != Resolved::BuiltinMethod && x->res->kind != Resolved::ModuleFunction && x->res->kind != Resolved::EnumMember) {
				userCode = true;
				if (!(x->type == ExprType::CALL && x->res->kind == Resolved::UserFunction && x->res->decl == f)) userNoSelf = true;
			}
			if ((x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL) && !x->res) userCode = userNoSelf = true;
			if (x->type == ExprType::LAMBDA) userCode = userNoSelf = true;
		});
		bool otherCalls = false; // B4: the only calls are to itself and to built-ins (nothing else counts a frame)
		visitStmts(f->body, [](Stmt *st) { (void)st; }, [&](Expr *x) {
			if (x->type != ExprType::CALL && x->type != ExprType::METHOD_CALL) return;
			bool self = x->type == ExprType::CALL && x->res && x->res->kind == Resolved::UserFunction && x->res->decl == f;
			bool bi = x->res && (x->res->kind == Resolved::Builtin || x->res->kind == Resolved::BuiltinMethod || x->res->kind == Resolved::ModuleFunction);
			if (!self && !bi) otherCalls = true;
		});
		bool nested = false;
		visitStmts(f->body, [&](Stmt *st) { if (st->type == StmtType::FUNC || st->type == StmtType::CLASS || st->type == StmtType::TRY) nested = true; }, [](Expr *) {});
		rng::Facts nf = rng::analyze(f, f->params, f->body, h, userCode);
		if (std::getenv("YS_DEBUG_PROOFS")) fprintf(stderr, "proofs %s: rec=%d user=%d other=%d nested=%d\n", f->name.c_str(), (int)nf.recOk, (int)userCode, (int)otherCalls, (int)nested);
		if (nf.recOk && !userNoSelf && !otherCalls && !nested) recInfo[f] = {nf.recParam, nf.recLo};
		for (auto *p : nf.safe) rf.safe.insert(p);
		for (auto *p : nf.nonneg) rf.nonneg.insert(p);
		for (auto *p : nf.inb) rf.inb.insert(p);
		for (auto &kv : nf.cand) rf.cand[kv.first] = kv.second;
	}
	// a list access the range analysis proved inside the list: no bounds check (ys::atu), else the checked one
	std::string atR(const std::string &base, const std::string &iv, const std::string &where, const void *ix, bool bigIdx) {
		if (proofsOn && !bigIdx && rf.inb.count(ix)) return "ys::atu(" + base + ", " + iv + ")";
		auto vf = verFlags.find(ix);
		if (proofsOn && !bigIdx && vf != verFlags.end()) return "(" + vf->second + " ? ys::atu(" + base + ", " + iv + ") : ys::at(" + base + ", " + iv + ", " + where + "))";
		return "ys::at(" + base + ", " + iv + ", " + where + ")";
	}
	std::string atW(const std::string &base, const std::string &iv, const std::string &where, const void *ix) {
		if (proofsOn && rf.inb.count(ix)) return "ys::atu(" + base + ", " + iv + ")";
		auto vf = verFlags.find(ix);
		if (proofsOn && vf != verFlags.end()) return "(" + vf->second + " ? ys::atu(" + base + ", " + iv + ") : ys::at_w(" + base + ", " + iv + ", " + where + "))";
		return "ys::at_w(" + base + ", " + iv + ", " + where + ")";
	}
	// --int-overflow=raise|wrap: both operands are plain native ints (a `bigint` or an operand that can already be a BigInt keeps the generic path)
	bool intModeOn(const Em &L, const Em &R, TypeP lt, TypeP rt) {
		return gIntOverflow && L.k == K::I && R.k == K::I && !L.big && !R.big && lt && rt && lt->k == TK::Int && rt->k == TK::Int;
	}
	// B7: the plain local lists a loop body appends to once per turn (a statement of the body itself, not inside an `if` or an inner loop): their C++ names, to reserve room before the loop
	std::vector<std::string> appendsOf(const std::vector<Stmt *> &body) {
		std::vector<std::string> r;
		if (!proofsOn) return r;
		std::set<std::string> declared;
		visitStmts(body, [&](Stmt *st) { if (st->type == StmtType::LET) declared.insert(static_cast<LetStmt *>(st)->name); }, [](Expr *) {});
		for (Stmt *st : body) {
			if (!st || st->type != StmtType::EXPR) continue;
			Expr *x = static_cast<ExprStmt *>(st)->expr;
			if (!x || x->type != ExprType::METHOD_CALL) continue;
			auto *m = static_cast<MethodCallExpr *>(x);
			if (m->method != "append" || m->args.size() != 1 || m->object->type != ExprType::VAR) continue;
			const std::string &n = static_cast<VarExpr *>(m->object)->name;
			VarInfo *vi = find(n);
			if (!vi || declared.count(n) || vi->boxed || vi->dyn || vi->viaRef || vi->refElem || vi->borrowed || vi->eref || vi->isAlias || vi->cpp.empty()) continue;
			if (!(vi->k == K::LI || vi->k == K::LF || vi->k == K::LB || vi->k == K::G)) continue;
			if (std::find(r.begin(), r.end(), vi->cpp) == r.end()) r.push_back(vi->cpp);
		}
		return r;
	}
	bool cellMode = false; // generics v5 (5a): emitting the `__cell` twin of an instance (it returns the element cell)
	bool slotMode = false; // S24: emitting the `__slot` variant of a function that returns an element reference
	void emitFunc(FnInfo &fi) {
		if (fi.retElem >= 0 && !slotMode) { emitFunc0(fi); slotMode = true; emitFunc0(fi); slotMode = false; return; }
		if (fi.cellTwin && !cellMode && !fi.cls) { emitFunc0(fi); cellMode = true; try { emitFunc0(fi); } catch (...) { cellMode = false; throw; } cellMode = false; return; }
		emitFunc0(fi);
	}
	void emitFunc0(FnInfo &fi) {
		FuncStmt *f = fi.f;
		computePure();
		borrowSet = borrowNames(f, fi);
		stackSet = stackObjects(f);
		intRangeVars.clear();
		std::string prologue;
		tryCatches.clear();
		refNames.clear();
		computeFacts(f);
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
			v.cpp = "v_" + p.name;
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
			if (bigT(p.sty)) { v.dyn = true; v.typedBig = true; prologue += "    ys::IOwn v_" + p.name + "(ys::to_bg(pi_" + p.name + "));\n"; }
			if (p.mode == CopyMode::DEEP && v.k == K::G && deepScalarList(p.sty) && !v.boxed && !capBoxParam(p) && mutatedNames(f->body).count(p.name)) prologue += "    v_" + p.name + " = ys::deep(v_" + p.name + ");\n"; // `$p`: the callee's own cells
			if (v.boxed) prologue += "    auto v_" + p.name + " = ys::mkc<" + cppK(v.k, p.sty) + ">(std::move(pi_" + p.name + "));\n";
			else if (capBoxParam(p)) {
				std::string T = cppK(v.k, p.sty);
				v.box = "bx_v_" + p.name;
				v.capBoxed = true;
				prologue += "    auto " + v.box + " = std::make_shared<" + T + ">(std::move(pi_" + p.name + "));\n    " + T + " &v_" + p.name + " = *" + v.box + ";\n";
			}
			scopes.back()[p.name] = v;
		}
		std::string sig;
		// GCC treats a function that only `main` calls as run-once and then optimises its loops for size (a constant `%` stays an idiv: 2.5x on a matrix product)
		const char *hotAttr = "__attribute__((hot)) ";
		if (fi.cls) sig = std::string(hotAttr) + (fi.isCtor ? std::string("void") : fi.wide ? std::string("ys::Num") : cppK(fi.ret, fi.retTy) + (fi.retFld ? " &" : "")) + " C_" + fi.cls->name + "::" + fi.cpp + "(" + fi.params + ")";
		else {
			sig = slotMode ? std::string("static ") + hotAttr + "size_t " + fi.cpp + "__slot(" + fi.params + ")" : cellMode ? std::string("static ") + hotAttr + "ys::Cp<" + cppK(fi.ret, fi.retTy) + "> " + fi.cpp + "__cell(" + fi.params + ")" : std::string("static ") + hotAttr + cppK(fi.ret, fi.retTy) + (fi.retRef ? " &" : "") + " " + fi.cpp + "(" + fi.params + ")";
			protos += sig + ";\n";
		}
		cur = &fi;
		zeroSign = 0;
		std::string body;
		if (!f->ffiKey.empty()) body = ffiBody(f);
		else block(f->body, body, 1);
		pop();
		std::string inner;
		inner += std::string(pendOn ? "    ys::PendGuard _pg;\n" : "") + (fi.leaf ? "    ys::leaf_check();\n" : "    ys::Frame _frame;\n" + std::string(gcOn ? "    ys::gc_poll();\n" : ""));
		if (fi.isCtor) inner += "    ys_init_" + fi.cls->name + "();\n";
		else if (fi.cls && needsKeep(f)) inner += "    ys::op<ys::Obj> _keep(this);\n";
		if (funcFile.count(f)) inner += "    ys::FileScope _fsc(" + quote(funcFile[f]) + ");\n";
		inner += prologue + body;
		if (fi.ret == K::P) inner += "    return std::nullopt;\n";
		else if (fi.ret != K::N) inner += fallOff(f, fi, "    ");
		auto rit = recInfo.find(f);
		bool plainParams = true;
		for (auto &p : f->params) { K pk = kindOf(p.sty); if (!((pk == K::I && !bigT(p.sty)) || pk == K::F || pk == K::B) || p.mode == CopyMode::REF || p.isVariadic || p.isKwargs) plainParams = false; }
		if (proofsOn && rit != recInfo.end() && plainParams && !f->isCached && !fi.cls && !fi.leaf && !pendOn && !gcOn && prologue.empty() && !slotMode && !cellMode && !funcFile.count(f) && !fi.retRef && fi.retElem < 0 && fi.ret != K::P) {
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
			for (size_t i = 0; i < f->params.size(); i++) args += (i ? ", " : "") + std::string("v_") + f->params[i].name;
			defs += usig + " {\n" + ub + tail + "}\n";
			inner = "    if (ys::rec_ok(v_" + f->params[rit->second.first].name + ", " + std::to_string(rit->second.second) + "LL)) return " + un + "(" + args + ");\n" + inner;
		}
		if (f->isCached) defs += sig + " {\n" + memoWrap(f->params, fi.ret, fi.retTy, inner, "    ", false) + "}\n";
		else defs += sig + " {\n" + inner + "}\n";
		cur = nullptr;
		capBox.clear();
	}
	std::string typeWord(K k, TypeP t = nullptr) {
		switch (k) {
		case K::I: return bigT(t) ? "bigint()" : "int()";
		case K::F: return "float()";
		case K::B: return "bool()";
		case K::S: return "string()";
		case K::FX: return std::string(t ? fwName(fxK(t)) : "int8") + "()";
		default: return "list()";
		}
	}

	// ---------------------------------------------------------------------------------------------- statements
	std::string ind(int n) { return std::string(4 * n, ' '); }

	std::vector<std::pair<const std::vector<Stmt *> *, size_t>> blkPos; // the statement being emitted in each enclosing block
	struct ScopeMk { std::string name; size_t loopDepth; };
	std::vector<ScopeMk> smStack; // the ys::tk::ScopeMark objects of the blocks being emitted (task handles live there: an early exit marks them)
	static bool taskHandleType(TypeP t) { return t && ((t->k == TK::Class && tkName(t->name)) || (t->k == TK::List && t->args.size() == 1 && t->args[0]->k == TK::Class && tkName(t->args[0]->name))); }
	void block(const std::vector<Stmt *> &ss, std::string &out, int depth) {
		const size_t smBase = smStack.size();
		bool smDone = false;
		for (size_t i = 0; i < ss.size(); i++) {
			if (gSpawnTicks && !smDone && ss[i]->type == StmtType::LET && taskHandleType(static_cast<LetStmt *>(ss[i])->sty)) {
				smDone = true;
				smStack.push_back({"_sm" + std::to_string(++uniq), loops.size()});
				out += ind(depth) + "ys::tk::ScopeMark " + smStack.back().name + ";\n";
			}
			blkPos.push_back({&ss, i}); stmt(ss[i], out, depth); blkPos.pop_back();
		}
		smStack.resize(smBase);
	}
	// a reference to an element of a list held in a field stays a C++ reference into the vector: it is sound while nothing can resize or replace that vector, so from the
	// statement after the binding to the last one that mentions the alias there may be no user code, no resizing method, no store into a list place
	bool elemRefSafe(const std::string &alias) {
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
	void scoped(const std::vector<Stmt *> &ss, std::string &out, int depth) {
		push();
		block(ss, out, depth);
		pop();
	}

	// the value of e converted for a store into a variable of kind `want`
	std::string conv(Em e, K want, const Sink &sk, int line, int col, TypeP wty = nullptr) {
		if (want == K::P) { // `T | None`: None, an optional of the same type, or a T
			if (!wty || !optInner(wty)) unsup("optional store without its type", line, col);
			if (e.k == K::NL) return cppT(wty) + "()";
			if (e.k == K::P) return e.c;
			if (e.k == K::N && e.ty && e.ty->k == TK::None) return "(" + e.c + ", " + cppT(wty) + "())"; // the value of a call that returns nothing is None
			Sink osk = sk; // the VM words a failed store into `int | None` differently from one into `int`
			std::string kd = sk.kind;
			osk.kind = kd == "ys::S_TYPED" ? "ys::S_OTYPED" : kd == "ys::S_PARAM" ? "ys::S_OPARAM" : kd == "ys::S_RETURN" ? "ys::S_ORETURN" : kd == "ys::S_FIELD" ? "ys::S_OFIELD" : sk.kind;
			if (osk.kind == "ys::S_LOCKED" || osk.kind == "ys::S_ELEM") unsup("optional store through this sink", line, col);
			return cppT(wty) + "(" + conv(e, kindOf(optInner(wty)), osk, line, col, optInner(wty)) + ")";
		}
		if (want == K::RG && wty && wty->k == TK::Any) return vOf(e, line, col); // the parameter of `length` as a value: any sized argument, handed to the VM as it is
		if (want == K::I && bigT(wty)) { // a declared bigint place takes an int or a BigInt as it is (the coercion to a BigInt happens at parameter entry and result: to_bg)
			if (e.k == K::B) return "ys::mk((long long)(" + e.c + "))";
			if (e.k != K::I) unsup("conversion to bigint", line, col);
			return e.big ? e.c : "ys::mk(" + e.c + ")";
		}
		if (want == K::I) {
			if (e.k == K::B) return "(long long)(" + e.c + ")";
			if (e.k == K::FX && e.ty && fxK(e.ty) != FW_NONE && !fwIsFloat(fxK(e.ty)) && fxK(e.ty) != FW_U64) return "(long long)(" + e.c + ")"; // a range bound of a fixed-width kind (the checker allows no other store of one into an int)
			if (e.k != K::I) unsup("conversion to int", line, col);
			if (ftOk(e)) return ftSink(e, sk.args(), sk.raw);
			return e.big ? "ys::to_int(" + e.c + ", " + sk.args() + ")" : e.c;
		}
		if (want == K::F) {
			if (e.k == K::F) return e.c;
			if (e.k == K::I) return e.big ? "ys::tof(" + e.c + ")" : "(double)(" + e.c + ")";
			if (e.k == K::B) return "(double)(" + e.c + ")";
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
			if (e.k == K::U) return e.ty && cppT(e.ty) == T ? e.c : "ys::to_un<" + T + ">(" + e.c + ")"; // widening: every alternative of the source is one of the target
			if (e.k == K::NL) {
				if (!hasMember(wty, TK::None)) unsup("None into a union without None", line, col);
				return "ys::to_un_none<" + T + ">()";
			}
			if (e.k == K::P) return "ys::to_un<" + T + ">(" + e.c + ")";
			if (e.k == K::O && isClassUnion(wty)) {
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
			if (isList(e.k) || e.k == K::D) { for (auto *m : wty->args) if (flatListT(m) && kindOf(m) == e.k && cppT(m) == cppT(e.ty)) return T + "(std::in_place_type<" + altCpp(m) + ">, ys::mkc<" + cppT(m) + ">(" + e.c + "))"; } // LT8B: a list into a union with a list member: a new cell with a copy (the VM copies on let, parameter, result)
			if (e.big && e.k == K::I && hasMember(wty, TK::Float)) return "ys::to_un_num<" + T + ">(ys::num_store(" + e.c + "))"; // a BigInt stored into a union with a float member becomes that float (probed)
			if (e.k == K::I && hasMember(wty, TK::BigInt) && !hasMember(wty, TK::Float)) return "ys::to_un_int<" + T + ">(" + (e.big ? e.c : "ys::mk(" + e.c + ")") + ")"; // 8L
			if (e.big) unsup("bigint into a union of scalars", line, col);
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
			bool ok = (e.k == K::RG && (!e.ty || isWideUnion(e.ty))) || (e.k == K::FX && e.ty && !fwIsFloat(fxK(e.ty))) || (e.k == K::I && e.big);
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
	// LT8B: a list into a union with a list member: a new cell holding a copy (a let, a parameter, a result copy the container), or with `share` the shared cell
	// of a variable / element (a list literal, append: the VM puts the very object there)
	std::string unList(Expr *x, TypeP wty, bool share) {
		for (auto *m : wty->args)
			if (flatListT(m) && cppT(m) == cppT(x->sty)) return cppT(wty) + "(std::in_place_type<" + altCpp(m) + ">, " + (share ? handle(x, m) : "ys::mkc<" + cppT(m) + ">(" + ex(x).c + ")") + ")";
		unsup("list of another type into a union", x->line, x->col);
	}
	std::string convE(Expr *x, K want, const Sink &sk, TypeP wty = nullptr) {
		bool negLit = x->type == ExprType::BINARY && static_cast<BinExpr *>(x)->unary && static_cast<BinExpr *>(x)->op == TokenType::MINUS && static_cast<BinExpr *>(x)->right->type == ExprType::NUMBER; // `-3`
		NumberExpr *litN = x->type == ExprType::NUMBER ? static_cast<NumberExpr *>(x) : negLit ? static_cast<NumberExpr *>(static_cast<BinExpr *>(x)->right) : nullptr;
		if (wty && isFxUnion(wty) && litN && !litN->fw) { // the VM stores a plain number: its enforceType picks the member (the checker typed the literal as one of them)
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

	// ---- S18: type tests and `as` bindings on unions of scalars and optionals
	static std::string altCpp(TypeP a) { return tupleAlt(a) ? cppT(a) : flatListT(a) ? "ys::Cp<" + cppT(a) + ">" : a->k == TK::Class ? "ys::op<C_" + a->name + ">" : a->k == TK::BigInt ? "ys::Num" : a->k == TK::Int ? "long long" : a->k == TK::Float ? "double" : a->k == TK::Bool ? "bool" : a->k == TK::Str ? "std::string" : "std::monostate"; }
	std::set<LetStmt *> asElide; // an `as n` of a string that is never written, in a block where its source does not change: n is a const reference, not a copy
	static bool tagKind(K k) { return k == K::N || k == K::U || k == K::P || k == K::NM || k == K::I || k == K::F || k == K::B || k == K::S || k == K::NL; }
	// one tag test per member that passes: `v is int` on `int | str` is one std::holds_alternative
	// a json value read by name or by index of one (`d["o"]`, `l[0]`): reading it twice (the test, then the `as` binding) changes nothing; the index and the element can only raise
	static bool jsonPure(Expr *x) {
		if (!x || !x->sty || x->sty->k != TK::Json) return false;
		if (x->type == ExprType::VAR) return true;
		if (x->type != ExprType::INDEX) return false;
		auto *ix = static_cast<IndexExpr *>(x);
		return jsonPure(ix->base) || (ix->base && ix->base->sty && jsonT(ix->base->sty) && ix->base->sty->k != TK::Json && ix->base->type == ExprType::VAR && (ix->index->type == ExprType::STRING || ix->index->type == ExprType::NUMBER || ix->index->type == ExprType::VAR));
	}
	Em tagTest(const StrictTest &t, int line, int col) {
		TypeP st = t.src->sty;
		if (!st) unsup("type test without a type", line, col);
		if (effectful(t.src) && !jsonPure(t.src)) unsup("type test of a value with effects", line, col);
		Em L = ex(t.src);
		auto yes = [&](TypeP a) { return t.pick(a) != t.neg; };
		std::string c;
		if (L.k == K::U) {
			TypeP ut = L.ty ? L.ty : st;
			if (ut->k != TK::Union) unsup("type test on this union", line, col);
			std::string orr;
			for (TypeP a : ut->args)
				if (yes(a)) orr += (orr.empty() ? "" : " || ") + std::string("std::holds_alternative<") + altCpp(a) + ">(" + L.c + ")";
			c = orr.empty() ? "false" : orr;
		} else if (L.k == K::P) {
			TypeP inner = st->k == TK::Union ? optInner(st) : nullptr;
			if (!inner) unsup("type test on this optional", line, col);
			bool yi = yes(inner), yn = yes(tNone());
			c = yi && yn ? "true" : yi ? "(" + L.c + ").has_value()" : yn ? "!(" + L.c + ").has_value()" : "false";
		} else if (L.k == K::NM) {
			bool yi = false, yf = false;
			for (TypeP a : st->args) { if (a->k == TK::Int || a->k == TK::BigInt) yi = yi || yes(a); if (a->k == TK::Float) yf = yf || yes(a); }
			c = yi && yf ? "true" : yi ? "!(" + L.c + ").isF" : yf ? "(" + L.c + ").isF" : "false";
		} else if (L.k == K::I || L.k == K::F || L.k == K::B || L.k == K::S || L.k == K::NL) {
			c = yes(st) ? "true" : "false";
		} else if (L.k == K::N && st && st->k == TK::None && !L.c.empty()) { // a field of type None: read it (it may raise), then the answer is static
			c = "((void)(" + L.c + "), " + (yes(st) ? "true" : "false") + ")";
		} else if (L.k == K::RG && st->k == TK::Json) { // json: one kind test per member the test lets through (ys::json_kind: 0 None, 1 bool, 2 int, 3 bigint, 4 float, 5 str, 6 list, 7 dict)
			std::string orr;
			int code = 0;
			for (TypeP a : {tNone(), tBool(), tInt(), tBigInt(), tFloat(), tStr(), tList(tJson()), tDict(tStr(), tJson())}) {
				if (yes(a)) orr += (orr.empty() ? "" : " || ") + std::string("ys::json_kind(") + L.c + ") == " + std::to_string(code);
				code++;
			}
			c = orr.empty() ? "false" : orr;
		} else unsup("type test on this type", line, col);
		return Em{"(" + c + ")", K::B};
	}
	// the first statement of the block of an if / while may be `as n`: decide whether a string copy can be a reference
	void prepAs(const std::vector<Stmt *> &body) {
		if (body.empty() || body[0]->type != StmtType::LET || !static_cast<LetStmt *>(body[0])->asNarrow) return;
		auto *l = static_cast<LetStmt *>(body[0]);
		if (l->value->type == ExprType::OWNERSHIP || !(kindOf(l->sty) == K::S || (kindOf(l->sty) == K::O && l->sty->k == TK::Class)) || boxedNames.count(l->name)) return;
		Expr *src = l->value;
		if (src->type != ExprType::VAR) return;
		const std::string &v = static_cast<VarExpr *>(src)->name;
		VarInfo *vi = find(v);
		if (!vi || vi->global || vi->boxed || vi->isAlias || vi->dyn || !cur || !cur->f) return;
		bool bad = false;
		visitStmts(cur->f->body, [](Stmt *) {}, [&](Expr *x) { // a reference to v anywhere in the function (explicit, or an argument bound to an `@` parameter) can change it behind the block
			auto isV = [&](Expr *e) { if (e && e->type == ExprType::OWNERSHIP) e = static_cast<OwnershipExpr *>(e)->expr; return e && e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == v; };
			if (x->type == ExprType::OWNERSHIP && isV(x)) bad = true;
			const std::vector<Expr *> *args = nullptr;
			if (x->type == ExprType::CALL) args = &static_cast<CallExpr *>(x)->args;
			else if (x->type == ExprType::METHOD_CALL) args = &static_cast<MethodCallExpr *>(x)->args;
			if (args) for (size_t i = 0; i < args->size(); i++) if (isV((*args)[i]) && (!x->res || (x->res->decl && i < x->res->decl->params.size() && x->res->decl->params[i].mode == CopyMode::REF))) bad = true;
		});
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
		}, [&](Expr *x) { if (x->type == ExprType::INC_DEC || x->type == ExprType::OWNERSHIP || x->type == ExprType::LAMBDA) bad = true; });
		if (!bad) asElide.insert(l);
	}
	void asLet(LetStmt *l, std::string &out, bool global) {
		if (global || !cur || !cur->f) unsup("`as` binding at the top level", l->line, l->col);
		Expr *val = l->value;
		bool isRef = val->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(val)->mode == CopyMode::REF;
		Expr *src = val->type == ExprType::OWNERSHIP ? static_cast<OwnershipExpr *>(val)->expr : val;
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
		if (!(nk == K::I || nk == K::F || nk == K::B || nk == K::S || nk == K::U || nk == K::O || (nk == K::T && tupleAlt(nt)))) unsup("`as` binding of type " + nt->str(), l->line, l->col);
		if (val->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(val)->mode == CopyMode::DEEP && (nk == K::O || nk == K::U)) unsup("`as $n` of an object", l->line, l->col);
		if (bigT(nt)) unsup("`as` binding of a bigint", l->line, l->col);
		if (isRef && src->type != ExprType::VAR) unsup("`as @n` of a field or an element", l->line, l->col);
		if (effectful(src) && src->type != ExprType::GET) unsup("`as` binding of a value with effects", l->line, l->col);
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
			else if (nt->k == TK::Class || nk != K::U) get = "std::get<" + altCpp(nt) + ">(" + L.c + ")";
			else unsup("`as` binding of this union", l->line, l->col);
		} else if (L.k == K::P) {
			if (nk == K::U || (!raw && kindOf(st) != K::P)) unsup("`as` binding of this optional", l->line, l->col);
			get = "(*" + L.c + ")";
			if (nk == K::O && nt->k == TK::Class && gUserClasses.count(nt->name) && cppT(nt) != cppT(st->k == TK::Union ? optInner(st) : st)) { // `s is Circle as c` with s a `Shape | None`: the subclass handle
				if (isRef) unsup("`as @n` to a subclass", l->line, l->col);
				get = "ys::downcast<C_" + nt->name + ">(" + get + ")";
				lval = false;
			}
		} else if (L.k == K::O && nk == K::O && st->k == TK::Class && nt->k == TK::Class && st->name != nt->name && gUserClasses.count(nt->name) && st->name != "object") { // `s is Circle as c` with s a Shape: the subclass handle
			if (isRef) unsup("`as @n` to a subclass", l->line, l->col);
			get = "ys::downcast<C_" + nt->name + ">(" + L.c + ")";
			lval = false;
		} else if (L.k == K::NM) {
			if (nk != K::F || isRef) unsup("`as` binding of an `int | float`", l->line, l->col);
			get = "ys::num_f(" + L.c + ")";
			lval = false;
		} else if (L.k == K::O && nk == K::O && st->k == TK::Class && st->name == "object" && nt->k == TK::Class && gUserClasses.count(nt->name)) { // `o is C as v` on an `object()`: the handle of the class
			if (isRef) unsup("`as @n` of an `object()`", l->line, l->col);
			get = "ys::downcast<C_" + nt->name + ">(" + L.c + ")";
			lval = false;
		} else if (L.k == nk && nk != K::U) {
			get = L.c;
			lval = src->type == ExprType::VAR;
		} else unsup("`as` binding of this kind of value", l->line, l->col);
		bool constRef = l->isConst;
		if (isRef) {
			if (!lval || L.k == K::NM) unsup("`as @n` of this value", l->line, l->col);
			VarInfo &vi = declare(l->name, nk, false, l->line, l->col, nt);
			vi.isAlias = true;
			vi.aliasOk = false;
			out += ind(1) + (constRef ? "const " : "") + cppK(nk, nt) + " &" + vi.cpp + " = " + get + ";\n";
			return;
		}
		if ((nk == K::S || nk == K::O) && lval && asElide.count(l) && !boxedNames.count(l->name)) {
			VarInfo &vi = declare(l->name, nk, false, l->line, l->col, nt);
			vi.aliasOk = false;
			vi.isAlias = true;
			out += ind(1) + "const " + cppK(nk, nt) + " &" + vi.cpp + " = " + get + ";\n";
			return;
		}
		finishLet(l->name, nk, false, get, l->line, l->col, out, false, false, nt);
	}
	LetStmt *letNow = nullptr;
	// escape analysis 1: `let c := C(args)` of a stack candidate: the object is a local of the C++ function, `c` a raw pointer to it. The count starts far above anything the
	// handles made to `this` inside methods can bring to 0, so the object is never deleted
	void stackLet(LetStmt *l, std::string &out) {
		auto *c = static_cast<CallExpr *>(l->value);
		CInfo &ci = classes[c->res->owner];
		FuncStmt *d = const_cast<FuncStmt *>(c->res->decl);
		VarInfo &vi = declare(l->name, K::O, l->isLocked, l->line, l->col, l->sty);
		vi.aliasOk = true;
		vi.borrowed = true;
		const std::string obj = "so_" + vi.cpp, C = "C_" + ci.name;
		out += ind(1) + C + " " + obj + ";\n" + ind(1) + obj + ".rc = 1ull << 40;\n" + (d ? "" : ind(1) + obj + ".ys_init_" + ci.name + "();\n"); // like the factory: the initialisers run here only when there is no constructor
		out += ind(1) + C + " *" + vi.cpp + " = &" + obj + ";\n";
		if (d) {
			Em e = bindCall(fns[d], c->args, c->line, c->col, vi.cpp, fns[d].cpp, K::N);
			out += ind(1) + "(void)" + e.c + ";\n";
		} else if (!c->args.empty()) unsup("arguments to a class without a constructor", l->line, l->col);
	}
	void letStmt(LetStmt *l, std::string &out, bool global) {
		letNow = l;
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
			if (fk == K::G && l->value->type != ExprType::LIST && !listOfVariadic) unsup("list-of-strings field initialised from a non-literal (element sharing not probed)", l->line, l->col);
			Sink sk{"ys::S_FIELD", l->name.substr(5), l->line, l->col};
			out += ind(1) + "this->f_" + l->name.substr(5) + " = " + convE(l->value, fk, sk, l->sty) + ";\n";
			return;
		}
		K k = kindOf(l->sty);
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
		if (k == K::VC && l->value && l->value->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(l->value)->mode == CopyMode::REF) unsup("reference to a vector", l->line, l->col);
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
			else unsup("tuple that holds lists from this expression", l->line, l->col);
		}
		if (!l->value) unsup("declaration without a value", l->line, l->col);
		if (!global && cur && stackSet.count(l->name) && l->value->type == ExprType::CALL) { stackLet(l, out); return; }
		if (k == K::VC && l->isLocked && !l->spec && l->value->type == ExprType::VAR) unsup("`:=` of a vector variable (the VM shares the vector since ruling 11 of 2026-12-14; the native backend copies it)", l->line, l->col);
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
					if ((l->sty && l->sty->k == TK::Union) || cppK(k, l->sty) != cppK(cf.ret, cf.retTy) || constNames.count(l->name) || constNames.count(ln) || global) unsup("reference of this type", l->line, l->col);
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
					bool simple = ro.k == K::O && !ro.c.empty() && ro.c.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_>-.") == std::string::npos;
					Em e = ex(mc);
					std::string pre = "(" + ro.c + ")->";
					if (!simple || e.c.compare(0, pre.size(), pre) != 0 || e.big || e.k != k || cppK(k, l->sty) != cppK(e.k, e.ty ? e.ty : l->sty) || (k == K::I && bigT(l->sty)) || (l->sty && l->sty->k == TK::Union) || constNames.count(l->name))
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
		if (!locked && (l->value->type == ExprType::COMPREHENSION || l->value->type == ExprType::LIST)) { compSinkExpr = l->value; compSinkPre = "Type mismatch for '" + l->name + "': "; compSinkLine = l->line; compSinkCol = l->col; compSinkPrint = false; }
		if (!locked && l->value->type == ExprType::TUPLE) { tupSinkExpr = l->value; tupSinkPre = "Type mismatch for '" + l->name + "': "; tupSinkLine = l->line; tupSinkCol = l->col; }
		if (k == K::VC && l->spec) vecTarget = l->sty;
		std::string v = convE(l->value, k, sk, l->sty);
		vecTarget = nullptr;
		tlLetOk = false;
		if (tlCopy) v = "ys::tl_copy(" + v + ")";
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
	// `let r = @x` (S16): r is another name of the local variable x (a C++ reference), for a plain variable of the same function that stays alive as long as r
	// (no `delete`, which strict refuses for names) and is never rebound by `r = @y`. A reference to an element or a field, or to a variable that can die first, is refused.
	// `let r = @l[i]` of a local list of int / float / bool (S16): r is the element, a C++ reference into the vector. The VM's reference dies when the list shrinks or is
	// replaced; so every mention of `l` in the function must be one that keeps the vector as it is (an index, println / length, a method that is not in place), and the
	// function calls no user code (a list that came in by sharing could change under it).
	// S20: a local scalar list that has `@l[i]` references and statements that shrink or reorder it (the VM kills those references): the statements that
	// bump the list's generation get `++counter` after them (bumpAfter). The list must be mentioned only as an index base, a print / length argument,
	// a method receiver, `l += x`, and its initialiser must be a fresh value (so no other code can change it). Else the counter is not made and the
	// reference falls to the old rule (refused when the list changes).
	// 8F: the scalar locals of a function that `r = @y` / `r = @b.f` rebinds (targets) and the locals such a statement names (srcs). A function with a lambda or a nested
	// function gets no entry; a target also used as `@r`, `r += x`, `r++`, a loop variable, a multi-assignment target or a parameter is dropped.
	struct VRefInfo { std::set<std::string> targets, srcs; };
	std::map<FuncStmt *, VRefInfo> vrefCache;
	VRefInfo &vrefInfo(FuncStmt *f) {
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
	VarInfo *erefOf(Expr *e) {
		if (!e || e->type != ExprType::VAR) return nullptr;
		VarInfo *v = find(static_cast<VarExpr *>(e)->name);
		return v && v->eref ? v : nullptr;
	}
	// S24: the variable that is argument i of a call and bound by reference (`@x`, or a plain `x` for a reference parameter): the VarExpr, else null
	static Expr *refArgVar(CallExpr *c, int i) {
		if (i < 0 || (size_t)i >= c->args.size()) return nullptr;
		Expr *a = c->args[i];
		if (a->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(a)->mode == CopyMode::REF) a = static_cast<OwnershipExpr *>(a)->expr;
		else if (a->type == ExprType::OWNERSHIP) return nullptr;
		return a->type == ExprType::VAR ? a : nullptr;
	}
	std::map<Stmt *, std::vector<std::string>> bumpAfter;
	std::map<Stmt *, std::array<std::string, 4>> rebindHold; // 8D: `l = ...` in a reference loop over l: holds, cur, list, list type
	std::map<Stmt *, std::string> guardBefore; // 8D: C++ text emitted before a statement (the dead-reference test of a dict reference loop)
	std::map<Stmt *, std::pair<std::string, std::string>> rebindList; // `l = ...` of a list with references: counter, list
	std::map<std::string, std::vector<Stmt *>> bumpStmts; // counter name -> the statements that bump it
	void listBumps(VarInfo &vi, const std::string &ln, std::string &out) {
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
				if (fe->collections.size() == 1 && fe->loopVars.size() == 1 && fe->isRef.size() && fe->isRef[0] && isL(fe->collections[0]) && !isDict && !growSafeBody(fe->body, ln, fe->loopVars[0], cur->f->body) && !(aliasN.size() == 1 && [&] { std::set<Stmt *> rs; return rebindOnlyBody(fe->body, ln, rs); }())) { hasRef = true; okU.insert(fe->collections[0]); }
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
				if (!c->callee && (c->name == "println" || c->name == "print" || c->name == "length")) for (auto *a : c->args) okU.insert(a);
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
	void erefCheck(LetStmt *l, const std::string &ln, VarInfo *lv) {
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
				if (!c->callee && c->res && c->res->kind == Resolved::Builtin && (c->name == "println" || c->name == "print" || c->name == "typeof")) for (auto *a : c->args) okQ.insert(a);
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
	void elemERef(LetStmt *l, IndexExpr *ix, VarInfo *lv, std::string &out) {
		const bool isDict = lv->k == K::D;
		K ek = isDict ? kindOf(lv->ty->args[1]) : lv->k == K::LO ? K::O : elemOf(lv->k);
		if (isDict && !(ek == K::I || ek == K::F || ek == K::B || ek == K::LI || ek == K::LF || ek == K::LB)) unsup("reference to a dict entry of this type", l->line, l->col);
		if (isDict && bigT(lv->ty->args[1])) unsup("reference to a dict entry of this type", l->line, l->col);
		const std::string &ln = static_cast<VarExpr *>(ix->base)->name;
		if (kindOf(l->sty) != ek || (l->sty && l->sty->k == TK::Union) || constNames.count(l->name) || constNames.count(ln)) unsup("reference of this type", l->line, l->col);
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
			out += ind(1) + "ys::DRef<std::decay_t<decltype(" + lv->cpp + ")>> " + vi.cpp + " = ys::dref_new(" + lv->gcnt + ", " + keyC + ", " + loc(ix) + ");\n";
			return;
		}
		std::string T = ek == K::B ? "ys::B8" : cppOf(ek);
		(void)T;
		out += ind(1) + "ys::ERef<std::decay_t<decltype(" + lv->cpp + ")>> " + vi.cpp + "{" + lv->gcnt + ", ys::at_idx(" + idx.c + ", " + lv->cpp + ".size(), " + loc(ix) + "), " + lv->gcnt + "->g};\n";
	}
	// S23: a body that cannot resize or reassign any list: no user call, no lambda, no in-place method (a row of a reference loop may be a cell that other lists share)
	bool quietBody(const std::vector<Stmt *> &body) {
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
	bool growSafeBody(const std::vector<Stmt *> &body, const std::string &ln, const std::string &vn, const std::vector<Stmt *> &fbody) {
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
				if (!c->callee && c->res && c->res->kind == Resolved::Builtin && (c->name == "println" || c->name == "print" || c->name == "length")) for (auto *a : c->args) good.insert(a);
			} else if (x->type == ExprType::METHOD_CALL) {
				auto *m = static_cast<MethodCallExpr *>(x);
				if (m->res && m->res->kind == Resolved::BuiltinMethod && !m->res->sig.empty() && (m->res->sig[0] != '!' || m->method == "append" || m->method == "extend" || m->method == "fill")) good.insert(m->object);
			}
		});
		visitStmts(body, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == ln && !good.count(x)) ok = false; });
		return ok;
	}
	// S24: the loop variable of `for @v in l` that can die: mentioned only as an argument of println / print / typeof or as the target of `v = x`, and by no statement that bumps l's counter
	bool erefLoopOk(ForEachStmt *f) {
		const std::string &qn = f->loopVars[0];
		const std::string &ln = static_cast<VarExpr *>(f->collections[0])->name;
		VarInfo *lv = find(ln);
		if (!lv || lv->gcnt.empty() || lv->k == K::D || kindOf(f->varStys[0]) != elemOf(lv->k) || (f->varStys[0] && f->varStys[0]->k == TK::Union) || constNames.count(qn) || constNames.count(ln)) return false;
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
				if (!c->callee && c->res && c->res->kind == Resolved::Builtin && (c->name == "println" || c->name == "print" || c->name == "typeof")) for (auto *a : c->args) okQ.insert(a);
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
	bool rebindOnlyBody(const std::vector<Stmt *> &body, const std::string &ln, std::set<Stmt *> &out) {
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
				if (!c->callee && c->res && c->res->kind == Resolved::Builtin && (c->name == "println" || c->name == "print" || c->name == "length")) for (auto *a : c->args) good.insert(a);
			}
		});
		visitStmts(body, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == ln && !good.count(x)) ok = false; });
		return ok && !out.empty();
	}
	// S24: `@l[a..b]` and `@l[true]` / `@l[1.5]` / `@l["a"]` of a list: the VM raises TypeError "List index must be an integer" when the reference is taken
	bool badRefIndex(Expr *e) {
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
	std::string refIndexRaise(Expr *e) {
		return "ys::raise(\"TypeError\", \"List index must be an integer\", " + loc(static_cast<OwnershipExpr *>(e)->expr) + ")";
	}
	// 8D: "l[3]" for `@l[3]` (a variable list, an int literal index), else empty
	static std::string elemKeyOf(Expr *e) {
		if (!e || e->type != ExprType::OWNERSHIP || static_cast<OwnershipExpr *>(e)->mode != CopyMode::REF) return "";
		Expr *x = static_cast<OwnershipExpr *>(e)->expr;
		if (x->type != ExprType::INDEX) return "";
		auto *ix = static_cast<IndexExpr *>(x);
		if (ix->base->type != ExprType::VAR || ix->index->type != ExprType::NUMBER || static_cast<NumberExpr *>(ix->index)->isFloat) return "";
		return static_cast<VarExpr *>(ix->base)->name + "[" + static_cast<NumberExpr *>(ix->index)->raw + "]";
	}
	// 8F: `let r = @l[i][j]` of a local list of lists (a29): the NRef of the runtime. l is built from list literals and used only as `l[i][j]` (read, store, reference), `l[i] = <list>`,
	// println / print / length; r is read anywhere and written by `r = v`. Then the only thing that kills r is a store into the slot l[i] it was taken from.
	void nestedAlias(LetStmt *l, OwnershipExpr *o, std::string &out) {
		auto *ix2 = static_cast<IndexExpr *>(o->expr);
		auto *ix1 = static_cast<IndexExpr *>(ix2->base);
		if (ix1->base->type != ExprType::VAR || ix1->index->type == ExprType::RANGE || ix1->index->type == ExprType::SLICE || ix2->index->type == ExprType::RANGE || ix2->index->type == ExprType::SLICE || !cur || !cur->f) unsup("reference expression", l->line, l->col);
		const std::string &ln = static_cast<VarExpr *>(ix1->base)->name, &qn = l->name;
		VarInfo *lv = ln == "self" ? nullptr : find(ln);
		if (!lv || lv->global || lv->boxed || lv->isAlias || lv->dyn || lv->eref || lv->capBoxed || lv->k != K::G || !lv->ty || lv->ty->k != TK::List || lv->ty->args.size() != 1 || constNames.count(ln) || constNames.count(qn) || ln == qn) unsup("reference into this list", l->line, l->col);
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
			if (x->type == ExprType::CALL) { auto *c = static_cast<CallExpr *>(x); if (!c->callee && c->res && c->res->kind == Resolved::Builtin && (c->name == "println" || c->name == "print" || c->name == "length")) for (auto *a : c->args) ok.insert(a); }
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
		out += ind(1) + "auto " + vi.cpp + " = ys::nref_new(" + lv->cpp + ", " + i1.c + ", " + i2e.c + ", " + loc(ix1) + ", " + loc(ix2) + ");\n";
	}
	void elemAlias(LetStmt *l, OwnershipExpr *o, std::string &out) {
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
		bool gElem = lv && lv->k == K::G && lv->ty && lv->ty->args.size() == 1 && (kindOf(lv->ty->args[0]) == K::LI || kindOf(lv->ty->args[0]) == K::LF || kindOf(lv->ty->args[0]) == K::LB || kindOf(lv->ty->args[0]) == K::S) && !bigT(lv->ty->args[0]);
		const bool oElem = lv && lv->k == K::LO && lv->ty && lv->ty->k == TK::List && lv->ty->args.size() == 1 && l->sty && cppT(l->sty) == cppT(lv->ty->args[0]) && classOfType(l->sty) && !refHookOf(classOfType(l->sty)->name) && !copyClasses.count(classOfType(l->sty)->name); // 8D: `@l[i]` of a list of objects: the slot
		// 8M: `let r: bigint = @l[i]` of a `list[bigint | int]`: r is the element's ys::Num cell (kept alive by the reference) seen as an owning int
		const bool numElem = lv && lv->k == K::G && lv->ty && lv->ty->k == TK::List && lv->ty->args.size() == 1 && bigT(lv->ty->args[0]) && l->sty && l->sty->k == TK::BigInt && l->spec != nullptr && cppK(lv->k, lv->ty) == "std::vector<ys::Cp<ys::Num>>";
		if (!lv || lv->global || !lv->aliasOk || lv->boxed || lv->isAlias || !(lv->k == K::LI || lv->k == K::LF || lv->k == K::LB || gElem || oElem || numElem || (lv->k == K::D && !lv->gcnt.empty()))) unsup("reference into this list", l->line, l->col);
		if (!lv->gcnt.empty() && constNames.count(ln)) unsup("reference into a const list that the function changes (a write raises ConstError)", l->line, l->col);
		if (!lv->gcnt.empty()) { elemERef(l, ix, lv, out); return; }
		K ek = numElem ? K::I : oElem ? K::O : gElem ? kindOf(lv->ty->args[0]) : elemOf(lv->k);
		if (!gElem && !oElem && constNames.count(ln) && !constNames.count(l->name) && kindOf(l->sty) == ek && !bigT(l->sty) && !(l->sty && l->sty->k == TK::Union)) { // LT7: `@l[i]` of a `let const` list: the list never changes, so the reference is a const copy of the element; a write raises ConstError
			auto bi = binds.find(ln);
			if (anyLambda || bi == binds.end() || bi->second.n != 1 || bi->second.odd || !bi->second.isConst || ln == l->name || !constRefUsesOk(l->name, ek)) unsup("reference to or of a const variable", l->line, l->col);
			Em idx = ex(ix->index);
			if (idx.k != K::I || idx.big) unsup("reference index of this type", l->line, l->col);
			redeclNames.insert(ln); redeclNames.insert(l->name);
			finishLet(l->name, ek, l->spec == nullptr, "(" + cppK(ek, l->sty) + ")" + lv->cpp + "[ys::at_idx(" + idx.c + ", " + lv->cpp + ".size(), " + loc(ix) + ")]", l->line, l->col, out, false, false, l->sty);
			VarInfo *nv = find(l->name);
			nv->constRef = true;
			nv->aliasOk = false;
			return;
		}
		if (kindOf(l->sty) != ek || (gElem && cppT(l->sty) != cppT(lv->ty->args[0])) || (l->sty && l->sty->k == TK::Union) || constNames.count(ln) || constNames.count(l->name)) unsup("reference of this type", l->line, l->col);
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
				if (!c->callee && (c->name == "println" || c->name == "print" || c->name == "length" || (c->res && c->res->kind == Resolved::Builtin && (c->name == "sorted" || c->name == "min" || c->name == "max" || c->name == "sum" || c->name == "typeof")))) for (auto *a : c->args) okUse.insert(a);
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
			out += ind(1) + "auto " + keep + " = ys::at(" + lv->cpp + ", " + idx.c + ", " + loc(ix) + ");\n"; // the cell stays alive as long as the reference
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
			out += ind(1) + cppK(K::O, l->sty) + " &" + vi.cpp + " = ys::at(" + lv->cpp + ", " + idx.c + ", " + loc(ix) + ");\n";
			return;
		}
		vi.isAlias = true;
		vi.aliasOk = !gElem && ek != K::B; // LT7: the list never changes size here (checked above), so `let r2 = @r` is a second C++ reference to the element
		if (gElem) { // the reference follows the slot of the list: `r = [0]` replaces the element, a later `l[0] = ...` shows through r
			vi.boxed = true;
			out += ind(1) + "ys::Cp<" + cppT(lv->ty->args[0]) + "> &" + vi.cpp + " = ys::at(" + lv->cpp + ", " + idx.c + ", " + loc(ix) + ");\n";
			return;
		}
		out += ind(1) + (ek == K::B ? "ys::B8" : cppOf(ek)) + " &" + vi.cpp + " = ys::at(" + lv->cpp + ", " + idx.c + ", " + loc(ix) + ");\n";
	}
	// S23: the uses of a const reference that stay native: a scalar is read anywhere (a write raises ConstError, a reference to it is refused when passed on);
	// a list or string is read through an index, length / println / print / typeof / isConst, or a method (an in-place one raises ConstError)
	bool constRefUsesOk(const std::string &name, K k) {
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
			if (x->type == ExprType::CALL) { auto *c = static_cast<CallExpr *>(x); if (!c->callee && (c->name == "println" || c->name == "print" || c->name == "length" || c->name == "typeof" || c->name == "isConst")) for (auto *a : c->args) good.insert(a); }
			if (x->type == ExprType::METHOD_CALL) { auto *m = static_cast<MethodCallExpr *>(x); good.insert(m->object); for (auto *a : m->args) if (effectful(a)) ok = false; }
			if (x->type == ExprType::LAMBDA) ok = false;
		});
		bool scalar = k == K::I || k == K::F || k == K::B;
		visitStmts(cur->f->body, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == name && !scalar && !good.count(x)) ok = false; });
		return ok;
	}
	// S23: `let r = @obj.f` of a scalar / list field: r is the field's storage; it holds the object (a later `obj = ...` leaves r on the old object, as in the VM)
	void fieldAlias(LetStmt *l, GetExpr *g, std::string &out) {
		StaticRef sr;
		K fk = kindOf(g->sty);
		const bool elemObj = g->object->type == ExprType::INDEX && simpleObj(g->object) && static_cast<IndexExpr *>(g->object)->base->type == ExprType::VAR && static_cast<IndexExpr *>(g->object)->base->sty && static_cast<IndexExpr *>(g->object)->base->sty->k == TK::List; // 8D: `@l[0].f`: the reference holds the object the element had
		if (staticRefOf(g, sr) || !g->object->sty || !classOfType(g->object->sty) || !(g->object->type == ExprType::VAR || elemObj) || mayBeNull(g->object) || narrowedOpt(g)) unsup("reference to a field of this object", l->line, l->col);
		if (!(fk == K::I || fk == K::F || fk == K::FX || fk == K::B || fk == K::S || fk == K::LI || fk == K::LF || fk == K::LB) || bigT(g->sty) || kindOf(l->sty) != fk || cppK(fk, l->sty) != cppK(fk, g->sty) || constNames.count(l->name)) unsup("reference of this type", l->line, l->col);
		if (!elemObj) for (CInfo *ci : classOrder) for (FuncStmt *m : ci->methods) if (m->name == "__destruct__") unsup("reference to a field in a program with destructors (the reference would keep the object alive)", l->line, l->col);
		std::string keep = tmp();
		out += ind(1) + "auto " + keep + " = " + ex(g->object).c + ";\n";
		redeclNames.insert(l->name);
		VarInfo &vi = declare(l->name, fk, l->spec == nullptr, l->line, l->col, g->sty);
		vi.isAlias = true;
		vi.aliasOk = true;
		vi.viaRef = l->spec == nullptr;
		if (trackedF(g->object->sty, g->name)) unsup("reference to a field that may be missing (constructor without super().__construct__)", l->line, l->col);
		out += ind(1) + cppK(fk, g->sty) + " &" + vi.cpp + " = " + keep + "->f_" + g->name + ";\n";
	}
	void aliasLet(LetStmt *l, std::string &out, bool global) {
		auto *o = static_cast<OwnershipExpr *>(l->value);
		if (global && o->expr->type == ExprType::VAR) { // S23: `let alias = @counter` at the top level of the file: a C++ reference bound where it is defined
			const std::string &gn = static_cast<VarExpr *>(o->expr)->name;
			VarInfo *gv = gn == "self" ? nullptr : find(gn);
			K gk = kindOf(l->sty);
			if (!gv || !gv->global || gv->dyn || gv->boxed || gv->eref || gv->isAlias || gv->bound != INFINITY || gk != gv->k || cppK(gk, l->sty) != cppK(gv->k, gv->ty) || !(gk == K::I || gk == K::F || gk == K::B || gk == K::S || gk == K::LI || gk == K::LF || gk == K::LB) || constNames.count(gn) || constNames.count(l->name) || gn == l->name) unsup("reference expression at the top level", l->line, l->col);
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
				|| ix->index->type == ExprType::RANGE || ix->index->type == ExprType::SLICE || constNames.count(static_cast<VarExpr *>(ix->base)->name) || constNames.count(l->name) || !globalListFrozen(static_cast<VarExpr *>(ix->base)->name))
				unsup("reference expression at the top level", l->line, l->col);
			Em idx = ex(ix->index);
			if (idx.k != K::I || idx.big) unsup("reference index of this type", l->line, l->col);
			redeclNames.insert(l->name);
			VarInfo &vi = declare(l->name, gk, l->spec == nullptr, l->line, l->col, nullptr);
			std::string ptr = vi.cpp + "_p";
			vi.isAlias = true; vi.aliasOk = false; vi.viaRef = l->spec == nullptr; vi.locked = vi.viaRef; vi.boxed = false;
			globals += std::string("static ") + cppOf(gk) + " *" + ptr + ";\n";
			vi.cpp = "(*" + ptr + ")";
			out += "    " + ptr + " = &ys::at(" + gv->cpp + ", " + idx.c + ", " + loc(ix) + ");\n";
			return;
		}
		if (global || !cur || !cur->f) unsup("reference expression at the top level", l->line, l->col);
		if (o->expr->type == ExprType::INDEX) { elemAlias(l, o, out); return; }
		if (o->expr->type == ExprType::GET) { fieldAlias(l, static_cast<GetExpr *>(o->expr), out); return; }
		if (o->expr->type != ExprType::VAR) unsup("reference expression", l->line, l->col);
		const std::string &xn = static_cast<VarExpr *>(o->expr)->name;
		VarInfo *xv = xn == "self" ? nullptr : find(xn);
		bool globalOk = xv && xv->global && !xv->dyn && (xv->k == K::I || xv->k == K::F || xv->k == K::B || xv->k == K::S || xv->k == K::LI || xv->k == K::LF || xv->k == K::LB || xv->k == K::G);
		if (!xv || !(xv->aliasOk || globalOk) || xv->bound != INFINITY || (xv->boxed && xv->global)) unsup("reference to this variable", l->line, l->col);
		K k = kindOf(l->sty);
		const bool bigOnInt = l->sty && l->sty->k == TK::BigInt && xv->k == K::I && !xv->dyn && !xv->typedBig && !bigT(xv->ty) && !xv->boxed; // 8D: `let r: bigint = @x` of an int: r is x; a store of a bigint raises the locked-type TypeError
		if (bigOnInt) k = xv->k;
		if (k != xv->k || (!bigOnInt && cppK(k, l->sty) != cppK(xv->k, xv->ty)) || k == K::P || k == K::X || (l->sty && l->sty->k == TK::Union) || (xv->ty && xv->ty->k == TK::Union)) unsup("reference of this type", l->line, l->col);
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
		if (constNames.count(xn)) {
			auto bi = binds.find(xn);
			if (anyLambda || bi == binds.end() || bi->second.n != 1 || bi->second.odd || !bi->second.isConst || xn == l->name) unsup("reference to or of a const variable", l->line, l->col);
			xConst = true;
		}
		if (constNames.count(l->name)) unsup("reference to or of a const variable", l->line, l->col);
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
	void finishLet(const std::string &name, K k, bool locked, const std::string &val0, int line, int col, std::string &out, bool global, bool dyn = false, TypeP sty = nullptr) {
		VarInfo &vi = declare(name, k, locked, line, col, sty);
		vi.aliasOk = !global;
		vi.dyn = dyn;
		vi.typedBig = dyn && bigT(sty);
		std::string ty = dyn ? "ys::IOwn" : cppK(k, sty);
		std::string val = val0;
		if (!global && !dyn && k == K::O && cur && borrowSet.count(name) && ty.compare(0, 8, "ys::op<C") == 0) { // a handle that only walks a frozen object graph: a raw pointer
			vi.borrowed = true;
			ty = ty.substr(7, ty.size() - 8) + " *";
			val = "(" + val0 + ").get()";
		}
		if (vi.boxed) {
			val = cellInit ? val0 : "ys::mkc<" + ty + ">(" + val0 + ")";
			ty = "ys::Cp<" + ty + ">";
		}
		if (global && k == K::D && !(constNames.count(name) && binds.count(name) && binds[name].n == 1 && binds[name].isConst)) unsup("dict held in a global variable (a function could change it while a caller reads it)", line, col);
		if (global && dyn) dynGlobals.push_back(vi.cpp);
		if (global && (k == K::O || k == K::LO)) objGlobals.push_back(vi.cpp);
		if (global) {
			globals += "static " + ty + " " + vi.cpp + ";\n";
			out += "    " + vi.cpp + " = " + val + ";\n";
		} else if (!vi.boxed && !dyn && cur && cur->f && (k == K::I || k == K::F || k == K::B) && !bigT(sty) && vrefInfo(cur->f).targets.count(name) && !constNames.count(name) && !capBox.count(name)) {
			if (locked || (sty && sty->k == TK::Union)) unsup("variable rebound by `r = @y` that is locked or a union", line, col);
			vi.eref = true; vi.vref = true; vi.aliasOk = false; vi.viaRef = false;
			out += ind(1) + "ys::VRef<" + ty + "> " + vi.cpp + "{" + val + "};\n";
		} else if (!vi.boxed && !dyn && cur && capBox.count(name)) { // a closure that may outlive this function holds the variable by reference: it lives in a heap box
			vi.box = "bx_" + vi.cpp;
			vi.capBoxed = true;
			out += ind(1) + "auto " + vi.box + " = std::make_shared<" + ty + ">(" + val + ");\n";
			out += ind(1) + ty + " &" + vi.cpp + " = *" + vi.box + ";\n";
		} else {
			out += ind(1) + ty + " " + vi.cpp + " = " + val + ";\n";
			if (!vi.boxed && !dyn && cur && cur->f && (k == K::I || k == K::F || k == K::B) && vrefInfo(cur->f).srcs.count(name)) { vi.alive = vi.cpp + "_al"; out += ind(1) + "ys::AliveG " + vi.alive + ";\n"; }
			if (!vi.boxed && !dyn && (k == K::LI || k == K::LF || k == K::LB || k == K::D || k == K::LO)) listBumps(vi, name, out);
		}
	}
	void multiLet(MultiLetStmt *l, std::string &out, bool global) {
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
			if (!global && unpackCells(l->values[0]) && l->specs.size() <= l->names.size()) { // 8J: the elements are shared, not copied (probed: `let a, b = o; a.append(9)` changes o)
				bool plain = l->names.size() >= 1;
				for (size_t i = 0; i < l->names.size(); i++) plain = plain && i < l->stys.size() && cppT(l->stys[i]) == cppT(l->values[0]->sty->args[0]) && !(l->specs.size() > i && l->specs[i]);
				if (plain) {
					Em t = ex(l->values[0]);
					out += ind(1) + "ys::unpack_n(" + t.c + ".size(), " + std::to_string(l->names.size()) + ", " + std::to_string(l->line) + ", " + std::to_string(l->col) + ");\n";
					std::vector<std::string> cells;
					for (size_t i = 0; i < l->names.size(); i++) cells.push_back(t.c + "[" + std::to_string(i) + "]");
					for (size_t i = 0; i < l->names.size(); i++) {
						if (!boxedNames.count(l->names[i])) unsup("unpacked list elements that are not shared cells", l->line, l->col);
						cellInit = true;
						finishLet(l->names[i], kindOf(l->stys[i]), true, cells[i], l->line, l->col, out, false, false, l->stys[i]);
						cellInit = false;
					}
					return;
				}
			}
			Em t = ex(l->values[0]);
			if (t.k != K::T || t.ty->args.size() != l->names.size() || l->stys.size() != l->names.size()) unsup("unpacking of this value", l->line, l->col);
			std::string tv = tmp();
			out += ind(1) + cppT(t.ty) + " " + tv + " = " + t.c + ";\n";
			std::vector<std::string> vals;
			for (size_t i = 0; i < l->names.size(); i++) {
				TypeP et = t.ty->args[i];
				K k = kindOf(l->stys[i]);
				if (k == K::X || k == K::N || k == K::P || k != kindOf(et) || (k == K::T && cppT(et) != cppT(l->stys[i]))) unsup("unpacking into this variable type", l->line, l->col);
				vals.push_back("ys::tget<" + std::to_string(i) + ">(" + tv + ")");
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
				vals.push_back(convE(l->values[i], k, sk, l->stys[i]));
			}
		}
		std::string t0 = std::to_string(uniq);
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

	std::string condOf(Expr *e) {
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
	std::string truthy(const Em &v) {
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
			if (!isClassUnion(v.ty)) return "ys::utruthy(" + v.c + ")";
			// LT8K: per alternative: an object by its __to_bool__ (else true; null handle false), a scalar by its value
			std::string u = tmp(), r;
			for (size_t i = 0; i < v.ty->args.size(); i++) {
				TypeP a = v.ty->args[i];
				std::string g = "std::get<" + std::to_string(i) + ">(" + u + ")";
				std::string t = a->k == TK::Class ? truthy(Em{g, K::O, false, a}) : a->k == TK::None ? "false" : "ys::utruthy_x(" + g + ")";
				r += "(" + u + ".index() == " + std::to_string(i) + ") ? (" + t + ") : ";
			}
			return "\001 const auto &" + u + " = (" + v.c + "); " + r + "false; })";
		}
		case K::RG: if (v.ty && v.ty->k == TK::Bytes) return "ys::bytes_truthy(" + v.c + ")"; unsup("truth value of this type", 0, 0);
		default: unsup("truth value of this type", 0, 0);
		}
	}

	void stmt(Stmt *s, std::string &out, int d) {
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
	void stmt0(Stmt *s, std::string &out, int d) {
		std::string I = ind(d);
		switch (s->type) {
		case StmtType::LET: {
			std::string b;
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
				if (vi && vi->k == K::G && !vi->boxed && !vi->global && !vi->isAlias && !vi->dyn && !vi->eref && !vi->capBoxed && !constNames.count(nm) && (ik == K::LI || ik == K::LF || ik == K::LB)) {
					std::set<const Expr *> okUse;
					bool bad = false;
					visitStmts(cur->f->body, [&](Stmt *st) { if (st->type == StmtType::FUNC) bad = true; }, [&](Expr *y) {
						if (y->type == ExprType::CALL && !static_cast<CallExpr *>(y)->callee && (static_cast<CallExpr *>(y)->name == "println" || static_cast<CallExpr *>(y)->name == "print"))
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
			retLit = r->value && r->value->type == ExprType::LIST ? r->value : nullptr;
			if (!r->value) { emitJump('r', I, out, "", s->line, s->col); return; }
			if (!fins.empty() && !(cur->ret == K::I || cur->ret == K::F || cur->ret == K::B || cur->ret == K::N || cur->ret == K::O || cur->ret == K::NM) && ((r->value->type == ExprType::VAR && static_cast<VarExpr *>(r->value)->name != "None") || r->value->type == ExprType::INDEX || r->value->type == ExprType::GET))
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
		Sink sk{"ys::S_RETURN", dn(cur->f->name), s->line, s->col};
		if (isCellKind(cur->ret)) {
			// the VM returns the very object: a caller's `let r := f()` would share it with the list it came from
			Expr *rv = r->value;
			bool shared = false;
			if (rv->type == ExprType::VAR) { VarInfo *vi = find(static_cast<VarExpr *>(rv)->name); shared = vi && vi->boxed; }
if (rv->type == ExprType::INDEX && static_cast<IndexExpr *>(rv)->base->sty && kindOf(static_cast<IndexExpr *>(rv)->base->sty) == K::G) shared = true;
			// an instance of an imported generic exists only in this file: module code cannot call it, so `allRisky` (a module's callers are unknown) does not apply
			bool mainOnly = !cur->f->genericOrigin.empty() || (cur->cls && cur->cls->decl && !cur->cls->decl->genericOrigin.empty());
			if (shared && !cur->cellTwin && ((allRisky && !mainOnly) || riskyResults.count(cur->f->name))) unsup("return of a string or list that is shared with a list", s->line, s->col);
		}
		if (r->value->type == ExprType::COMPREHENSION || r->value->type == ExprType::LIST) { compSinkExpr = r->value; compSinkPre = "Type mismatch for the return value of '" + dn(cur->f->name) + "': "; compSinkLine = s->line; compSinkCol = s->col; compSinkPrint = false; }
		if (r->value->type == ExprType::TUPLE) { tupSinkExpr = r->value; tupSinkPre = "Type mismatch for the return value of '" + dn(cur->f->name) + "': "; tupSinkLine = s->line; tupSinkCol = s->col; }
		if (bigT(cur->retTy)) { Em rv = ex(r->value); if (rv.k != K::I && rv.k != K::B) unsup("bigint result from this value", s->line, s->col); out += I + "return ys::to_bg(" + asIntLike(rv) + ");\n"; }
		else if (cellMode) { // generics v5 (5a): the twin hands back the cell the VM shares (an element of a list, a variable held in a list, another twin's result); any other value is a fresh cell
			if (!fins.empty()) unsup("a returned element cell inside try with finally", s->line, s->col);
			Expr *rv = r->value;
			std::string cellE;
			if (CallExpr *tc = twinCallOf(rv)) cellE = twinCell(tc);
			else if (rv->type == ExprType::INDEX && twinShared(rv)) {
				Em v = ex(rv);
				if (v.c.compare(0, 7, "ys::dr(") != 0 || v.c.back() != ')') unsup("an element returned as a cell (this form of index)", s->line, s->col);
				cellE = v.c.substr(7, v.c.size() - 8);
			} else if (rv->type == ExprType::VAR && twinShared(rv) && find(static_cast<VarExpr *>(rv)->name) && find(static_cast<VarExpr *>(rv)->name)->boxed) cellE = find(static_cast<VarExpr *>(rv)->name)->cpp;
			else cellE = "ys::mkc<" + cppK(cur->ret, cur->retTy) + ">(" + convE(rv, cur->ret, sk, cur->retTy) + ")";
			emitJump('r', I, out, cellE, s->line, s->col);
		}
		else {
			if (CallExpr *tc = cur->cellTwin ? twinCallOf(r->value) : nullptr) twinOk.insert(tc); // the value version of a twin: a copy is what its callers of the value version take
			emitJump('r', I, out, convE(r->value, cur->ret, sk, cur->retTy), s->line, s->col);
		}
		tupSinkExpr = nullptr;
		compSinkExpr = nullptr;
			return;
		}
		case StmtType::IF: {
			auto *i = static_cast<IfStmt *>(s);
			prepAs(i->body);
			for (auto &el : i->elifs) prepAs(el.second);
			out += I + "if (" + condOf(i->condition) + ") {\n";
			scoped(i->body, out, d + 1);
			out += I + "}";
			for (auto &el : i->elifs) {
				out += " else if (" + condOf(el.first) + ") {\n";
				scoped(el.second, out, d + 1);
				out += I + "}";
			}
			if (!i->elseBody.empty()) {
				out += " else {\n";
				scoped(i->elseBody, out, d + 1);
				out += I + "}";
			}
			out += "\n";
			return;
		}
		case StmtType::WHILE: {
			auto *w = static_cast<WhileStmt *>(s);
			prepAs(w->body);
			out += I + "while (" + condOf(w->condition) + ") {\n";
			loops.push_back({});
			{ std::string b; scoped(w->body, b, d + 1); wrapBody(b, out, d + 1); }
			loops.pop_back();
			out += I + "}\n";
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
			if (!std::set<std::string>{"Math", "Random", "Time", "Os", "System", "Regex", "FileStream", "Vector", "Events", "Serial", "Ffi", "Process", "Json", "Hash", "Encoding", "Csv", "Itertools", "Collections"}.count(im->libName) && !libImport(im)) unsup("import of " + im->libName, s->line, s->col);
			return;
		}
		case StmtType::FUNC:
			if (!nestedOk.count(static_cast<FuncStmt *>(s))) unsup("function defined in this place", s->line, s->col);
			return;
		default: unsup("statement kind", s->line, s->col);
		}
	}

	bool hasJump(const std::vector<Stmt *> &ss) {
		bool r = false;
		visitStmts(ss, [&](Stmt *s) {
			if (s->type == StmtType::RETURN || s->type == StmtType::BREAK || s->type == StmtType::CONTINUE || s->type == StmtType::SKIP) r = true;
		}, [](Expr *) {});
		return r;
	}

	// a return (kind 'r', value expression rv or "" for none), break ('b') or continue ('c'): through the finally blocks it leaves, innermost first
	void emitJump(char kind, const std::string &I, std::string &out, const std::string &rv, int line, int col) {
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

	void tryStmt(TryStmt *t, std::string &out, int d) {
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
					o += I + "            " + cppT(c.sty) + " " + v.cpp + " = " + (classes.count(c.sty->name) && classes[c.sty->name].fam ? "ys::dcast<C_" : "ys::scast<C_") + c.sty->name + ">(_e.obj);\n";
				} else if (!c.binding.empty()) {
					VarInfo v;
					v.cpp = "v_" + c.binding;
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
			o += I + "    {\n" + finBody + I + "    }\n";
			if (fc.ret) { post += I + "    if (_j" + id + " == 1) {\n"; emitJump('r', I + "        ", post, cur->ret == K::N ? "" : "std::move(_rv" + id + ")", t->line, t->col); post += I + "    }\n"; }
			if (fc.brk) { post += I + "    if (_j" + id + " == 2) {\n"; emitJump('b', I + "        ", post, "", t->line, t->col); post += I + "    }\n"; }
			if (fc.cnt) { post += I + "    if (_j" + id + " == 3) {\n"; emitJump('c', I + "        ", post, "", t->line, t->col); post += I + "    }\n"; }
		}
		out += I + "{\n" + pre + o + post + I + "}\n";
	}
	std::set<std::string> errVars;
	bool isBuiltinErr(const std::string &n) {
		static const std::set<std::string> names = {"Error", "RuntimeError", "TypeError", "ValueError", "IndexError", "LookupError", "KeyError", "DivisionByZeroError", "MathError",
			"AssertionError", "RecursionError", "RangeError", "ArgumentError", "EmptyContainerError", "FormatError", "OverflowError", "CastError", "NameError", "NotImplementedError", "InvalidStateError", "MemoryError", "IOError", "ConstError", "OwnershipError"};
		return names.count(n) > 0 || findErrorType(n) != nullptr;
	}
	// a Warning (the type or a descendant, built-in or a user class): the VM shows it and goes on with the next statement unless a `catch` takes it. Not matched: refused (S15, n08)
	bool isWarnName(const std::string &n) {
		std::string b = n;
		auto c = classes.find(n);
		if (c != classes.end()) for (const CInfo *x : c->second.mro) if (!x->errRoot.empty()) b = x->errRoot;
		for (const ErrorTypeInfo *e = findErrorType(b); e; e = e->parent[0] ? findErrorType(e->parent) : nullptr)
			if (std::string(e->name) == "Warning") return true;
		return false;
	}
	std::vector<std::string> errLineage(const std::string &n) { // the class, its user ancestors, the built-in ones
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
	void throwStmt(ThrowStmt *t, std::string &out, int d) {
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
				if (!caught && !(t->errorType.size() && !classes.count(t->errorType) && isBuiltinErr(t->errorType) && !(t->message && t->message->type == ExprType::CALL)) && !objForm) unsup("throw of a Warning that no catch of its own try block takes (the VM shows it and goes on)", t->line, t->col);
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
				out += I + "ys::throw_val(v_" + static_cast<VarExpr *>(t->message)->name + ", " + std::to_string(t->line) + ", " + std::to_string(t->col) + ");\n";
				return;
			}
			if (t->message && t->message->sty && classOfType(t->message->sty) && isErrC(&classes[classOfType(t->message->sty)->name])) {
				Em o = ex(t->message);
				out += I + (softWarn ? "ys::warn_obj(" : "ys::throw_obj(") + o.c + ", " + std::to_string(t->line) + ", " + std::to_string(t->col) + ");\n";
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
			out += I + "ys::throw_obj(" + o.c + ", " + std::to_string(t->line) + ", " + std::to_string(t->col) + ");\n";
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
	std::string incCheck(IncDecExpr *inc, const std::string &I) {
		if (inc->expr->type != ExprType::INDEX) return "";
		auto *ix = static_cast<IndexExpr *>(inc->expr);
		if (!ix->base->sty || kindOf(ix->base->sty) != K::LI) return "";
		bool pure = true;
		visit(ix, [&](Expr *x) {
			if (x->type == ExprType::BINARY) { auto op = static_cast<BinExpr *>(x)->op; if (op != TokenType::PLUS && op != TokenType::MINUS) pure = false; }
			else if (!(x->type == ExprType::VAR || x->type == ExprType::NUMBER || x->type == ExprType::INDEX)) pure = false;
		});
		if (!pure) unsup("++/-- on a list element whose index has side effects", inc->line, inc->col);
		Em b = ex(ix->base), i = ex(ix->index);
		if (i.k != K::I) unsup("++/-- index of this type", inc->line, inc->col);
		return I + "ys::inc_check(" + b.c + ".size(), " + i.c + ", " + std::to_string(inc->line) + ", " + std::to_string(inc->col) + ");\n";
	}
	AssignStmt *incToAssign(IncDecExpr *inc) {
		if (kindOf(inc->expr->sty) != K::I && kindOf(inc->expr->sty) != K::FX) unsup("++ on this type", inc->line, inc->col);
		auto *one = new NumberExpr(1, false, "1");
		one->sty = inc->expr->sty;
		one->line = inc->line;
		one->col = inc->col;
		auto *a = new AssignStmt(inc->expr, inc->isIncrement ? TokenType::PLUS_EQ : TokenType::MINUS_EQ, one);
		a->line = inc->line;
		a->col = inc->col;
		if (rf.safe.count(inc)) rf.safe.insert(a);
		return a;
	}
	std::string varAssignExpr(AssignStmt *a) {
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
		auto store = [&](const std::string &val) { if (vi->borrowed) return vi->cpp + " = (" + val + ").get()"; return vi->boxed ? vi->cpp + " = ys::mkc<" + cppK(k, vi->ty) + ">(" + val + ")" : vi->cpp + " = " + val; }; // a boxed name is rebound: the list keeps the old object
		if (a->op == TokenType::ASSIGN) return store(convE(a->value, k, sk, vi->ty));
		if (k == K::S && !vi->boxed && a->op == TokenType::PLUS_EQ && !(vi->global && effectful(a->value))) {
			Em rhs = ex(a->value); // in place: `s = s + x` would copy the whole string every time
			return strAppend(vi->cpp, fmtAny(rhs, a->line, a->col));
		}
		Em cur2{place, k, false, vi->ty};
		Em res = compound(a, cur2);
		return store(conv(res, k, sk, a->line, a->col));
	}
	void assign(AssignStmt *a, std::string &out, int d) {
		std::string I = ind(d);
		if (a->lockType) unsup("typed field assignment", a->line, a->col);
		Expr *tg = a->target;
		if (tg->type == ExprType::INDEX && twinCallOf(static_cast<IndexExpr *>(tg)->base) && static_cast<IndexExpr *>(tg)->index->type != ExprType::RANGE && static_cast<IndexExpr *>(tg)->index->type != ExprType::SLICE) { // generics v5 (5a): `first(xs)[0] = 5` stores into the element the call hands back
			auto *ix = static_cast<IndexExpr *>(tg);
			CallExpr *tc = twinCallOf(ix->base);
			std::string cell = twinCell(tc), cn = tmp(), nm = "__tw" + std::to_string(++uniq), inner;
			K tk = kindOf(tc->sty);
			if (!(isList(tk) || tk == K::G)) unsup("a generic call whose result the VM shares, of this type", tc->line, tc->col);
			push();
			std::string vc = declare(nm, tk, false, tc->line, tc->col, tc->sty).cpp;
			auto *v = new VarExpr(nm);
			v->sty = tc->sty; v->line = tc->line; v->col = tc->col;
			Expr *saved = ix->base;
			ix->base = v;
			try { assign(a, inner, d + 1); } catch (...) { ix->base = saved; pop(); throw; }
			ix->base = saved;
			pop();
			out += I + "{\n" + I + "    auto " + cn + " = " + cell + ";\n" + I + "    auto &" + vc + " = *" + cn + ";\n" + inner + I + "}\n";
			return;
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
			if (rv && rv->vref && (in->type == ExprType::VAR || in->type == ExprType::GET)) {
				if (in->type == ExprType::VAR) {
					const std::string &yn = static_cast<VarExpr *>(in)->name;
					VarInfo *yv = yn == "self" ? nullptr : find(yn);
					bool param = false;
					if (cur && cur->f) for (auto &cp : cur->f->params) if (cp.name == yn) param = true;
					if (!yv || yv == rv || yv->k != rv->k || cppK(yv->k, yv->ty) != cppK(rv->k, rv->ty) || yv->global || yv->boxed || yv->dyn || yv->isAlias || yv->eref || yv->capBoxed || yv->borrowed || yv->bound != INFINITY || constNames.count(yn) || (yv->ty && yv->ty->k == TK::Union) || !(yv->alive.size() || (param && yv->aliasOk)))
						unsup("reference variable that is assigned a reference again", a->line, a->col);
					out += I + rv->cpp + ".bind_var(&" + yv->cpp + ", " + (yv->alive.empty() ? "nullptr" : yv->alive + ".a") + ");\n";
					return;
				}
				auto *g = static_cast<GetExpr *>(in);
				StaticRef sr;
				K fk = kindOf(g->sty);
				if (staticRefOf(g, sr) || !g->object->sty || !classOfType(g->object->sty) || g->object->type != ExprType::VAR || mayBeNull(g->object) || narrowedOpt(g) || fk != rv->k || bigT(g->sty) || cppK(fk, g->sty) != cppK(rv->k, rv->ty) || (g->sty && g->sty->k == TK::Union))
					unsup("reference to a field of this object", a->line, a->col);
				out += I + rv->cpp + ".bind_obj(&(" + ex(g->object).c + ")->f_" + g->name + ", ys::op<ys::Obj>(" + ex(g->object).c + "));\n";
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
			if (!yv || !(yv->aliasOk || globalOk) || yv->boxed || yv->bound != INFINITY || yv->k != rv->k || cppK(yv->k, yv->ty) != cppK(rv->k, rv->ty) || yv->k == K::P || constNames.count(yn) || constNames.count(tn) || (yv->ty && yv->ty->k == TK::Union)) unsup("reference variable that is assigned a reference again", a->line, a->col);
			VarInfo copy = *yv;
			copy.cpp = "v_" + tn + "_r" + std::to_string(++uniq);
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
				if (!bf || !bv || bv->boxed || bv->isAlias || bv->eref || bv->viaRef || bv->constRef || constNames.count(static_cast<VarExpr *>(tg)->name) || tg->sty->k != TK::Class || bf->ret != K::O || !bf->retTy || bf->retTy->k != TK::Class || bf->retTy->name != tg->sty->name || bf->wide)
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
		if (tg->type == ExprType::GET) {
			auto *g = static_cast<GetExpr *>(tg);
			StaticRef sr;
			if (staticRefOf(g, sr)) {
				if (isList(kindOf(sr.decl->sty)) || kindOf(sr.decl->sty) == K::G) unsup("assignment to a static list field", a->line, a->col);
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
			if (!g->object->sty || !classOfType(g->object->sty)) unsup("assignment to this attribute", a->line, a->col);
			if (!simpleObj(g->object)) unsup("field assignment through a computed object", a->line, a->col);
			K fk = kindOf(tg->sty);
			if (!(fk == K::I || fk == K::F || fk == K::FX || fk == K::B || fk == K::S || fk == K::LI || fk == K::LF || fk == K::LB || fk == K::G || fk == K::O || fk == K::LO || fk == K::P || fk == K::U || fk == K::FN)) unsup("field of this type", a->line, a->col);
			if (a->op == TokenType::ASSIGN && (isList(fk) || fk == K::G || fk == K::LO || fk == K::LX) && !freshListExpr(a->value)) // the VM stores the very list: both places see later changes
				unsup("a list field assigned a list that something else holds (the VM shares the list)", a->line, a->col);
			if (a->op == TokenType::ASSIGN && (fk == K::U || fk == K::P) && hasListAlt(a->value->sty) && !freshListExpr(a->value)) // a union field: the VM stores the very list
				unsup("a union field assigned a list that something else holds (the VM shares the list)", a->line, a->col);
			std::string place = guardObj(g->object, a->op == TokenType::ASSIGN ? 's' : 'g', g->name, a->line, a->col) + "->f_" + g->name;
			if (trackedF(g->object->sty, g->name)) { // a store makes the field exist; a compound assignment reads it first
				std::string go = guardObj(g->object, a->op == TokenType::ASSIGN ? 's' : 'g', g->name, a->line, a->col);
				place = a->op == TokenType::ASSIGN ? "(" + go + "->h_" + g->name + " = true, " + go + ")->f_" + g->name : go + "->ys_ck_" + g->name + "(" + std::to_string(a->line) + ", " + std::to_string(a->col) + ")->f_" + g->name;
			}
			Sink sk{"ys::S_FIELD", g->name, a->line, a->col};
			if (a->op == TokenType::ASSIGN) out += I + place + " = " + convE(a->value, fk, sk, tg->sty) + ";\n";
			else if (fk == K::S && a->op == TokenType::PLUS_EQ) out += I + strAppend(place, fmtAny(ex(a->value), a->line, a->col)) + ";\n";
			else {
				Em cur2{place, fk, false, tg->sty};
				Em res = compound(a, cur2);
				out += I + place + " = " + conv(res, fk, sk, a->line, a->col) + ";\n";
			}
			return;
		}
		if (tg->type == ExprType::INDEX) {
			auto *ix = static_cast<IndexExpr *>(tg);
			Em base = ex(ix->base);
			if (ix->index->type == ExprType::RANGE && a->op == TokenType::ASSIGN && (base.k == K::LI || base.k == K::LF || base.k == K::LB) && ix->base->type == ExprType::VAR && loops.empty()) {
				// LT2: `xs[a..b] = ys` / `xs[a...b] = ys` with literal non-negative bounds on a local list of scalars: the elements [a, b) (clamped to the length; an empty or
				// reversed span inserts at a) are replaced by those of ys (probed: negative bounds and a step behave otherwise and stay refused)
				auto *r = static_cast<RangeExpr *>(ix->index);
				VarInfo *lv = find(static_cast<VarExpr *>(ix->base)->name);
				auto lit = [](Expr *x) { return x && x->type == ExprType::NUMBER && !static_cast<NumberExpr *>(x)->isFloat && static_cast<NumberExpr *>(x)->val >= 0 && static_cast<NumberExpr *>(x)->val < 1e12; };
				Em rhs = ex(a->value);
				if (!r->step && r->startInclusive && lit(r->start) && lit(r->end) && rhs.k == base.k && lv && !lv->global && lv->gcnt.empty() && !lv->isAlias && !lv->eref && !lv->refElem && !lv->viaRef && !lv->constRef && !constNames.count(static_cast<VarExpr *>(ix->base)->name)) {
					long long S = (long long)static_cast<NumberExpr *>(r->start)->val, E = (long long)static_cast<NumberExpr *>(r->end)->val + (r->endInclusive ? 1 : 0);
					out += I + "ys::splice(" + base.c + ", " + std::to_string(S) + ", " + std::to_string(E) + ", " + rhs.c + ");\n";
					return;
				}
			}
			if ((ix->index->type == ExprType::RANGE || ix->index->type == ExprType::SLICE) && !(ix->base->sty && ix->base->sty->k == TK::Bytes)) unsup("slice assignment", a->line, a->col);
			if (base.k == K::O) { // `obj[i] = v` runs __put__(i, v): the object, the index, then the value (probed: docs/strict-mode-log-s11.md)
				const SType *ct = classOfType(ix->base->sty);
				FuncStmt *pf = ct && classes.count(ct->name) ? findDunder(&classes[ct->name], "__put__") : nullptr;
				if (!pf || !fns.count(pf) || a->op != TokenType::ASSIGN || mayBeNull(ix->base)) unsup("store into an element of an object (no __put__, a compound store, or an object that may be None)", a->line, a->col);
				FnInfo &pfi = fns[pf];
				Em call = bindCall(pfi, {ix->index, a->value}, a->line, a->col, objRef(ix->base), pfi.cpp, pfi.ret);
				out += I + dropOf(call) + ";\n";
				return;
			}
			if (base.k == K::D) { // key first, then the old value (compound), then the right-hand side, then the store: probed in docs/strict-mode-log-s7.md
				if (ix->base->type != ExprType::VAR && !(ix->base->type == ExprType::GET && dictScalar(ix->base->sty) && static_cast<GetExpr *>(ix->base)->object->type == ExprType::VAR)) { // (a dict field of a variable or `self`: a C++ lvalue)
					auto *ib = ix->base->type == ExprType::INDEX ? static_cast<IndexExpr *>(ix->base) : nullptr; // LT-B5: `d[a][b] = v` of a dict of dicts: the inner dict is the cell `(*ys::dat(d, a))`
					if (!(ib && ib->base->type == ExprType::VAR && ib->base->sty && kindOf(ib->base->sty) == K::D && dictCell(ib->base->sty->args[1]))) unsup("store into a dict that is not a variable", a->line, a->col);
				}
				TypeP kt = base.ty->args[0], vt = base.ty->args[1];
				K kk = kindOf(kt), vk = kindOf(vt);
				Em idx = ex(ix->index);
				if (keyUnion(kt) && idx.k != K::U && !idx.big) { Sink uk{"ys::S_TYPED", "", a->line, a->col}; idx = Em{conv(idx, K::U, uk, a->line, a->col, kt), K::U, false, kt}; } // 8L
				if (idx.k != kk || (idx.big && !safeInt(ix->index))) unsup("dict key of this kind", a->line, a->col);
				Sink ksk{"ys::S_TYPED", "", ix->line, ix->col};
				Sink vsk{kk == K::S ? "ys::S_DVALS" : "ys::S_DVALI", "", a->line, a->col};
				std::string key = tmp(), val = tmp();
				if (objKey(kt) && (dictCell(vt) || bigT(vt))) unsup("dict keyed by objects with this value type", a->line, a->col);
				out += I + "{\n" + I + "    " + cppKey(kt) + " " + key + " = " + conv(idx, kk, ksk, ix->line, ix->col, kt) + ";\n";
				if (dictCell(vt)) {
					if (a->op != TokenType::ASSIGN || !(a->value->type == ExprType::LIST || a->value->type == ExprType::DICT || a->value->type == ExprType::COMPREHENSION)) unsup("store into a dict of lists or dicts that is not a fresh list or dict (the VM shares it)", a->line, a->col);
					out += I + "    ys::Cp<" + cppT(vt) + "> " + val + " = ys::mkc<" + cppT(vt) + ">(" + convE(a->value, vk, vsk, vt) + ");\n";
				} else if (a->op == TokenType::ASSIGN) {
					out += I + "    " + cppT(vt) + " " + val + " = " + convE(a->value, vk, vsk, vt) + ";\n";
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
				Em idx = ex(ix->index);
				if (idx.k != K::I) unsup("index of this type", a->line, a->col);
				Sink sk{"ys::S_ELEM", "", a->line, a->col};
				// the index and the value first, then the store looks the slot up: the value may change the list (a held C++ reference would dangle)
				std::string iv = tmp(), vv = tmp();
				out += I + "{\n" + I + "    auto " + iv + " = " + idx.c + ";\n";
				out += I + "    auto " + vv + " = " + convE(a->value, K::O, sk) + ";\n";
				out += I + "    ys::at_w(" + base.c + ", " + iv + ", " + std::to_string(a->line) + ", " + std::to_string(a->col) + ") = " + vv + ";\n" + I + "}\n";
				return;
			}
			if (base.k == K::G) {
				TypeP et = base.ty->args[0];
				std::string ref = tmp();
				Em idx = ex(ix->index);
				if (idx.k != K::I) unsup("index of this type", a->line, a->col);
				std::string where = std::to_string(a->line) + ", " + std::to_string(a->col); // the VM reports the position of the assignment operator
				out += I + "{\n";
				// the VM: index, then (compound) the old value, then the value, then the store checks the slot again. No C++ reference is held
				// across the value: it may change the list (append, clear) and the slot would dangle
				std::string iv = tmp();
				out += I + "    auto " + iv + " = " + idx.c + ";\n";
				if (a->op == TokenType::ASSIGN) {
					std::string vv = tmp();
					out += I + "    auto " + vv + " = " + handle(a->value, et) + ";\n";
					out += I + "    ys::at_w(" + base.c + ", " + iv + ", " + where + ") = " + vv + ";\n";
				} else {
					std::string cv = tmp();
					out += I + "    " + cppT(et) + " " + cv + " = ys::dr(ys::at(" + base.c + ", " + iv + ", " + where + "));\n";
					Em cur2{cv, kindOf(et), false, et};
					Em res = compound(a, cur2);
					if (res.k != cur2.k) unsup("compound assignment result", a->line, a->col);
					out += I + "    ys::at_w(" + base.c + ", " + iv + ", " + where + ") = ys::mkc<" + cppT(et) + ">(" + res.c + ");\n";
				}
				out += I + "}\n";
				return;
			}
			// S25: `s[i] = "c"` of a string variable (the VM replaces one byte, after the index and the value; the value must be one byte long)
			if (base.k == K::S && a->op == TokenType::ASSIGN && ix->base->type == ExprType::VAR && !constNames.count(static_cast<VarExpr *>(ix->base)->name)) {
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
				out += I + "ys::raise(\"MutationError\", \"Tuple object does not support item assignment\", " + std::to_string(ix->line) + ", " + std::to_string(ix->col) + ");\n";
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
					std::string args, pre;
					for (int i = 0; i < 3; i++) {
						std::string nm = tmp();
						if (!parts[i]) { pre += I + "    ys::V " + nm + " = ys::V::none();\n"; args += ", " + nm; continue; }
						Em v = ex(parts[i]);
						if (v.k != K::I) unsup("slice bound of this type", a->line, a->col);
						pre += I + "    ys::V " + nm + " = " + vOf(v, a->line, a->col) + ";\n";
						args += ", " + nm;
					}
					Em val = ex(a->value);
					if (val.k != K::RG && !isList(val.k) && val.k != K::LX) unsup("slice store of this type into a bytes", a->line, a->col);
					out += I + "{\n" + pre + I + "    ys::V sv_ = " + vOf(val, a->line, a->col) + ";\n" + I + "    ys::bytes_slice_store(" + bv + args + ", sv_, " + where2 + ");\n" + I + "}\n";
					return;
				}
				if (ix->index->type == ExprType::RANGE) unsup("a range as the index of bytes", a->line, a->col);
				Em idx = ex(ix->index);
				if (idx.k != K::I || idx.big) unsup("index of this type", a->line, a->col);
				std::string iv = tmp(), vv = tmp();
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
				Em idx = ex(ix->index);
				if (idx.k != K::I || idx.big) unsup("index of this type", a->line, a->col);
				std::string ref = tmp(), where2 = std::to_string(a->line) + ", " + std::to_string(a->col); // the VM reports the position of the assignment operator
				out += I + "{\n";
				if (a->op == TokenType::ASSIGN) { // the VM evaluates the index and the value (which can raise) before the store checks the index
					std::string iv = tmp(), vv = tmp();
					out += I + "    long long " + iv + " = " + idx.c + ";\n" + I + "    " + T + " " + vv + " = " + convE(a->value, K::FX, sk, et) + ";\n";
					out += I + "    ys::at_w(" + base.c + ", " + iv + ", " + where2 + ") = " + vv + ";\n";
				} else {
					std::string iv = tmp(); // old value by copy, the store looks the slot up again after the value was evaluated
					out += I + "    long long " + iv + " = " + idx.c + ";\n";
					out += I + "    " + T + " " + ref + " = ys::at(" + base.c + ", " + iv + ", " + where2 + ");\n";
					Em cur2{"((" + T + ")(" + ref + "))", K::FX, false, et};
					Em res = compound(a, cur2);
					out += I + "    ys::at_w(" + base.c + ", " + iv + ", " + where2 + ") = " + conv(res, K::FX, sk, a->line, a->col, et) + ";\n";
				}
				out += I + "}\n";
				return;
			}
			if (!isList(base.k)) unsup("element assignment on this type", a->line, a->col);
			K ek = elemOf(base.k);
			Sink sk{"ys::S_ELEM", "", a->line, a->col};
			std::string ref = tmp();
			Em idx = ex(ix->index);
			if (idx.k != K::I) unsup("index of this type", a->line, a->col);
			std::string where = std::to_string(a->line) + ", " + std::to_string(a->col); // the VM reports the position of the assignment operator
			out += I + "{\n";
			// the VM reads the target before it evaluates the right-hand side only for compound assignment; the index first. The value may change
			// the list (append, clear), so no C++ reference into it is held across the value: the old value is copied, the store looks the slot up again
			std::string iv = tmp();
			out += I + "    auto " + iv + " = " + idx.c + ";\n";
			if (a->op == TokenType::ASSIGN) {
				std::string vv = tmp();
				out += I + "    auto " + vv + " = " + convE(a->value, ek, sk) + ";\n";
				out += I + "    " + atW(base.c, iv, where, ix) + " = " + vv + ";\n";
			} else {
				out += I + "    auto " + ref + " = " + atR(base.c, iv, where, ix, idx.big) + ";\n";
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
	Em compound(AssignStmt *a, const Em &cur2) {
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
		if (op == TokenType::AND || op == TokenType::OR) unsup("`and=` / `or=` on this type", a->line, a->col);
		if (proofsOn && cur2.k == K::I && rhs.k == K::I && !cur2.big && !rhs.big && a->target->type == ExprType::VAR) { // 3b: proven not to overflow / non-negative operands
			bool arith = op == TokenType::PLUS || op == TokenType::MINUS || op == TokenType::STAR;
			bool divs = op == TokenType::MOD || op == TokenType::FLOOR_DIV;
			bool calls = false;
			visit(a->value, [&](Expr *y) { if (y->type == ExprType::CALL || y->type == ExprType::METHOD_CALL) calls = true; });
			if (!calls && ((arith && rf.safe.count(a)) || (divs && rf.nonneg.count(a))))
				return Em{"(" + cur2.c + (op == TokenType::PLUS ? " + " : op == TokenType::MINUS ? " - " : op == TokenType::STAR ? " * " : op == TokenType::MOD ? " % " : " / ") + rhs.c + ")", K::I};
		}
		return binary(op, cur2, rhs, false, effectful(a->value), a->value, nullptr, a->line, a->col, a->target->sty, a->value->sty);
	}

	void multiAssign(MultiAssignStmt *m, std::string &out, int d) {
		if (m->unpack || m->targets.size() != m->values.size()) unsup("tuple assignment", m->line, m->col);
		std::string I = ind(d);
		std::vector<std::string> ts;
		std::vector<K> ks;
		out += I + "{\n";
		for (size_t i = 0; i < m->values.size(); i++) {
			Em v = ex(m->values[i]);
			K k = kindOf(m->targets[i]->sty);
			if (k == K::X || k == K::N) unsup("assignment type", m->line, m->col);
			std::string t = tmp();
			Sink sk{"ys::S_TYPED", "", m->line, m->col};
			if (m->targets[i]->type == ExprType::INDEX && kindOf(static_cast<IndexExpr *>(m->targets[i])->base->sty) == K::G) unsup("tuple assignment into a list of lists or strings", m->line, m->col);
			if (m->targets[i]->type == ExprType::VAR) {
				VarInfo *vi = find(static_cast<VarExpr *>(m->targets[i])->name);
				if (vi) { sk.name = static_cast<VarExpr *>(m->targets[i])->name; if (vi->locked) sk.kind = "ys::S_LOCKED"; }
			} else sk.kind = "ys::S_ELEM";
			out += I + "    " + cppK(k, m->targets[i]->sty) + " " + t + " = " + conv(v, k, sk, m->line, m->col, m->targets[i]->sty) + ";\n";
			ts.push_back(t);
			ks.push_back(k);
		}
		for (size_t i = 0; i < m->targets.size(); i++) {
			Expr *tg = m->targets[i];
			if (tg->type == ExprType::VAR) {
				VarInfo *vi = find(static_cast<VarExpr *>(tg)->name);
				if (!vi) unsup("assignment to an unknown name", m->line, m->col);
				out += I + "    " + (vi->boxed ? vi->cpp + " = ys::mkc<" + cppK(vi->k, vi->ty) + ">(std::move(" + ts[i] + "));\n" : vi->cpp + " = std::move(" + ts[i] + ");\n");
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

	void forStmt(ForStmt *f, std::string &out, int d) {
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
		std::string steps;
		for (Stmt *s : f->steps) {
			AssignStmt *a = nullptr;
			if (s->type == StmtType::ASSIGN) a = static_cast<AssignStmt *>(s);
			else if (s->type == StmtType::EXPR && static_cast<ExprStmt *>(s)->expr->type == ExprType::INC_DEC) a = incToAssign(static_cast<IncDecExpr *>(static_cast<ExprStmt *>(s)->expr));
			if (!a) unsup("for-step", s->line, s->col);
			if (a->target->type != ExprType::VAR) unsup("for-step on an element", s->line, s->col);
			steps += (steps.empty() ? "" : ", ") + varAssignExpr(a);
		}
		out += I + "    for (; " + (f->condition ? condOf(f->condition) : std::string("true")) + "; " + steps + ") {\n";
		loops.push_back({});
		{ std::string b; scoped(f->body, b, d + 2); wrapBody(b, out, d + 2); }
		loops.pop_back();
		out += I + "    }\n";
		out += I + "}\n";
		pop();
	}

	void forEach(ForEachStmt *f, std::string &out, int d);
	// ---- LT3 vectors
	std::set<Expr *> mixedVec;
	TypeP vecTarget = nullptr;
	Expr *printArg = nullptr;
	std::vector<Expr *> *printSiblings = nullptr; // the arguments of the println that printArg is one of
	std::set<Expr *> forColls; // the collection expressions of the for loops met so far
	bool isMixed(Expr *x) {
		if (!x) return false;
		if (x->type == ExprType::OWNERSHIP) return isMixed(static_cast<OwnershipExpr *>(x)->expr);
		if (x->type == ExprType::VAR) { VarInfo *vi = find(static_cast<VarExpr *>(x)->name); return vi && vi->vmixed; }
		return mixedVec.count(x) > 0;
	}
	void noMixed(Expr *x) { if (isMixed(x)) unsup("a vector whose element kinds the checker types differently (mixed ints and floats, empty, a 2D cross product)", x->line, x->col); }
	bool vecPure(Expr *x) { // no call that could change a vector or a variable
		bool ok = true;
		visit(x, [&](Expr *y) {
			if (y->type == ExprType::CALL) { auto *c = static_cast<CallExpr *>(y); if (!(c->res && c->res->kind == Resolved::Builtin && !c->callee && (c->name == "length" || c->name == "vector" || c->name == "sum" || c->name == "max" || c->name == "min"))) ok = false; }
			else if (y->type == ExprType::METHOD_CALL) { const std::string &m = static_cast<MethodCallExpr *>(y)->method; if (!(m == "dimension" || m == "magnitude" || m == "unitVec" || m == "dot" || m == "projectOnto")) ok = false; }
			else if (y->type == ExprType::LAMBDA || y->type == ExprType::COMPREHENSION) ok = false;
		});
		return ok;
	}
	static char vecChar(TypeP t) { return t && t->k == TK::Vector && t->args[0]->k == TK::Int ? 'I' : 'F'; }
	std::string vecElemV(const Em &e, char want, int line, int col) { // the VM value of an element; want: 'I' / 'F' (the declared element type), 0: as it is
		if (e.k == K::F) { if (want == 'I') unsup("float into an int vector", line, col); return "ys::V::f(" + e.c + ")"; }
		if (e.k != K::I) unsup("vector element of this type", line, col);
		if (want == 'F') { if (e.big) unsup("bigint into a float vector", line, col); return "ys::V::f((double)(" + e.c + "))"; }
		return "ys::V::i(" + (e.big ? "ys::vec_small(" + e.c + ", " + std::to_string(line) + ", " + std::to_string(col) + ")" : e.c) + ")";
	}
	Em incObj(IncDecExpr *inc, bool value = false);
	Em tlLit(TupleExpr *t);
	std::string tlLetName;
	bool tlLetOk = false; // 8H: the tuple literal being emitted is the whole value of a `let` (it may share changing list variables)
	std::vector<std::pair<size_t, std::string>> tlPend;
	bool tlUsesOk(const std::string &name, const std::string &list, const std::vector<Stmt *> &body);
	Em tlMutCall(MethodCallExpr *m);
	Em tlBinary(BinExpr *b);
	Em vecLit(VectorExpr *v);
	Em vecCall(CallExpr *c);
	Em vecBinary(BinExpr *b);
	Em vecMethod(MethodCallExpr *m, const Em &recv);
	void vecLoop(ForEachStmt *f, std::string &out, int d);
	void vecAssign(AssignStmt *a, std::string &out, int d);
	std::string callUser(CallExpr *c, int line, int col);

	// ---------------------------------------------------------------------------------------------- expressions
	Expr *retLit = nullptr; // the list literal of the `return` being emitted (8M: a local dict in it dies with the call, so the list may own it)
	std::map<Expr *, Em> rawEm; // synthetic argument expressions of a run-time `**dict` binding (bindCall): their C++ text is known already
	Em ex(Expr *e, bool discard = false) {
		if (!rawEm.empty()) if (auto rw = rawEm.find(e); rw != rawEm.end()) return rw->second;
		if (e->sty && objKeyed(e->sty) && !soOk.count(e)) unsup("a set of objects or a dict keyed by objects used other than through a `let` literal, length, `is in`, a loop, an index or a print", e->line, e->col);
		Em r = ex0(e, discard);
		if (!r.ty) r.ty = e->sty;
		if (!hookAt.empty()) if (auto h = hookAt.find(e); h != hookAt.end() && h->second != 3 && r.k == K::O) r.c = std::string(h->second == 1 ? "ys::hk_held(" : "ys::hk_fresh(") + r.c + ")"; // __copy__ (checkHooks)
		return r;
	}
	Em ex0(Expr *e, bool discard);
	Em compExpr(CompExpr *c);
	Em lambdaExpr(LambdaExpr *l);
	Em methodValue(GetExpr *g);
	// a tuple literal that is the value of a `return` or of a typed `let`: an int element that outgrows 64 bits makes the VM raise a tuple type mismatch with a text
	// that depends on that statement (docs/strict-mode-log-s8.md); everywhere else such a literal makes the file fall back
	// S25 (D81 b): an int comprehension whose element can outgrow 64 bits. The VM keeps the BigInt in an untyped list: a typed `let` / `return` of it raises a type mismatch that
	// names the element types, `println` shows the BigInt. Only those three places are matched (compSinkExpr); anywhere else the comprehension stays refused.
	bool compFast = false; // Perf 1: compExpr is writing the typed pass of an int comprehension that can overflow
	bool compPure(CompExpr *c) { // no call, lambda, increment or comprehension anywhere in it: evaluating it twice cannot be seen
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
	// `r.reserve(n);` for a comprehension without filter over one list variable or a plain int range; "" when the size is not known
	std::string reserveHint(CompExpr *c, const std::string &r) {
		if (c->filter || !c->rest.empty() || !c->iterable) return "";
		Expr *it = c->iterable;
		std::string n;
		if (it->type == ExprType::VAR) {
			Em e = ex(it);
			if (isList(e.k) && e.c.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == std::string::npos) n = e.c + ".size()";
		} else if (it->type == ExprType::RANGE) {
			auto *rg = static_cast<RangeExpr *>(it);
			auto simple = [&](Expr *x, std::string &o) {
				if (!x) return false;
				if (x->type == ExprType::NUMBER) { Em e = ex(x); if (e.k != K::I || e.big) return false; o = e.c; return true; }
				if (x->type == ExprType::VAR) { Em e = ex(x); if (e.k != K::I || e.big || e.c.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != std::string::npos) return false; o = e.c; return true; }
				return false;
			};
			std::string a, b;
			if (!rg->step && rg->startInclusive && !rg->endInclusive && simple(rg->start, a) && simple(rg->end, b)) n = "ys::range_len(" + a + ", " + b + ")";
		}
		return n.empty() ? "" : "    " + r + ".reserve(" + n + ");\n";
	}
	const Expr *compSinkExpr = nullptr;
	std::string compSinkPre;
	int compSinkLine = 0, compSinkCol = 0;
	bool compSinkPrint = false;
	bool compSinkSum = false, compSumDone = false; // 8L: `sum([int expression that can overflow for ...])`: the list of BigInts is summed on the spot
	const Expr *tupSinkExpr = nullptr;
	std::string tupSinkPre;
	int tupSinkLine = 0, tupSinkCol = 0;
	std::string vmTypeWord(TypeP t) {
		switch (t->k) {
		case TK::Int: return "int()";
		case TK::Float: return "float()";
		case TK::Bool: return "bool()";
		case TK::Str: return "string()";
		case TK::Tuple: {
			std::string r = "tuple()[";
			for (size_t i = 0; i < t->args.size(); i++) r += (i ? ", " : "") + vmTypeWord(t->args[i]);
			return r + "]";
		}
		default: unsup("type text of " + t->str(), 0, 0);
		}
	}
	Em namedFnValue(const std::string &name, Expr *e);
	Em namedFnValueRaw(const std::string &name, Expr *e);
	Em callValue(CallExpr *c);
	Em classCall(CallExpr *c, const Em &fv);
	int fitOf(FuncStmt *f, const std::vector<Expr *> &args);
	std::map<const ForEachStmt *, std::function<void(std::string &, int)>> compBodies;
	// a loop body; when a `continue` inside a switch jumps to its end the body gets its own scope and the label
	void wrapBody(const std::string &body0, std::string &out, int d) {
		const std::string body = (gcOn ? ind(d) + "ys::gc_poll();\n" : std::string()) + (gSpawnTicks ? ind(d) + "ys::tk::tick();\n" : std::string()) + body0;
		if (loops.back().label.empty()) { out += body; return; }
		out += ind(d) + "{\n" + body + ind(d) + "}\n" + ind(d) + loops.back().label + ": ;\n";
	}
	void bodyOf(ForEachStmt *f, std::string &out, int d) {
		auto it = compBodies.find(f);
		if (it != compBodies.end()) it->second(out, d);
		else { std::string b; push(); block(f->body, b, d); pop(); wrapBody(b, out, d); }
	}
	void switchStmt(SwitchStmt *sw, std::string &out, int d) {
		std::string I = ind(d);
		Em T = ex(sw->target);
		if (!(T.k == K::I || T.k == K::F || T.k == K::B || T.k == K::S || T.k == K::NL || (T.k == K::O && T.ty && T.ty->k == TK::Class && T.ty->name != "object") || T.k == K::LI || T.k == K::LF || T.k == K::LB || ((T.k == K::U || T.k == K::NM || T.k == K::P) && T.ty && !isClassUnion(T.ty)))) unsup("switch on this type", sw->line, sw->col); // 8L: a union of scalars (`===` per member)
		if (T.k == K::O) for (auto &kv : classes) for (FuncStmt *f : kv.second.methods) if (f->name == "__identical__") unsup("switch on an object while a class defines __identical__ (the VM calls it)", sw->line, sw->col); // LT8B: otherwise the match is the deep `===`
		std::string t = tmp();
		std::string ty = (T.k == K::U || T.k == K::NM || T.k == K::P) ? cppT(T.ty) : T.k == K::NL ? "std::nullptr_t" : T.k == K::O ? cppT(T.ty) : (T.k == K::LI || T.k == K::LF || T.k == K::LB) ? std::string(cppOf(T.k)) : T.big ? "ys::I" : T.k == K::B ? "bool" : T.k == K::I ? "long long" : T.k == K::F ? "double" : "std::string"; // LT2: None and lists of scalars too
		// the VM re-evaluates the subject after a body that does not leave: the switch is a loop
		out += I + "for (;;) {\n" + I + "    " + ty + " " + t + " = " + T.c + ";\n";
		Em tv{t, T.k, T.big, T.ty};
		loops.push_back({"", true});
		bool first = true;
		for (auto &c : sw->cases) {
			Em C = ex(c.value);
			std::string cond = binary(TokenType::STRICT_EQ, tv, C, false, false, c.value, nullptr, c.value->line, c.value->col, sw->target->sty, c.value->sty).c;
			out += I + "    " + (first ? "if" : "else if") + " (" + cond + ") {\n";
			first = false;
			scoped(c.body, out, d + 2);
			out += I + "    }\n";
		}
		out += I + "    " + (first ? "" : "else ") + "{\n";
		scoped(sw->defaultBody, out, d + 2);
		out += I + "    }\n";
		std::string lab = loops.back().label; // a switch entry never takes a label itself
		loops.pop_back();
		out += I + "}\n";
		(void)lab;
	}
	static std::string vmTypeName(TypeP t, int line, int col) { // the VM's typeName of the value a hook returned
		if (t) switch (t->k) {
			case TK::Int: return "int"; case TK::Float: return "float"; case TK::Bool: return "bool"; case TK::None: return "None";
			case TK::List: return "list"; case TK::Dict: return "dict"; case TK::Set: return "set"; case TK::Tuple: return "tuple"; default: break;
		}
		unsup("__display__ / __to_string__ / __inspect__ that returns a value of this type", line, col);
	}
	int nonStrHookV = -1;
	bool nonStrHook() { // some class has a __display__ / __to_string__ / __inspect__ that does not return a string: the print site is kept for the VM's TypeError
		if (nonStrHookV < 0) {
			nonStrHookV = 0;
			for (auto &kv : classes) for (FuncStmt *f : kv.second.methods) if ((f->name == "__display__" || f->name == "__to_string__" || f->name == "__inspect__") && f->params.empty() && kindOf(f->retSty) != K::S) nonStrHookV = 1;
		}
		return nonStrHookV == 1;
	}
	std::string fmtAny(const Em &v, int line, int col) {
		switch (v.k) {
		case K::S: return v.c;
		case K::I:
			if (ftOk(v)) return ftUse({&v}, [&](const std::vector<std::string> &f) { return "ys::fmt_i(" + f[0] + ")"; }, [&](const std::vector<std::string> &g) { return "ys::fmt_i(" + g[0] + ")"; });
			return "ys::fmt_i(" + v.c + ")";
		case K::F: return "ys::fmt_f(" + v.c + ")";
		case K::B: return "ys::fmt_b(" + v.c + ")";
		case K::FX: return "ys::fx::fmt<" + cppT(v.ty) + ">(" + v.c + ")";
		case K::LX: return "ys::fx::fmt_list(" + v.c + ")";
		case K::LI: return "ys::fmt_li(" + v.c + ")";
		case K::LF: return "ys::fmt_lf(" + v.c + ")";
			case K::LB: return "ys::fmt_lb(" + v.c + ")";
			case K::G: return "ys::fmt_g(" + v.c + ")";
			case K::D: return "ys::fmt_d(" + v.c + ")";
			case K::SE: return "ys::fmt_set(" + v.c + ")";
			case K::T: case K::TO: return "ys::dfmt(" + v.c + ")";
			case K::FN: return "ys::fmt_fn(" + v.c + ")";
			case K::RG: return "ys::V::str(" + v.c + ")";
			case K::VC: return "ys::V::str((" + v.c + ").v)";
			case K::TL: return "ys::V::str(" + v.c + ")";
			case K::NM: return "ys::fmt_num(" + v.c + ")";
			case K::U: if (isClassUnion(v.ty) && nonStrHook()) return "(ys::disp_at(" + std::to_string(line) + ", " + std::to_string(col) + "), ys::fmt_un(" + v.c + "))"; return "ys::fmt_un(" + v.c + ")";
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
	// evaluates v and throws the value away; a BigInt box it holds is freed
	std::string dropOf(const Em &v) { return v.big ? "ys::drop(" + v.c + ")" : "(void)(" + v.c + ")"; }
	std::string asI(const Em &v) { return v.big ? v.c : "ys::mk(" + v.c + ")"; }
	std::string asIntLike(const Em &v) { // an int-like operand (int, bool) as ys::I
		if (v.k == K::B) return "ys::mk((long long)(" + v.c + "))";
		return asI(v);
	}
	std::string asDouble(const Em &v) {
		if (v.k == K::F) return v.c;
		if (v.k == K::B) return "(double)(" + v.c + ")";
		return v.big ? "ys::tof(" + v.c + ")" : "(double)(" + v.c + ")";
	}
	Em binary(TokenType op, Em L, Em R, bool lEff, bool rEff, Expr *rexpr, Expr *lexpr, int line, int col, TypeP lt, TypeP rt);
	// native-int fast path (see FT)
	std::shared_ptr<FT> ftOf(const Em &e) {
		if (e.k == K::I && !e.big) { auto f = std::make_shared<FT>(); f->leaf = e.c; return f; }
		if (e.k == K::B) { auto f = std::make_shared<FT>(); f->leaf = "(long long)(" + e.c + ")"; return f; }
		if (e.k == K::I && e.big && e.ft && e.ftc == e.c) return e.ft;
		return nullptr;
	}
	// the value of a decimal literal leaf such as `3LL` (0 when the leaf is anything else)
	static long long litVal(const std::string &l) {
		if (l.size() < 3 || l.size() > 12 || l.compare(l.size() - 2, 2, "LL") != 0 || l[0] < '1' || l[0] > '9') return 0;
		for (size_t i = 0; i + 2 < l.size(); i++) if (l[i] < '0' || l[i] > '9') return 0;
		return std::stoll(l.substr(0, l.size() - 2));
	}
	std::shared_ptr<FT> ftBind(const FT &f, std::string &pre) { // every leaf into a temporary, left to right
		auto r = std::make_shared<FT>(f);
		if (!f.op) {
			if (litVal(f.leaf)) return r; // a literal stays visible to ftFast (A5, A6)
			std::string n = tmp(); pre += "long long " + n + " = " + f.leaf + "; "; r->leaf = n; return r;
		}
		r->a = ftBind(*f.a, pre);
		r->b = ftBind(*f.b, pre);
		return r;
	}
	std::string ftGen(const FT &f) {
		if (!f.op) return "ys::mk(" + f.leaf + ")";
		const char *fn = f.op == '+' ? "ys::add" : f.op == '-' ? "ys::sub" : f.op == '*' ? "ys::mul" : f.op == '%' ? "ys::mod" : "ys::fdiv";
		std::string w = f.where.empty() ? "" : ", " + f.where;
		if (f.a->op && f.b->op) { // two operations that can each raise: left first
			std::string x = tmp(), y = tmp();
			return "\001 ys::IT " + x + " = " + ftGen(*f.a) + "; ys::IT " + y + " = " + ftGen(*f.b) + "; " + fn + "(" + x + ", " + y + w + "); })";
		}
		return std::string(fn) + "(" + ftGen(*f.a) + ", " + ftGen(*f.b) + w + ")";
	}
	std::string ftFast(const FT &f) {
		if (!f.op) return f.leaf;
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
	// the operands es (int expressions with a shape) evaluated left to right into native ints with one overflow flag; `fin(fast names, generic code of each)` builds the use of
	// the values; when the flag is set the generic ys::I code computes it instead (`fin` is then given the generic code twice as many times)
	// the generic recompute of an expression after an overflow, out of line (A3): its calls and temporaries stay out of the fast path's registers and layout; it only names value temporaries
	std::string cold(const std::string &gen) { return "([=]() __attribute__((noinline, cold)) { return " + gen + "; })()"; }
	std::string ftUse(const std::vector<const Em *> &es, const std::function<std::string(const std::vector<std::string> &)> &finFast, const std::function<std::string(const std::vector<std::string> &)> &finGen) {
		std::string pre, calc;
		std::vector<std::string> fv, gv;
		std::vector<std::shared_ptr<FT>> bound;
		for (const Em *e : es) bound.push_back(ftBind(*ftOf(*e), pre));
		for (size_t i = 0; i < es.size(); i++) {
			std::string n = "_fr" + std::to_string(i);
			calc += "long long " + n + " = " + ftFast(*bound[i]) + "; ";
			fv.push_back(n);
			gv.push_back(ftGen(*bound[i]));
		}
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
	std::string ftSink(const Em &e, const std::string &args, bool rawName) {
		std::string pre;
		std::shared_ptr<FT> f = ftBind(*e.ft, pre);
		auto gen = [&]() { return "ys::to_int(" + ftGen(*f) + ", " + args + ")"; };
		if (f->op != '+' && f->op != '-' && f->op != '*') {
			std::string calc = "bool _ovf = false; long long _fr0 = " + ftFast(*f) + "; ";
			return "\001 " + pre + calc + "__builtin_expect(_ovf, 0) ? " + cold(gen()) + " : (_fr0); })";
		}
		bool inner = f->a->op || f->b->op;
		std::string fa = tmp(), fb = tmp(), r = tmp();
		std::string calc = inner ? "bool _ovf = false; " : "";
		calc += "long long " + fa + " = " + ftFast(*f->a) + "; long long " + fb + " = " + ftFast(*f->b) + "; ";
		const char *bi = f->op == '+' ? "__builtin_add_overflow" : f->op == '-' ? "__builtin_sub_overflow" : "__builtin_mul_overflow";
		const char *opn = f->op == '+' ? "ys::ADD" : f->op == '-' ? "ys::SUB" : "ys::MUL";
		std::string tail = "\001 long long " + r + "; if (__builtin_expect(" + bi + "(" + fa + ", " + fb + ", &" + r + "), 0)) " + (rawName ? "ys::ovf_bin(" + std::string(opn) + ", " + fa + ", " + fb + ", " + args + ")" : "ys::ovf_bin2(" + std::string(opn) + ", " + fa + ", " + fb + ", \001 static const ys::OvfSite _st{" + args + "}; &_st; }))") + "; " + r + "; })"; // a name computed at run time cannot sit in a static record
		if (!inner) return "\001 " + pre + calc + tail + "; })";
		return "\001 " + pre + calc + "__builtin_expect(_ovf, 0) ? " + cold(gen()) + " : (" + tail + "); })";
	}
	Em withFT(Em r, const Em &L, const Em &R, char op, const std::string &where) {
		auto a = ftOf(L), b = ftOf(R);
		if (!a || !b) return r;
		auto f = std::make_shared<FT>();
		f->op = op; f->a = a; f->b = b; f->where = where;
		r.ft = f; r.ftc = r.c;
		return r;
	}
	bool ftOk(const Em &e) { return e.k == K::I && e.big && e.ft && e.ftc == e.c; }
	Em binExpr(BinExpr *b);
	Em fxBinary(TokenType op, Em L, Em R, bool lEff, bool rEff, Expr *rexpr, Expr *lexpr, int line, int col);
	Em fxCall(CallExpr *c, uint8_t k);
	Em fxMethod(MethodCallExpr *m, Em recv);
	Em callExpr(CallExpr *c);
	Em bindCall(FnInfo &fi, const std::vector<Expr *> &cargs, int line, int col, const std::string &recv, const std::string &name, K retK);
	Em nsCall(MethodCallExpr *m);
	std::string objRef(Expr *x) {
		if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == "self" && cur && cur->cls) return "this";
		return "(" + ex(x).c + ")";
	}
	// can the handle x be None at run time (declared `C | None`)? The checker narrows plain variables, and a `f(@x)` call can still clear one
	// Only a plain name can be narrowed (every other `C | None` access is refused by the checker), and a narrowed name can only become None behind the
	// checker's back when a call clears it through `@name`, or when it is a global another function resets: those get the guard, the rest do not (speed).
	std::set<std::string> refNames; // the names the current function passes as `@name`
	std::set<std::string> trackedOwners; // 8G: classes whose fields may be missing (an ancestor of a class whose constructor skips super().__construct__)
	// the class that declares field fname as seen from an object of type ty, when its presence is tracked (h_<name> flag + ys_ck_<name> check)
	bool trackedF(TypeP ty, const std::string &fname) {
		if (trackedOwners.empty() || !ty) return false;
		const SType *ct = classOfType(ty);
		if (!ct || !classes.count(ct->name)) return false;
		for (CInfo *x : classes[ct->name].mro)
			for (LetStmt *l : allFields(*x))
				if (l->name == "self." + fname) return trackedOwners.count(x->name) > 0;
		return false;
	}
	bool trackedName(const std::string &fname) {
		for (auto &o : trackedOwners) for (LetStmt *l : allFields(classes[o])) if (l->name == "self." + fname) return true;
		return false;
	}
	std::set<std::string> copyNone; // classes whose __copy__ returns None: a variable bound with the hook is null
	bool mayBeNull(Expr *x) {
		if (x->type != ExprType::VAR || static_cast<VarExpr *>(x)->name == "self") return false;
		VarInfo *vi = find(static_cast<VarExpr *>(x)->name);
		if (vi && vi->ty && vi->ty->k == TK::Class && copyNone.count(vi->ty->name)) return true;
		return vi && vi->ty && vi->ty->k == TK::Union && (vi->global || refNames.count(static_cast<VarExpr *>(x)->name));
	}
	// the receiver of a field access: a null handle raises the VM's AttributeError (kind: 'g' read, 's' store; the position the VM reports)
	std::string guardObj(Expr *x, char kind, const std::string &name, int line, int col) {
		if (!mayBeNull(x)) return objRef(x);
		std::string at = std::to_string(line) + ", " + std::to_string(col);
		if (kind == 's') return "ys::nn_set(" + ex(x).c + ", " + at + ")";
		return "ys::nn_get(" + ex(x).c + ", " + quote(name) + ", " + at + ")";
	}
	struct Guard { bool on = false; std::string name; int line = 0, col = 0; } guard; // set by methodCall for the next bindCall
	int recvBorrow = 0; // set by methodCall for the next bindCall: the receiver is a plain local handle nothing can rebind during the call, so a temporary may borrow it (no refcount traffic)
	bool simpleObj(Expr *x) { // a variable, self or a chain of fields / elements of those: evaluating it has no effect
		if (x->type == ExprType::VAR) return true;
		if (x->type == ExprType::GET) return simpleObj(static_cast<GetExpr *>(x)->object);
		if (x->type == ExprType::INDEX) { auto *ix = static_cast<IndexExpr *>(x); return simpleObj(ix->base) && (ix->index->type == ExprType::NUMBER || (ix->index->type == ExprType::STRING && ix->base->sty && ix->base->sty->k == TK::Dict)); }
		return false;
	}
	Em methodCall(MethodCallExpr *m);
	bool spawnLam = false; // the lambda being emitted is the body of a `spawn<<..>>`: its captures are copies (a handle is shared)
	std::map<std::string, std::vector<TypeP>> selElems; // select object -> the element type of each case
	bool concCallEmit(CallExpr *c, Em &out);
	bool concMethodEmit(MethodCallExpr *m, Em &out);
	bool spawnNamedEmit(CallExpr *in, TypeP styT, const std::string &R, int line, int col, const std::string &L, const std::string &spawnTail, Em &out);
	bool concStaticEmit(MethodCallExpr *m, Em &out);
	bool concGetEmit(GetExpr *g, Em &out);
	bool concLetEmit(LetStmt *l, std::string &out, bool global);
	Em indexExpr(IndexExpr *ix);
	std::string handle(Expr *x, TypeP et);
	bool isPlace(Expr *x);
	std::string vOf(const Em &v, int line, int col) {
		switch (v.k) {
		case K::I: case K::F: case K::B: case K::S: case K::LI: case K::LF: case K::LB: return "ys::V::of(" + v.c + ")";
		case K::FX: return "ys::fx::to_v<" + cppT(v.ty) + ">(" + v.c + ")";
		case K::LX: return "ys::vof(" + v.c + ")";
		case K::G: return "ys::vof(" + v.c + ")";
		case K::T: return "ys::vof(" + v.c + ")";
		case K::FN: return "ys::vfn(" + v.c + ")";
		case K::D: { K dk = kindOf(v.ty->args[0]), dv = kindOf(v.ty->args[1]); if (!(dk == K::I || dk == K::S) || !(dv == K::I || dv == K::F || dv == K::B || dv == K::S || dv == K::LI || dv == K::LF || dv == K::LB) || bigT(v.ty->args[0]) || bigT(v.ty->args[1])) unsup("argument of this type for a library call", line, col); return "ys::vof(" + v.c + ")"; }
		case K::NL: return "((void)(" + v.c + "), ys::V::none())";
		case K::SE: if (kindOf(v.ty->args[0]) != K::I) unsup("argument of this type for a library call", line, col); return "ys::vof(ys::ssnap(" + v.c + "))"; // a set[int] as a list, in the table's order
		case K::P: { K ik = kindOf(optInner(v.ty)); if (!(ik == K::I || ik == K::F || ik == K::B || ik == K::S)) unsup("argument of this type for a library call", line, col); return "ys::vof(" + v.c + ")"; }
		case K::RG: return v.c;
		case K::VC: return "(" + v.c + ").v";
		case K::TL: return v.c;
		case K::NM: case K::U: if (isClassUnion(v.ty)) unsup("a union of objects as a library argument", line, col); return "ys::vof(" + v.c + ")";
		default: unsup("argument of this type for a library call", line, col);
		}
	}
	// result of a boxed library call, by static type
	Em fromV(const std::string &v, TypeP t, int line, int col) {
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
		case K::U: if (isClassUnion(t)) unsup("a union of objects from a library call", line, col); r.c = "ys::from<" + cppT(t) + ">(" + v + ")"; break;
		case K::T: r.c = "ys::from<" + cppT(t) + ">(" + v + ")"; break;
		case K::SE: r.c = "ys::from<" + cppT(t) + ">(" + v + ")"; break;
		case K::D: if ((dictCell(t->args[1]) && !(t->args[1]->k == TK::List && (kindOf(t->args[1]) == K::LI || kindOf(t->args[1]) == K::LF || kindOf(t->args[1]) == K::LB))) || bigT(t->args[1]) || kindOf(t->args[1]) == K::NM || kindOf(t->args[1]) == K::U) unsup("library result of type " + t->str(), line, col); r.c = "ys::from<" + cppT(t) + ">(" + v + ")"; r.ty = t; break;
		case K::RG: r.c = v; r.ty = t; break;
		case K::P: r.c = "ys::from_opt<" + cppT(optInner(t)) + ">(" + v + ")"; break;
		case K::N: r.c = "((void)" + v + ")"; break;
		default: unsup("library result of type " + (t ? t->str() : std::string("?")), line, col);
		}
		return r;
	}
	std::string loc(Expr *e) { return std::to_string(e->line) + ", " + std::to_string(e->col); }
	Em libCall(const std::string &owner, const std::string &name, const std::vector<Expr *> &args, TypeP sty, int line, int col);
	Em libCall0(const std::string &owner, const std::string &name, const std::vector<Expr *> &args, TypeP sty, int line, int col);
	// FFI (docs/ffi.md): `extern` functions are direct calls through function pointers that are resolved when the program starts (src/transpiler/ffi_emit.inc)
	std::set<uint64_t> ffiDeclared;
	void ffiPrepare(const std::vector<Stmt *> &prog);
	void ffiTop(LetStmt *l);
	std::string ffiBody(FuncStmt *f);
};

// ======================================================================================================= expressions
Em Emitter::ex0(Expr *e, bool discard) {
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
		if (v->name == "self" && cur && cur->cls) return Em{"ys::op<C_" + cur->cls->name + ">(this)", K::O, false, e->sty};
		VarInfo *vi = find(v->name);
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
		if (vi->eref && isList(vi->k) && !vi->gcnt.size() && vi->ty) return Em{vi->cpp + ".ref()", vi->k, false, vi->ty}; // 8F: a reference to a dict entry that is a list: the list itself (a place), ReferenceError when dead
		if (vi->eref) return Em{vi->k == K::B ? "((bool)" + vi->cpp + ".val())" : vi->cpp + ".val()", vi->k}; // ReferenceError when dead; no statement that bumps the counter mentions q (erefCheck)
		if (vi->k == K::X && errVars.count(v->name)) return Em{vi->cpp, K::ER};
		if (vi->k == K::X) unsup("use of an error value", e->line, e->col);
		if (vi->dyn) return Em{"ys::clone(" + vi->cpp + ")", K::I, true};
		if (vi->boxed) return Em{"(*" + vi->cpp + ")", vi->k};
		if (vi->k == K::P) { // the checker narrowed the name: the node has the plain type
			K want = kindOf(e->sty);
			if (want == K::N || want == K::NL) return Em{"nullptr", K::NL};
			if (want != K::P) return Em{"ys::unopt(" + vi->cpp + ")", want, false, e->sty};
		}
		if (vi->k == K::U && vi->ty && e->sty && flatListT(e->sty) && (hasMember(vi->ty, TK::List) || hasMember(vi->ty, TK::Dict))) return Em{"(*std::get<" + altCpp(e->sty) + ">(" + vi->cpp + "))", kindOf(e->sty), false, e->sty}; // LT8B: narrowed to the list member
		if (vi->k == K::U && vi->ty && e->sty && (kindOf(e->sty) == K::I || kindOf(e->sty) == K::F || kindOf(e->sty) == K::B || kindOf(e->sty) == K::S || (kindOf(e->sty) == K::O && e->sty->k == TK::Class)) && !bigT(e->sty)) return Em{"std::get<" + altCpp(e->sty) + ">(" + vi->cpp + ")", kindOf(e->sty), false, kindOf(e->sty) == K::O ? e->sty : nullptr}; // the checker narrowed the name to one member (S18)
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
				v.c = std::string(holdsObj(v.ty) ? "(ys::clone_at(" + loc(e) + "), " : "(") + "ys::deep(" + v.c + "))";
			}
			else if (isList(v.k) || v.k == K::S) v.c = std::string(cppOf(v.k)) + "(" + v.c + ")";
			else if (v.k == K::LX) v.c = cppT(v.ty) + "(" + v.c + ")";
			else if (v.k == K::TO) v.c = "(ys::clone_at(" + loc(e) + "), ys::dp(" + v.c + "))";
			else if (v.k == K::D && v.ty->args[1]->k == TK::Class) v.c = "(ys::clone_at(" + loc(e) + "), ys::dp(" + v.c + "))";
			else if (v.k == K::D) v.c = std::string(dictCell(v.ty->args[1]) ? "ys::ddeep(" : "ys::dcopy(") + v.c + ")";
			else if (v.k == K::SE) v.c = "ys::scopy(" + v.c + ")";
			else if (v.k == K::TL) v.c = "ys::tl_deep(" + v.c + ")";
			else if (v.k == K::VC) v.c = "ys::Vec(" + v.c + ")"; // a new VectorObject (a temporary is the copy already)
			// a tuple is immutable: `$t` is the tuple
			return v;
	}
	case ExprType::TERNARY: {
		auto *t = static_cast<TernaryExpr *>(e);
		Em a = ex(t->trueBranch), b = ex(t->falseBranch);
		K k = kindOf(e->sty);
		if (k == K::X && e->sty && e->sty->k == TK::Union && e->sty->args.size() == 2 && ((e->sty->args[0]->k == TK::Int && e->sty->args[1]->k == TK::BigInt) || (e->sty->args[0]->k == TK::BigInt && e->sty->args[1]->k == TK::Int)) && a.k == K::I && b.k == K::I) {
			// `int | bigint`: the value of the branch taken, an int or a BigInt as it is
			Em u{"(" + condOf(t->condition) + " ? " + asI(a) + " : " + asI(b) + ")", K::I, true, nullptr};
			return u;
		}
		if (k == K::X || k == K::N) unsup("conditional of type " + e->sty->str(), e->line, e->col);
		Em r;
		r.k = k;
		if (k == K::P) {
				Sink sk{"ys::S_TYPED", "", e->line, e->col};
				std::string T = cppT(e->sty);
				return Em{"(" + condOf(t->condition) + " ? " + T + "(" + conv(a, K::P, sk, e->line, e->col, e->sty) + ") : " + T + "(" + conv(b, K::P, sk, e->line, e->col, e->sty) + "))", K::P, false, e->sty};
			}
		if (k == K::NM) {
			auto nm = [&](const Em &v) { return v.k == K::NM ? v.c : v.k == K::F ? "ys::Num(" + v.c + ")" : v.big ? "ys::Num(" + v.c + ")" : "ys::Num((long long)(" + v.c + "))"; };
			return Em{"(" + condOf(t->condition) + " ? " + nm(a) + " : " + nm(b) + ")", K::NM, false, e->sty};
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
			if (k == K::G) unsup("conditional that yields a list of lists or strings", e->line, e->col);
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
			r.c = "(" + condOf(t->condition) + " ? " + std::string(cppOf(k)) + "(" + a.c + ") : " + std::string(cppOf(k)) + "(" + b.c + "))";
		}
		return r;
	}
	case ExprType::FSTRING: {
		auto *f = static_cast<FStringExpr *>(e);
		std::string s = "\001 std::string _s;";
		for (Expr *p : f->parts) {
			if (p->type == ExprType::STRING) { s += " _s += " + strLit(static_cast<StringExpr *>(p)->val) + ";"; continue; }
			if (!p->sty) unsup("f-string part without a type", p->line, p->col);
			if (p->type == ExprType::CALL && static_cast<CallExpr *>(p)->name == "__format__") {
				auto *c = static_cast<CallExpr *>(p);
				if (c->args.size() != 2) unsup("format spec", p->line, p->col);
				Em v = ex(c->args[0]), sp = ex(c->args[1]);
				if (sp.k != K::S) unsup("format spec", p->line, p->col);
				if (v.k == K::O) { // 8J: an object formats as its text (valueToString) under a text spec; a type letter makes the VM name the class in its error: refused
					std::string q;
					size_t qn = 0;
					if (!asStrLit(sp.c, q, qn)) unsup("format spec of an object that is not a literal", p->line, p->col);
					char last = q.size() > 2 ? q[q.size() - 2] : 0;
					if (isalpha((unsigned char)last) && last != 's') unsup("format spec of an object with a type letter", p->line, p->col);
					s += " _s += ys::as_s(ys::call_func(\"__format__\", {ys::V::of(" + fmtAny(v, p->line, p->col) + "), ys::V::of(" + sp.c + ")}, " + loc(p) + "));";
					continue;
				}
				s += " _s += ys::as_s(ys::call_func(\"__format__\", {" + vOf(v, p->line, p->col) + ", ys::V::of(" + sp.c + ")}, " + loc(p) + "));";
				continue;
			}
			s += " _s += " + fmtAny(ex(p), p->line, p->col) + ";";
		}
		s += " _s; })";
		return Em{s, K::S};
	}
	case ExprType::LIST: {
		auto *l = static_cast<ListExpr *>(e);
		for (auto &el : l->elements) // LT8A: `[@l[0]]` holds a copy of the value (probed: the VM does not keep the reference)
			if (el->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(el)->mode == CopyMode::REF && el->sty && (el->sty->k == TK::Int || el->sty->k == TK::Float || el->sty->k == TK::Bool || el->sty->k == TK::Str) && static_cast<OwnershipExpr *>(el)->expr->sty && static_cast<OwnershipExpr *>(el)->expr->sty->k == el->sty->k) el = static_cast<OwnershipExpr *>(el)->expr;
			K k = kindOf(e->sty);
			if (jsonT(e->sty)) { // a list literal of json values: the VM's list, filled in order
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
				for (size_t i = 0; i < l->elements.size(); i++) s2 += (i ? ", " : "") + convE(l->elements[i], K::O, sk);
				return Em{gcT(s2 + "}"), k, false, e->sty};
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
			if (!isList(k)) unsup("list literal of type " + e->sty->str(), e->line, e->col);
			K ek = elemOf(k);
		Sink sk{"ys::S_ELEM", "", e->line, e->col};
		if (ek == K::I && !bigT(e->sty->args[0])) { // an int expression that can outgrow 64 bits: the VM keeps the BigInt in the (untyped) list; a typed `let` / `return` of it is a type mismatch
			bool anyBig = false;
			for (Expr *x : l->elements) if (ex(x).big && !safeInt(x)) anyBig = true;
			if (anyBig && e == compSinkExpr && !compSinkPrint) {
				std::string s = "ys::comp_li(std::vector<ys::I>{";
				for (size_t i = 0; i < l->elements.size(); i++) {
					Em v = ex(l->elements[i]);
					s += (i ? ", " : "") + (v.big && !safeInt(l->elements[i]) ? v.c : "ys::mk(" + convE(l->elements[i], K::I, sk) + ")");
				}
				return Em{s + "}, " + quote(compSinkPre) + ", " + std::to_string(compSinkLine) + ", " + std::to_string(compSinkCol) + ")", k};
			}
		}
		std::string s = std::string(cppOf(k)) + "{";
		for (size_t i = 0; i < l->elements.size(); i++) {
			if (i) s += ", ";
			if (ek == K::I && ex(l->elements[i]).big && !safeInt(l->elements[i]))
				unsup("list literal with an int expression that can overflow (the VM keeps the BigInt in an untyped list)", l->elements[i]->line, l->elements[i]->col);
			std::string v = convE(l->elements[i], ek, sk);
			s += ek == K::B ? "(ys::B8)(" + v + ")" : v;
		}
		return Em{gcT(s + "}"), k};
	}
	case ExprType::SET: { // OP_BUILD_SET adds the elements in source order (insertion-ordered table)
		auto *sl = static_cast<SetExpr *>(e);
		if (e == printArg && !sl->elements.empty() && e->sty->args.size() == 1 && e->sty->args[0]->k == TK::Class && classOfType(e->sty->args[0]) && kindOf(e->sty->args[0]) == K::O) { // 8H: `println({a, b})` of objects of one class
			std::string parts, T;
			for (size_t i = 0; i < sl->elements.size(); i++) {
				Em v = ex(sl->elements[i]);
				if (v.k != K::O || !v.ty || (i && cppT(v.ty) != T)) unsup("set literal of objects of different classes", e->line, e->col);
				T = cppT(v.ty);
				if (dunderOn(v.ty, "__equal__") || dunderOn(v.ty, "__hash__")) unsup("set literal of objects whose class has its own equality or hash", e->line, e->col);
				parts += (i ? ", " : "") + v.c;
			}
			return Em{(nonStrHook() ? "(ys::disp_at(" + std::to_string(e->line) + ", " + std::to_string(e->col) + "), " : std::string("(")) + "ys::fmt_oset(std::vector<" + T + ">{" + parts + "}))", K::S};
		}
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
		if (kindOf(e->sty) == K::TL) return tlLit(tl);
		if (e == printArg && !tl->elements.empty() && e->sty->args.size() == tl->elements.size()) { // 8H: `println((a, b))` of objects: only the printed text is made
			bool all = true;
			for (Expr *x : tl->elements) all = all && x->sty && x->sty->k == TK::Class && classOfType(x->sty) && kindOf(x->sty) == K::O;
			if (all) {
				std::string parts;
				for (size_t i = 0; i < tl->elements.size(); i++) parts += (i ? ", " : "") + std::string("ys::lstr_o(") + ex(tl->elements[i]).c + ")";
				return Em{(nonStrHook() ? "(ys::disp_at(" + std::to_string(e->line) + ", " + std::to_string(e->col) + "), " : std::string("(")) + "ys::fmt_otup({" + parts + "}))", K::S};
			}
		}
		if (kindOf(e->sty) == K::TO && tl->elements.size() == e->sty->args.size()) { // 8J: a tuple of objects and scalars
			Sink sk{"ys::S_TYPED", "", e->line, e->col};
			std::string s = cppT(e->sty) + "{";
			for (size_t i = 0; i < tl->elements.size(); i++) {
				Em v = ex(tl->elements[i]);
				if (v.big && !safeInt(tl->elements[i])) unsup("tuple element that can overflow", e->line, e->col);
				TypeP et = e->sty->args[i];
				s += (i ? ", " : "") + conv(v, kindOf(et), sk, tl->elements[i]->line, tl->elements[i]->col, et);
			}
			return Em{s + "}", K::TO, false, e->sty};
		}
		if (kindOf(e->sty) != K::T || tl->elements.size() != e->sty->args.size()) unsup("tuple literal of type " + e->sty->str(), e->line, e->col);
		Sink sk{"ys::S_TYPED", "", e->line, e->col};
		bool anyBig = false;
		std::vector<size_t> bigAt;
		for (size_t i = 0; i < tl->elements.size(); i++) { // does an element's value outgrow 64 bits? (the static type does not say)
			Em v0 = ex(tl->elements[i]);
			if (v0.big && !safeInt(tl->elements[i])) { anyBig = true; bigAt.push_back(i); }
		}
		if (anyBig) {
			if (e != tupSinkExpr) unsup("tuple element that can overflow (the VM words the error as a tuple type mismatch)", e->line, e->col);
			for (auto *a : e->sty->args) if (a->k == TK::Enum || a->k == TK::Tuple) unsup("overflowing tuple with enum or nested tuple elements", e->line, e->col);
			// every element is evaluated in order into a temporary; a boxed int among them raises the VM's error, which names the statement
			std::string r = tmp(), s2 = "\001 ", names, flags, built;
			for (size_t i = 0; i < tl->elements.size(); i++) {
				Em v = ex(tl->elements[i]);
				std::string t = r + "e" + std::to_string(i);
				bool isBig = std::find(bigAt.begin(), bigAt.end(), i) != bigAt.end();
				TypeP et = e->sty->args[i];
				if (isBig) {
					s2 += "ys::I " + t + " = " + v.c + "; ";
					flags += (i ? ", " : "") + t;
					built += (i ? ", " : "") + t + ".v";
				} else {
					s2 += cppT(et) + " " + t + " = " + conv(v, kindOf(et), sk, tl->elements[i]->line, tl->elements[i]->col, et) + "; ";
					flags += (i ? ", " : "") + std::string("ys::mk(0)");
					built += (i ? ", " : "") + std::string("std::move(") + t + ")";
				}
				names += (i ? ", " : "") + quote(vmTypeWord(et));
			}
			s2 += "ys::raise_tuple_big(" + quote(tupSinkPre) + ", " + quote(vmTypeWord(e->sty)) + ", {" + names + "}, {" + flags + "}, " + std::to_string(tupSinkLine) + ", " + std::to_string(tupSinkCol) + "); ";
			return Em{s2 + cppT(e->sty) + "{" + built + "}; })", K::T, false, e->sty};
		}
		std::string s = cppT(e->sty) + "{";
		for (size_t i = 0; i < tl->elements.size(); i++) {
			Em v = ex(tl->elements[i]);
			if (v.big && !safeInt(tl->elements[i])) { anyBig = true; bigAt.push_back(i); }
			TypeP et = e->sty->args[i];
			s += (i ? ", " : "") + conv(v, kindOf(et), sk, tl->elements[i]->line, tl->elements[i]->col, et); // braced list: left to right
		}
		return Em{s + "}", K::T, false, e->sty};
	}
	case ExprType::DICT: {
		auto *dl = static_cast<DictExpr *>(e);
		if (jsonT(e->sty)) { // a dict literal of json values: the VM's dict, filled in order
			std::string s2 = "([&]() { ys::V _d = ys::V::newdict();";
			for (auto &kv : dl->items) s2 += " ys::V::dict_put(_d, " + vOf(ex(kv.first), e->line, e->col) + ", " + vOf(ex(kv.second), e->line, e->col) + ");";
			return Em{s2 + " return _d; })()", K::RG, false, e->sty};
		}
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
			Em k = ex(kv.first), v = ex(kv.second);
			if ((k.big && !safeInt(kv.first)) || (v.big && !safeInt(kv.second))) unsup("dict literal with an int expression that can overflow (the VM words the error as a dict type mismatch)", e->line, e->col);
			std::string tk = r + "k" + std::to_string(n), tv = r + "v" + std::to_string(n);
			if (objKey(e->sty->args[0])) { if (!k.ty || cppT(k.ty) != cppT(e->sty->args[0])) unsup("dict keyed by objects built from another class", e->line, e->col); s += " " + cppKey(e->sty->args[0]) + " " + tk + " = " + conv(k, kk, sk, kv.first->line, kv.first->col, e->sty->args[0]) + "; " + cppT(e->sty->args[1]) + " " + tv + " = " + conv(v, vk, sk, kv.second->line, kv.second->col, e->sty->args[1]) + ";"; rev += " " + r + ".insert_or_assign(std::move(" + tk + "), std::move(" + tv + "));"; n++; continue; }
			if (dictCell(e->sty->args[1])) {
				if (kv.second->type == ExprType::VAR && e->sty->args[1]->k == TK::List) { // 8H: the variable's own cell (it is boxed: computeBoxed)
					s += " " + cppT(e->sty->args[0]) + " " + tk + " = " + conv(k, kk, sk, kv.first->line, kv.first->col, e->sty->args[0]) + "; ys::Cp<" + cppT(e->sty->args[1]) + "> " + tv + " = " + handle(kv.second, e->sty->args[1]) + ";";
				} else {
				if (!(kv.second->type == ExprType::LIST || kv.second->type == ExprType::DICT || kv.second->type == ExprType::COMPREHENSION)) unsup("dict literal whose list or dict value is not a fresh list or dict (the VM shares it)", e->line, e->col);
				s += " " + cppT(e->sty->args[0]) + " " + tk + " = " + conv(k, kk, sk, kv.first->line, kv.first->col, e->sty->args[0]) + "; ys::Cp<" + cppT(e->sty->args[1]) + "> " + tv + " = ys::mkc<" + cppT(e->sty->args[1]) + ">(" + conv(v, vk, sk, kv.second->line, kv.second->col, e->sty->args[1]) + ");";
				}
			} else
			s += " " + cppT(e->sty->args[0]) + " " + tk + " = " + conv(k, kk, sk, kv.first->line, kv.first->col, e->sty->args[0]) + "; " + cppT(e->sty->args[1]) + " " + tv + " = " + conv(v, vk, sk, kv.second->line, kv.second->col, e->sty->args[1]) + ";";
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
			std::string base = g->object->type == ExprType::VAR && errVars.count(static_cast<VarExpr *>(g->object)->name) ? "v_" + static_cast<VarExpr *>(g->object)->name : "(" + ex(g->object).c + ")";
			if (g->name == "message") return Em{base + ".message()", K::S};
			if (g->name == "code") return Em{"ys::mk(" + base + ".code())", K::I, true};
			if (g->name == "line") return Em{"(long long)" + base + ".line()", K::I};
			if (g->name == "col") return Em{"(long long)" + base + ".col()", K::I};
			if (g->name == "__class_name__") return Em{base + ".type()", K::S};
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
			if (g->name == "__function_count__" || g->name == "__var_count__" || g->name == "__all_count__" || g->name == "__var_names__" || g->name == "__all_names__" || g->name == "__ordered_var_names__") { // generics 4: the names the VM lists, counted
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
					for (auto *bd : {&x->decl->publicBody, &x->decl->privateBody, &x->decl->protectedBody})
						for (Stmt *st : *bd)
							if (st->type == StmtType::FUNC) names.insert(static_cast<FuncStmt *>(st)->genericOrigin.empty() ? static_cast<FuncStmt *>(st)->name : static_cast<FuncStmt *>(st)->genericOrigin);
					for (auto &em : x->decl->erasedMethods) names.insert(em.first);
				}
				std::string n = "(long long)" + std::to_string(names.size());
				return Em{recvC.empty() ? n : "((void)" + recvC + ", " + n + ")", K::I, false, e->sty};
			}
			const bool valRefl = g->name == "__var_values__" || g->name == "__var_pairs__" || g->name == "__var_reverse_pairs__" || g->name == "__variable_pairs__";
			if ((g->name == "__function_names__" || g->name == "__variable_names__" || valRefl) && g->object->sty) { // 8L: the names by access level, sorted, merged over the MRO (probed); a class nothing derives from, or a fresh instance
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
				if (!classes.count(cn) || !classes[cn].errRoot.empty() || kindOf(e->sty) != (valRefl ? K::RG : K::D)) unsup("attribute ." + g->name, e->line, e->col);
				CInfo &ci = classes[cn];
				std::set<std::string> fn[3], cv[3], iv[3]; // public, private, protected
				std::map<CInfo *, std::map<std::string, int>> stAcc; // the section each class-body variable was written in
				for (CInfo *x : ci.mro) {
					if (!x->decl || !x->errRoot.empty()) unsup(g->name + " of a class chain with a built-in error", e->line, e->col);
					std::vector<Stmt *> *bodies[3] = {&x->decl->publicBody, &x->decl->privateBody, &x->decl->protectedBody};
					for (int a = 0; a < 3; a++)
						for (Stmt *st : *bodies[a]) {
							if (st->type == StmtType::FUNC) fn[a].insert(static_cast<FuncStmt *>(st)->genericOrigin.empty() ? static_cast<FuncStmt *>(st)->name : static_cast<FuncStmt *>(st)->genericOrigin); // a generic method instance (`map_str`) is the method the program wrote (`map`)
							else if (st->type == StmtType::LET) { std::string ln = static_cast<LetStmt *>(st)->name; if (valRefl && ln.compare(0, 5, "self.") == 0) unsup(g->name + " of a class that declares an instance field in its body", e->line, e->col); std::string sn = ln.compare(0, 4, "obj.") == 0 ? ln.substr(4) : ln; cv[a].insert(sn); stAcc[x][sn] = a; }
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
				if (valRefl) { // the VM's order (src/reflection.cpp orderedFields, vm.cpp): base classes first, each in the order its constructor declares; values read now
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
							int own = 0, nearAcc = 0;
							accOfInst(&ci, n, own);
							for (CInfo *x : ci.mro) if (accOfInst(x, n, nearAcc) || (stAcc.count(x) && stAcc[x].count(n) && (nearAcc = stAcc[x][n], true))) break;
							items.push_back(It{n, "o_->f_" + n, l->sty, own, nearAcc, true});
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
				if (!(fk == K::N && e->sty && e->sty->k == TK::None) && !(fk == K::I || fk == K::F || fk == K::FX || fk == K::B || fk == K::S || fk == K::LI || fk == K::LF || fk == K::LB || fk == K::O || fk == K::LO || fk == K::G || fk == K::P || fk == K::U || fk == K::NM || fk == K::ER || fk == K::CL || fk == K::FN || (fk == K::D && dictScalar(e->sty)) || (fk == K::RG && e->sty && (e->sty->k == TK::Bytes || e->sty->k == TK::Tuple)))) unsup("field of type " + (e->sty ? e->sty->str() : std::string("?")), e->line, e->col);
				const std::string ck = trackedF(g->object->sty, g->name) ? "->ys_ck_" + g->name + "(" + std::to_string(g->line) + ", " + std::to_string(g->col) + ")" : std::string();
				if (narrowedOpt(g)) return Em{guardObj(g->object, 'g', g->name, g->line, g->col) + ck + "->f_" + g->name + ".value()", fk, false, e->sty};
				return Em{guardObj(g->object, 'g', g->name, g->line, g->col) + ck + "->f_" + g->name, fk, false, e->sty};
			}
		if (libClassType(g->object->sty) && strictLibField(g->object->sty->name, g->name, nullptr)) { // a property of a library object: the field of the VM's instance
			Em recv = ex(g->object);
			std::string rv = tmp();
			return fromV("\001 ys::V " + rv + " = " + recv.c + "; ys::get_field(" + rv + ", " + quote(g->name) + ", " + std::to_string(g->line) + ", " + std::to_string(g->col) + "); })", e->sty, e->line, e->col);
		}
		if (g->object->sty && g->object->sty->k == TK::Union && kindOf(g->object->sty) == K::U && isClassUnion(g->object->sty) && e->sty) { // a field every class of the union has, with one type (checked): read through the variant
			K fk = kindOf(e->sty);
			bool simple = fk == K::I || fk == K::F || fk == K::B || fk == K::S;
			for (TypeP a : g->object->sty->args) if (a->k != TK::Class || !classOfType(a) || trackedF(a, g->name)) simple = false;
			if (simple && !bigT(e->sty)) {
				Em o = ex(g->object);
				return Em{"std::visit([&](const auto &o_) -> " + cppT(e->sty) + " { return o_->f_" + g->name + "; }, " + o.c + ")", fk, false, e->sty};
			}
		}
		if (g->object->sty && g->object->sty->k == TK::Class && g->object->sty->name == "object") unsup("member ." + g->name + " of an `object()` read without narrowing (needs `if o is C as v:`)", e->line, e->col);
		unsup("attribute ." + g->name, e->line, e->col);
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
		return ix->base->sty && kindOf(ix->base->sty) == K::G && isPlace(ix->base);
	}
	return false;
}

// the std::shared_ptr a list element takes for the expression x (element type et): the VM puts the very object into the list when x is a
// variable or an element, and a fresh object otherwise (probed in docs/strict-mode-log-s4.md)
std::string Emitter::handle(Expr *x, TypeP et) {
	std::string T = cppT(et);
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
		if (kindOf(et) == K::FN && (!vi || !vi->boxed)) break; // a function value is a shared std::function (its captures are shared boxes): the list takes a copy in a cell of its own
		if (!vi) unsup("name in a list", x->line, x->col);
		if (!vi->boxed && kindOf(et) == K::D && retLit && fins.empty() && !vi->global && !vi->viaRef && !vi->capBoxed && !vi->eref && !vi->isAlias && !vi->dyn && !vi->borrowed) { // 8M: shortcut: only `return [.., d]` of a local or by-value dict: nothing can reach d after the return
			for (Expr *el : static_cast<ListExpr *>(retLit)->elements) if (el == x) return "ys::mkc<" + cppT(et) + ">(" + vi->cpp + ")";
		}
		if (!vi->boxed) unsup("sharing a variable that is not held in a cell", x->line, x->col);
		return vi->cpp;
	}
	case ExprType::INDEX: {
		auto *ix = static_cast<IndexExpr *>(x);
		if (ix->base->sty && kindOf(ix->base->sty) == K::D && dictCell(ix->base->sty->args[1])) unsup("a list held by a dict put in a list (the VM shares it)", x->line, x->col);
		if (ix->index->type != ExprType::RANGE && ix->index->type != ExprType::SLICE && ix->base->sty && kindOf(ix->base->sty) == K::G) {
			Em base = ex(ix->base), idx = ex(ix->index);
			if (idx.k != K::I) unsup("index of this type", x->line, x->col);
			return "ys::at(" + base.c + ", " + idx.c + ", " + loc(ix) + ")";
		}
		break;
	}
	case ExprType::OWNERSHIP: {
		auto *o = static_cast<OwnershipExpr *>(x);
		if (o->mode == CopyMode::REF) unsup("reference expression", x->line, x->col);
		return "ys::mkc<" + T + ">(" + ex(x).c + ")";
	}
	case ExprType::TERNARY: unsup("conditional in a list element", x->line, x->col);
	case ExprType::GET: if (x->res && (x->res->kind == Resolved::BoundMethod || x->res->kind == Resolved::UnboundMethod || x->res->kind == Resolved::ModuleFunction)) break; // a function value: the list takes a copy
		unsup("attribute in a list element", x->line, x->col);
	default: break;
	}
	if (CallExpr *tc = twinCallOf(x)) { // generics v5 (5a): the instance hands back the very cell the VM would share
		if (cppT(fns[tc->res->decl].retTy) != T) unsup("a generic call whose result the VM shares, put in a list of another type", x->line, x->col);
		return twinCell(tc);
	}
	if ((isList(kindOf(et)) || kindOf(et) == K::G || kindOf(et) == K::LX) && (x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL) && !freshListExpr(x)) // LT8I: a call can return a list that is held elsewhere (`return self.items`); the VM puts that very list into this one
		unsup("a call that may return a list held elsewhere, put in a list (the VM shares it)", x->line, x->col);
	Em v = ex(x);
	if (v.k != kindOf(et)) unsup("list element of another type", x->line, x->col);
	return "ys::mkc<" + T + ">(" + v.c + ")";
}

Em Emitter::indexExpr(IndexExpr *ix) {
	if (twinCallOf(ix->base) && ix->index->type != ExprType::RANGE && ix->index->type != ExprType::SLICE) return withTwinRecv(ix->base, [&] { return indexExpr(ix); });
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
	if (ix->base->sty && (ix->base->sty->k == TK::Bytes || libList(ix->base->sty) || (jsonT(ix->base->sty) && ix->base->sty->k != TK::Json) || (ix->base->sty->k == TK::Tuple && kindOf(ix->base->sty) == K::RG))) { // (a tuple of any length too) bytes: the VM's own indexing on the BytesObject (reads only; a store is refused where it is emitted)
		Em base = ex(ix->base);
		if (ix->index->type == ExprType::SLICE) {
			auto *sl = static_cast<SliceExpr *>(ix->index);
			Expr *parts[3] = {sl->start, sl->end, sl->step};
			std::string args;
			for (int i = 0; i < 3; i++) {
				if (!parts[i]) { args += ", ys::V::none()"; continue; }
				Em v = ex(parts[i]);
				if (v.k != K::I) unsup("slice bound of this type", ix->line, ix->col);
				args += ", " + vOf(v, ix->line, ix->col);
			}
			return Em{"ys::vm_slice(" + base.c + args + ", " + where + ")", K::RG, false, ix->sty};
		}
		if (ix->index->type == ExprType::RANGE) unsup("a range as the index of bytes", ix->line, ix->col);
		Em idx = ex(ix->index);
		if (idx.k != K::I && !(idx.k == K::S && ix->base->sty->k == TK::Dict && jsonT(ix->base->sty))) unsup("index of this type", ix->line, ix->col);
		return fromV("ys::vm_index(" + base.c + ", " + vOf(idx, ix->line, ix->col) + ", " + where + ")", ix->sty, ix->line, ix->col);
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
		std::string pre, args;
		Expr *parts[3] = {sl->start, sl->end, sl->step};
		for (int i = 0; i < 3; i++) {
			std::string t = tmp();
			if (!parts[i]) { pre += "ys::IT " + t + " = ys::mk(0); "; args += "false, " + t + ", "; continue; }
			Em v = ex(parts[i]);
			if (v.k != K::I) unsup("slice bound of this type", ix->line, ix->col);
			pre += "ys::IT " + t + " = " + asI(v) + "; ";
			args += "true, " + t + ", ";
		}
		std::string b = tmp();
		std::string fn = base.k == K::S ? "ys::str_pslice" : "ys::list_pslice";
		return Em{"\001 auto " + b + " = " + base.c + "; " + pre + fn + "(" + b + ", " + args + where + "); })", base.k, false, base.ty};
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
		std::string sa = tmp(), sb = tmp(), sc = tmp();
		std::string code = "\001 ys::IT " + sa + " = " + asI(a) + "; ys::IT " + sb + " = " + asI(b) + "; ys::IT " + sc + " = " + st + "; ys::" + std::string(base.k == K::S ? "str_slice" : "list_slice") + "(" + base.c + ", " + sa + ", " + sb + ", " + (r->endInclusive ? "true" : "false") + ", " + sc + ", " + where + "); })";
		return Em{code, base.k, false, base.ty};
	}
	Em base = ex(ix->base);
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
		std::string i = idx.big ? "ys::vec_small(" + idx.c + ", " + where + ")" : idx.c;
		return Em{std::string("ys::vec_get") + (ek == K::I ? "i" : "f") + "(" + base.c + ", " + i + ", " + where + ")", ek, false, ix->sty};
	}
	if (base.k == K::T || base.k == K::TO) { // a literal index only (the checker types the element from it)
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
		if (base.k == K::TO && kindOf(et) == K::O && !toIdxOk.count(ix)) unsup("an object element of a tuple used other than to read a field or compare identity (the VM's tuple makes it const)", ix->line, ix->col);
		return Em{"ys::tget<" + std::to_string(at) + ">(" + base.c + ")", kindOf(et), false, et};
	}
	Em idx = ex(ix->index);
	if (base.k == K::D) {
		TypeP vt = base.ty->args[1];
		if (keyUnion(base.ty->args[0]) && idx.k != K::U && !idx.big) { Sink uk{"ys::S_TYPED", "", ix->line, ix->col}; idx = Em{conv(idx, K::U, uk, ix->line, ix->col, base.ty->args[0]), K::U, false, base.ty->args[0]}; } // 8L: a key into a dict keyed by a union
		if (idx.k != kindOf(base.ty->args[0]) || (idx.big && !safeInt(ix->index))) unsup("dict key of this kind", ix->line, ix->col);
		if (effectful(ix->base) && effectful(ix->index)) unsup("dict index with effects on both sides", ix->line, ix->col);
		Sink ksk{"ys::S_TYPED", "", ix->line, ix->col};
		if (objKey(base.ty->args[0])) { if (dictCell(vt) || bigT(vt)) unsup("dict keyed by objects with this value type", ix->line, ix->col); return Em{"ys::dat(" + base.c + ", " + cppKey(base.ty->args[0]) + "(" + conv(idx, idx.k, ksk, ix->line, ix->col, base.ty->args[0]) + "), " + where + ")", kindOf(vt), false, vt}; }
		if (dictCell(vt)) return Em{"(*ys::dat(" + base.c + ", " + conv(idx, idx.k, ksk, ix->line, ix->col, base.ty->args[0]) + ", " + where + "))", kindOf(vt), false, vt};
		if (bigT(vt)) return Em{"ys::num_I(ys::dat(" + base.c + ", " + conv(idx, idx.k, ksk, ix->line, ix->col, base.ty->args[0]) + ", " + where + "))", K::I, true, vt};
		return Em{"ys::dat(" + base.c + ", " + conv(idx, idx.k, ksk, ix->line, ix->col, base.ty->args[0]) + ", " + where + ")", kindOf(vt), false, vt};
	}
	if (idx.k == K::B) unsup("bool index", ix->line, ix->col);
	if (idx.k != K::I) unsup("index of this type", ix->line, ix->col);
	std::string iv = idx.c;
	if (base.k == K::G) {
		TypeP et = base.ty->args[0];
		if (bigT(et)) return Em{"ys::num_I(ys::cp(ys::at(" + base.c + ", " + iv + ", " + where + ")))", K::I, true, et};
		if (kindOf(et) == K::T || kindOf(et) == K::NM || kindOf(et) == K::U) return Em{"ys::cp(ys::at(" + base.c + ", " + iv + ", " + where + "))", kindOf(et), false, et}; // an immutable element is read as a value: the cell may go before the value is used
		return Em{"ys::dr(" + atR(base.c, iv, where, ix, idx.big) + ")", kindOf(et), false, et};
	}
	if (base.k == K::LO) return Em{"ys::at(" + base.c + ", " + iv + ", " + where + ")", K::O, false, base.ty->args[0]};
	if (base.k == K::LX) { if (idx.big) unsup("list index that can be a BigInt", ix->line, ix->col); return Em{"((" + cppT(base.ty->args[0]) + ")(ys::at(" + base.c + ", " + iv + ", " + where + ")))", K::FX, false, base.ty->args[0]}; }
	if (base.k == K::S) return Em{"ys::str_at(" + base.c + ", " + asI(idx) + ", " + where + ")", K::S};
	if (!isList(base.k)) unsup("indexing this type", ix->line, ix->col);
	std::string v = atR(base.c, iv, where, ix, idx.big);
	K ek = elemOf(base.k);
	Em r{ek == K::B ? "(bool)" + v : v, ek};
	return r;
}

Em Emitter::binExpr(BinExpr *b) {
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
			return Em{"ys::bit_not(" + asIntLike(v) + ")", K::I, true};
		}
		unsup("unary operator", b->line, b->col);
	}
		if (b->op == TokenType::COLON) unsup("named argument outside a call", b->line, b->col);
		if ((b->op == TokenType::STRICT_EQ || b->op == TokenType::STRICT_NEQ) && (b->left->type == ExprType::CALL || b->right->type == ExprType::CALL)) {
			StrictTest st;
			if (strictTestParse(b, st) && st.src->sty && (tagKind(kindOf(st.src->sty)) || st.src->sty->k == TK::Json)) return tagTest(st, b->line, b->col);
		}
		if (b->op == TokenType::STRICT_EQ || b->op == TokenType::STRICT_NEQ) { // `v === None` on json
			StrictTest st;
			if (strictTestParse(b, st) && st.src && st.src->sty && st.src->sty->k == TK::Json) return tagTest(st, b->line, b->col);
		}
		if (b->op == TokenType::IS || b->op == TokenType::IS_NOT) {
			bool neg = b->op == TokenType::IS_NOT;
			Expr *r = b->right;
			{ StrictTest st; if (strictTestParse(b, st) && st.src->sty && (tagKind(kindOf(st.src->sty)) || st.src->sty->k == TK::Json)) return tagTest(st, b->line, b->col); }
			if (r->type == ExprType::VAR && gUserClasses.count(static_cast<VarExpr *>(r)->name) && b->left->sty && isClassUnion(b->left->sty)) {
				std::string cn = static_cast<VarExpr *>(r)->name;
				bool exact = false, related = false;
				for (auto *m : b->left->sty->args) if (m->k == TK::Class) { if (m->name == cn) exact = true; else if (classRelated(m->name, cn)) related = true; }
				if (related) unsup("`is` against a class related to a member of the union", b->line, b->col);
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
			if (L.k != K::O) unsup("`is` on this type", b->line, b->col);
			if (r->type == ExprType::VAR && static_cast<VarExpr *>(r)->name == "None" && r->sty && r->sty->k == TK::None)
				return Em{"((" + L.c + ")" + (neg ? " != " : " == ") + "nullptr)", K::B};
			if (r->type == ExprType::VAR && gUserClasses.count(static_cast<VarExpr *>(r)->name) && r->sty && r->sty->k == TK::ClassObj)
				return Em{std::string(neg ? "(!" : "(") + "ys::is_a<C_" + static_cast<VarExpr *>(r)->name + ">(" + L.c + "))", K::B};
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
		unsup("unary minus on this type", b->line, b->col);
	}
	if (b->op == TokenType::AND || b->op == TokenType::OR) {
		K rk = kindOf(b->sty);
		if (rk != K::B) {
			// `x and y` is y when x is truthy, else x; `x or y` the other way round (probed): the result is one of the operands, not a bool
			auto scalar = [](K k) { return k == K::I || k == K::F || k == K::B || k == K::S || k == K::O; };
			Em l = ex(b->left), r = ex(b->right);
			if (rk == K::U) {
				if (l.big || r.big || !(scalar(l.k) || l.k == K::U || isList(l.k)) || !(scalar(r.k) || r.k == K::U || isList(r.k)) || ((l.k == K::O || r.k == K::O) && !isClassUnion(b->sty))) unsup("`and`/`or` that yields an operand of this type", b->line, b->col);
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
			if (rk == K::SE && b->bar && l.k == K::SE && r.k == K::SE && l.ty && r.ty && cppT(l.ty) == cppT(r.ty) && cppT(l.ty) == cppT(b->sty)) // `|` / `&` on two sets: union / intersection (both sides are evaluated, as in the VM)
				return binary(b->op == TokenType::OR ? TokenType::BITWISE_OR : TokenType::BITWISE_AND, l, r, effectful(b->left), effectful(b->right), b->right, b->left, b->line, b->col, b->left->sty, b->right->sty);
			if (rk == K::SE && l.k == K::SE && r.k == K::SE && l.ty && r.ty && cppT(l.ty) == cppT(r.ty) && cppT(l.ty) == cppT(b->sty)) { // the words `and` / `or` on sets: one of the operands (a copy), probed
				std::string t = tmp();
				Em lt{t, K::SE, false, l.ty};
				bool isAnd = b->op == TokenType::AND;
				return Em{"\001 " + cppT(l.ty) + " " + t + " = " + l.c + "; " + truthy(lt) + " ? " + (isAnd ? r.c : t) + " : " + (isAnd ? t : r.c) + "; })", K::SE, false, b->sty};
			}
			bool nm = rk == K::NM && (l.k == K::I || l.k == K::F) && (r.k == K::I || r.k == K::F);
			if (l.big || r.big || !scalar(l.k) || !scalar(r.k) || !(nm || (l.k == rk && r.k == rk))) unsup("`and`/`or` that yields an operand of this type", b->line, b->col);
			auto wrap = [&](const Em &e) { return nm ? (e.k == K::F ? "ys::Num(" + e.c + ")" : "ys::Num((long long)(" + e.c + "))") : e.c; };
			std::string t = tmp();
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
		bool arith = bop == TokenType::PLUS || bop == TokenType::MINUS || bop == TokenType::STAR;
		bool divs = bop == TokenType::MOD || bop == TokenType::FLOOR_DIV;
		bool calls = false;
		visit(b, [&](Expr *y) { if (y->type == ExprType::CALL || y->type == ExprType::METHOD_CALL) calls = true; });
		if (!calls && !(effectful(b->left) && effectful(b->right)) && ((arith && rf.safe.count(key)) || (divs && rf.nonneg.count(key))))
			return Em{"(" + L.c + (bop == TokenType::PLUS ? " + " : bop == TokenType::MINUS ? " - " : bop == TokenType::STAR ? " * " : bop == TokenType::MOD ? " % " : " / ") + R.c + ")", K::I};
	}
	Em res = binary(bop, L, R, effectful(b->left), effectful(b->right), b->right, b->left, b->line, b->col, b->left->sty, b->right->sty);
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
		if (sameT) return Em{two([&](std::string a, std::string b) { return "(" + a + (op == TokenType::LT ? " < " : op == TokenType::LTE ? " <= " : op == TokenType::GT ? " > " : " >= ") + b + ")"; }), K::B};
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
	if (v.big) return Em{"ys::fx::from_v<" + T + ">(ys::call_func(\"" + fwName(k) + "\", {ys::V::of(" + v.c + ")}, " + where + "))", K::FX, false, rt}; // a bigint: converted by the VM
	if (v.k == K::FX) {
		if (cppT(v.ty) == T) return Em{v.c, K::FX, false, rt};
		return Em{"ys::fx::ctor<" + T + ", " + cppT(v.ty) + ">(" + v.c + ", " + where + ")", K::FX, false, rt};
	}
	if (v.k == K::RG && (isFxUnion(c->args[0]->sty) || isWideUnion(c->args[0]->sty))) return Em{"ys::fx::from_v<" + T + ">(ys::call_func(\"" + fwName(k) + "\", {" + v.c + "}, " + where + "))", K::FX, false, rt}; // a union value: converted by the VM
	if (v.k == K::I) return Em{"ys::fx::ctor<" + T + ", long long>(" + v.c + ", " + where + ")", K::FX, false, rt};
	if (v.k == K::B) return Em{"ys::fx::ctor<" + T + ", long long>((long long)(" + v.c + "), " + where + ")", K::FX, false, rt};
	if (v.k == K::F) return Em{"ys::fx::ctor<" + T + ", double>(" + v.c + ", " + where + ")", K::FX, false, rt};
	if (v.k == K::S) return Em{"ys::fx::from_v<" + T + ">(ys::call_func(\"" + fwName(k) + "\", {ys::V::of(" + v.c + ")}, " + where + "))", K::FX, false, rt}; // parsed by the VM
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

// D149: a list / set literal of plain constants (numbers, strings, bools, negative numbers): a temporary nobody can observe or change
static bool plainConstLit(Expr *e) {
	if (e->type != ExprType::LIST && e->type != ExprType::SET) return false;
	const std::vector<Expr *> &els = e->type == ExprType::LIST ? static_cast<ListExpr *>(e)->elements : static_cast<SetExpr *>(e)->elements;
	for (Expr *x : els) {
		if (x->type == ExprType::BINARY && static_cast<BinExpr *>(x)->unary && static_cast<BinExpr *>(x)->op == TokenType::MINUS && static_cast<BinExpr *>(x)->right) x = static_cast<BinExpr *>(x)->right;
		if (!((x->type == ExprType::NUMBER && !static_cast<NumberExpr *>(x)->fw) || x->type == ExprType::STRING || x->type == ExprType::BOOL)) return false;
	}
	return true;
}
static std::string hoistStatic(const std::string &c) { return "([]() -> const auto & { static const auto c_ = " + c + "; return c_; }())"; }

Em Emitter::binary(TokenType op, Em L, Em R, bool lEff, bool rEff, Expr *rexpr, Expr *lexpr, int line, int col, TypeP lt, TypeP rt) {
	std::string where = std::to_string(line) + ", " + std::to_string(col);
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
			std::string a = tmp(), b2 = tmp();
			return Em{"\001 ys::V " + a + " = " + vOf(L, line, col) + "; ys::V " + b2 + " = " + vOf(R, line, col) + "; " + (op == TokenType::IS_NOT_IN ? "!" : "") + "ys::bytes_has(" + a + ", " + b2 + "); })", K::B};
		}
		if (!((both && (op == TokenType::PLUS || eq || ord)) || rep)) unsup("operator on bytes", line, col);
		std::string a = tmp(), b2 = tmp();
		std::string head = "\001 ys::V " + a + " = " + vOf(L, line, col) + "; ys::V " + b2 + " = " + vOf(R, line, col) + "; ";
		if (eq) return Em{head + (op == TokenType::STRICT_EQ ? "" : "!") + "ys::vm_streq(" + a + ", " + b2 + "); })", K::B};
		if (ord) return Em{head + "ys::vm_ord(" + std::to_string(op == TokenType::LT ? 0 : op == TokenType::LTE ? 1 : op == TokenType::GT ? 2 : 3) + ", " + a + ", " + b2 + "); })", K::B};
		return Em{head + "ys::binop((int)" + std::to_string((int)op) + ", " + a + ", " + b2 + ", " + where + "); })", K::RG, false, op == TokenType::STAR ? (lt && lt->k == TK::Bytes ? lt : rt) : lt};
	}
	if (L.k == K::FX || R.k == K::FX) return fxBinary(op, L, R, lEff, rEff, rexpr, lexpr, line, col);
	bool setOp = L.k == K::SE && R.k == K::SE && cppT(L.ty) == cppT(R.ty) && (op == TokenType::PLUS || op == TokenType::MINUS || op == TokenType::BITWISE_OR || op == TokenType::BITWISE_AND || op == TokenType::BITWISE_XOR || op == TokenType::LT || op == TokenType::LTE || op == TokenType::GT || op == TokenType::GTE || op == TokenType::STRICT_EQ || op == TokenType::STRICT_NEQ);
	if (L.k == K::D && R.k == K::D && (op == TokenType::STRICT_EQ || op == TokenType::STRICT_NEQ) && L.ty && R.ty && cppT(L.ty) == cppT(R.ty)) { // `===` of two dicts of scalars: the VM's own comparison of the two tables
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
		bool lLate = lexpr && lexpr->type == ExprType::VAR && (L.k == K::S || isList(L.k)), rLate = rexpr && rexpr->type == ExprType::VAR && (R.k == K::S || isList(R.k));
		std::string a = lLate ? lc : tmp(), b2 = rLate ? rc : tmp();
		return "\001 " + (lLate ? std::string() : lty + " " + a + " = " + lc + "; ") + (rLate ? std::string() : rty + " " + b2 + " = " + rc + "; ") + mk(a, b2) + "; })";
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
	if ((L.k == K::U && isClassUnion(L.ty)) || (R.k == K::U && isClassUnion(R.ty))) {
		if (!(op == TokenType::STRICT_EQ || op == TokenType::STRICT_NEQ) || L.big || R.big) unsup("operator on a union of objects", line, col);
		// LT8K: `===`: the same alternative and the same object (an object is its identity), or the same scalar
		auto okSide = [&](const Em &v, const Em &other) {
			if (v.k == K::U) return true;
			if (v.k == K::I || v.k == K::F || v.k == K::B || v.k == K::S || v.k == K::NL) return true;
			if (v.k == K::O && v.ty && other.k == K::U && other.ty) { for (auto *m : other.ty->args) if (m->k == TK::Class && classOfType(v.ty) && m->name == classOfType(v.ty)->name && v.ty->k == TK::Class) return true; }
			return false;
		};
		if (!okSide(L, R) || !okSide(R, L)) unsup("`===` between a union of objects and this type", line, col);
		auto cUo = [&](const Em &v) { return v.k == K::NL ? std::string("std::monostate{}") : v.k == K::I ? "(long long)(" + v.c + ")" : v.k == K::F ? "(double)(" + v.c + ")" : v.k == K::B ? "(bool)(" + v.c + ")" : v.c; };
		auto tyUo = [&](const Em &v) { return v.k == K::NL ? std::string("std::monostate") : tyOf(v); };
		bool neg = op == TokenType::STRICT_NEQ;
		return Em{seq(cUo(L), tyUo(L), cUo(R), tyUo(R), [&](std::string x, std::string y) { return std::string(neg ? "(!" : "(") + "ys::ueq(" + x + ", " + y + "))"; }), K::B};
	}
	if (L.k == K::U || R.k == K::U) { // a union of scalars: the VM's own comparison (arithmetic can leave 64 bits, whose store wording per place was not probed: refused)
		switch (op) {
		case TokenType::EQ: case TokenType::NEQ: case TokenType::STRICT_EQ: case TokenType::STRICT_NEQ:
		case TokenType::LT: case TokenType::LTE: case TokenType::GT: case TokenType::GTE: break;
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
			std::string r = seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string b) { return std::string(R.k == K::D ? "ys::dhas_key(" : "ys::shas(") + a + ", " + b + ")"; });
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
	switch (op) {
	case TokenType::PLUS:
		if (L.k == K::S || R.k == K::S) {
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
			if ((isList(L.k) || L.k == K::G || L.k == K::LO) && L.k == R.k) return Em{"ys::list_cat(" + L.c + ", " + R.c + ")", L.k, false, L.ty};
			if (L.k == K::LX && R.k == K::LX && L.ty && R.ty && cppT(L.ty) == cppT(R.ty)) return Em{"ys::list_cat(" + L.c + ", " + R.c + ")", K::LX, false, L.ty};
		[[fallthrough]];
	case TokenType::MINUS:
	case TokenType::STAR:
		if (op == TokenType::STAR) {
			if (L.k == K::S && rint) return Em{"ys::str_mul(" + L.c + ", " + asIntLike(R) + ")", K::S};
				if ((isList(L.k) || L.k == K::LO) && rint) return Em{"ys::list_mul(" + L.c + ", " + asIntLike(R) + ")", L.k, false, L.ty};
				if (L.k == K::G && rint) return Em{"ys::list_rep_c(" + L.c + ", " + asIntLike(R) + ")", L.k, false, L.ty};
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
		if (!lnum || !rnum) unsup("division of these types", line, col);
		return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) {
			Em la{a, L.k, L.big}, ra{c, R.k, R.big};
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
		if (L.k == K::S && R.k == K::S) return Em{seq(L.c, "std::string", R.c, "std::string", [&](std::string a, std::string c) { return "(ys::str_cmp(" + a + ", " + c + ")" + s + "0)"; }), K::B};
		if (L.k == R.k && (L.k == K::LI || L.k == K::LF || L.k == K::LB)) // lessSeq of the VM: element by element, then the length
			return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) {
				return op == TokenType::LT ? "ys::lseq(" + a + ", " + c + ")" : op == TokenType::GT ? "ys::lseq(" + c + ", " + a + ")" : op == TokenType::LTE ? "(!ys::lseq(" + c + ", " + a + "))" : "(!ys::lseq(" + a + ", " + c + "))";
			}), K::B};
		if (!lnum || !rnum) unsup("comparison of these types", line, col);
		return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) {
			Em la{a, L.k, L.big}, ra{c, R.k, R.big};
			if (L.k == K::F && R.k == K::F) return "(" + a + s + c + ")";
			if (L.k == K::F) { return "ys::cmp_fi(" + std::to_string(ci) + ", " + a + ", " + asIntLike(ra) + ")"; }
			if (R.k == K::F) { return "ys::cmp_if(" + std::to_string(ci) + ", " + asIntLike(la) + ", " + c + ")"; }
			if (!L.big && !R.big) return "((long long)(" + a + ")" + s + "(long long)(" + c + "))";
			if ((ftOk(L) || ftOk(R)) && ftOf(L) && ftOf(R)) // native operands: compare in 64 bits unless an overflow happened
				return ftUse({&L, &R}, [&](const std::vector<std::string> &v) { return "(" + v[0] + s + v[1] + ")"; }, [&](const std::vector<std::string> &g) { return std::string(fn) + "(" + g[0] + ", " + g[1] + ")"; });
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
					const Em &o = L.k == K::P ? L : R;
					return Em{"\001 " + dropOf(L) + "; " + dropOf(R) + "; " + (neq ? "(" : "(!") + "(" + (L.k == K::P ? L.c : R.c) + ").has_value()); })", K::B};
				}
				if (kd(L) != kd(R) || L.big || R.big || !(kd(L) == K::I || kd(L) == K::F || kd(L) == K::B || kd(L) == K::S)) unsup("=== of an optional against this operand", line, col);
				return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) { return "(" + a + (neq ? " != " : " == ") + c + ")"; }), K::B};
			}
			if (L.k == K::LX && R.k == K::LX && L.ty && R.ty && cppT(L.ty) == cppT(R.ty)) {
				if (fwIsFloat(fxK(L.ty->args[0]))) unsup("=== of lists of floats of a fixed-width kind (NaN elements)", line, col);
				return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) { return "(" + a + (neq ? " != " : " == ") + c + ")"; }), K::B};
			}
			if (L.k == K::LO && R.k == K::LO)
				return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) { return std::string(neq ? "(!ys::feq(" : "(ys::feq(") + a + ", " + c + "))"; }), K::B};
			if (L.k != R.k) // different static types are never identical (`5 === 5.0` is false)
			return Em{"\001 " + dropOf(L) + "; " + dropOf(R) + "; " + (neq ? "true" : "false") + "; })", K::B};
		if (L.k == K::S && R.k == K::S) { // `s[i] === "a"`: a bounds check and a byte compare (A13)
			auto chCmp = [&](const Em &x, const Em &lit, std::string &res) {
				std::string q; size_t n;
				static const char at[] = "ys::str_at(";
				if (x.c.compare(0, sizeof at - 1, at) != 0 || !asStrLit(lit.c, q, n) || n != 1) return false;
				std::string ch = q.substr(1, q.size() - 2);
				if (ch == "'") ch = "\\'";
				res = std::string(neq ? "(" : "(") + "ys::str_ch(" + x.c.substr(sizeof at - 1) + (neq ? " != '" : " == '") + ch + "')";
				return true;
			};
			std::string res;
			if (chCmp(L, R, res) || chCmp(R, L, res)) return Em{res, K::B};
		}
		return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) {
			if (L.k == K::I && (L.big || R.big)) {
				Em la{a, L.k, L.big}, ra{c, R.k, R.big};
				if (R.k == K::I && (ftOk(L) || ftOk(R)) && ftOf(L) && ftOf(R))
					return ftUse({&L, &R}, [&](const std::vector<std::string> &v) { return "(" + v[0] + (neq ? " != " : " == ") + v[1] + ")"; }, [&](const std::vector<std::string> &g) { return std::string(neq ? "ys::ine(" : "ys::ieq(") + g[0] + ", " + g[1] + ")"; });
				return std::string(neq ? "ys::ine(" : "ys::ieq(") + asI(la) + ", " + asI(ra) + ")";
			}
			if (L.k == K::FN && R.k == K::FN && L.ty && R.ty && cppT(L.ty) == cppT(R.ty)) return std::string(neq ? "(!ys::feq(" : "(ys::feq(") + a + ", " + c + "))"; // the identity of the function object
			if (L.k == K::G) return std::string(neq ? "(!ys::deq(" : "(ys::deq(") + a + ", " + c + "))";
			if (L.k == K::S || L.k == K::I || L.k == K::F || L.k == K::B || isList(L.k)) return "(" + a + (neq ? " != " : " == ") + c + ")";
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
			if (L.big || L.k != kindOf(R.ty->args[0])) unsup("`is in` a dict or set with this key", line, col);
			fn = R.k == K::D ? "ys::dhas_key" : "ys::shas";
			if (objKey(R.ty->args[0])) { if (!L.ty || cppT(L.ty) != cppT(R.ty->args[0])) unsup("`is in` a set of objects with an object of another class", line, col); okeyIn = cppKey(R.ty->args[0]); }
		} else if (R.k == K::RG && ((L.k == K::I && !L.big) || L.k == K::F)) { // S21: the VM's own test on the RangeObject
			std::string r = seq(L.c, tyOf(L), R.c, "ys::V", [&](std::string a, std::string b) { return "ys::in_range(" + vOf(Em{a, L.k, false}, line, col) + ", " + b + ")"; });
			return Em{(neg ? "(!" : "(") + r + ")", K::B};
		} else if (R.k == K::S && L.k == K::S) fn = "ys::str_has";
		else if (R.k == K::LI && L.k == K::I && !L.big) fn = "ys::list_has<long long>";
		else if (R.k == K::LI && L.k == K::I) fn = "ys::list_has_big";
		else if (R.k == K::LF && L.k == K::F) fn = "ys::list_has<double>";
		else if (R.k == K::G && L.k == kindOf(R.ty->args[0]) && (L.k == K::S || L.k == K::LI || L.k == K::LF || L.k == K::LB || L.k == K::G)) fn = "ys::dhas";
		else if ((L.k == K::I || L.k == K::F || L.k == K::B || L.k == K::S) && (R.k == K::LI || R.k == K::LF || R.k == K::LB || (R.k == K::G && R.ty && !R.ty->args.empty() && kindOf(R.ty->args[0]) == K::S)) &&
			(R.k == K::LI ? K::I : R.k == K::LF ? K::F : R.k == K::LB ? K::B : K::S) != L.k) {
			// LT2: an int in a list of floats (and every other pair of different kinds) is never found: the VM tests the kind as well as the value
			return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) { return "((void)(" + a + "), (void)(" + c + "), " + (neg ? "true" : "false") + ")"; }), K::B};
		}
		else if (R.k == K::LO && L.k == K::O && L.ty && R.ty && cppT(L.ty) == cppT(R.ty->args[0])) fn = "ys::list_has_o"; // 8H
		else if (L.k == K::O && (R.k == K::LI || R.k == K::LF || R.k == K::LB || R.k == K::S)) // LT7: an object (its __missing__ is a plain name) is never in a list of numbers or a string (probed)
			return Em{seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string c) { return "((void)(" + a + "), (void)(" + c + "), " + (neg ? "true" : "false") + ")"; }), K::B};
		else unsup("`is in` on these types", line, col);
		// D149: a list / set literal of plain constants is a temporary nobody can observe: built once into a function-local static (no heap allocation per test)
		if (rexpr && (rexpr->type == ExprType::LIST || rexpr->type == ExprType::SET) && R.k != K::D && R.k != K::S && !R.c.empty() && R.c[0] != '\001' && !getenv("YS_NO_PROOFS")) {
			bool plain = plainConstLit(rexpr);
			if (plain) R.c = hoistStatic(R.c);
		} else if (rexpr && rexpr->type == ExprType::VAR && R.k != K::D && R.k != K::S && !getenv("YS_NO_PROOFS")) { // D154: a `let const` local bound to plain constants: const forbids rebinding and writes, so the same static
			VarInfo *cv = find(static_cast<VarExpr *>(rexpr)->name);
			if (cv && !cv->constLit.empty() && cv->k == R.k && cv->cpp == R.c) R.c = hoistStatic(cv->constLit);
		}
		std::string r = seq(L.c, tyOf(L), R.c, tyOf(R), [&](std::string a, std::string b) { return fn + "(" + (okeyIn.empty() ? a : okeyIn + "(" + a + ")") + ", " + b + ")"; });
		return Em{(neg ? "(!" : "(") + r + ")", K::B};
	}
	default: unsup("operator", line, col);
	}
}

}  // namespace

// ------------------------------------------------------------------------------------------------ the rest of the emitter
namespace {

bool reassigns(const std::vector<Stmt *> &body, const std::string &name, const std::set<Stmt *> *skip = nullptr) {
	bool r = false;
	auto root = [&](Expr *e) { return e && e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == name; };
	Emitter::visitStmts(body, [&](Stmt *s) {
		if (s->type == StmtType::ASSIGN && root(static_cast<AssignStmt *>(s)->target) && !(skip && skip->count(s))) r = true;
		if (s->type == StmtType::MULTI_ASSIGN)
			for (auto *t : static_cast<MultiAssignStmt *>(s)->targets) if (root(t)) r = true;
	}, [&](Expr *x) {
		if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF && root(static_cast<OwnershipExpr *>(x)->expr)) r = true;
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
	static const std::set<std::string> pure = {"length", "println", "print", "string", "int", "float", "abs", "min", "max"};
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

}  // namespace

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
					if (!tlLetOk || vi->dyn || vi->eref || !tlUsesOk(tlLetName, n, cur->f->body)) unsup("a list variable put in a tuple that the function also changes (the VM shares the list)", x->line, x->col);
					tlPend.push_back({i, e.c});
				}
				auto it = shared.find(n);
				if (it == shared.end()) { std::string tv = tmp(); pre += "ys::V " + tv + " = ys::V::of(" + e.c + "); "; it = shared.emplace(n, tv).first; }
				v = it->second;
			} else if (x->type == ExprType::LIST || (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::DEEP)) v = "ys::V::of(" + e.c + ")";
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
		if (x->type == ExprType::CALL) { auto *c = static_cast<CallExpr *>(x); if (c->name == "println" || c->name == "print") for (Expr *a : c->args) if (isT(a)) allowed.insert(a); }
		else if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::DEEP && isT(static_cast<OwnershipExpr *>(x)->expr)) allowed.insert(static_cast<OwnershipExpr *>(x)->expr);
		else if (x->type == ExprType::BINARY && !static_cast<BinExpr *>(x)->unary) { auto *b = static_cast<BinExpr *>(x); if (isT(b->left)) allowed.insert(b->left); if (isT(b->right)) allowed.insert(b->right); }
		else if (x->type == ExprType::INDEX && isT(static_cast<IndexExpr *>(x)->base)) allowed.insert(static_cast<IndexExpr *>(x)->base);
		else if (x->type == ExprType::LAMBDA) ok = false;
		if (isT(x)) total++;
	});
	return ok && total == allowed.size();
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
	const TokenType op = b->op;
	if (!vecPure(b->left) || !vecPure(b->right)) unsup("operator on a vector with a call in an operand", b->line, b->col);
	Em L = ex(b->left), R = ex(b->right);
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
void Emitter::vecAssign(AssignStmt *a, std::string &out, int d) {
	std::string I = ind(d);
	Expr *tg = a->target;
	const std::string where = std::to_string(a->line) + ", " + std::to_string(a->col);
	if (a->op != TokenType::ASSIGN || !a->value) unsup("compound assignment on a vector or one of its elements", a->line, a->col);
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
		if (isMixed(a->value)) unsup("a vector with unchecked element kinds assigned to a variable", a->line, a->col);
		Em val = ex(a->value);
		Sink sk{"ys::S_TYPED", static_cast<VarExpr *>(tg)->name, a->line, a->col};
		out += I + vv->cpp + " = " + conv(val, K::VC, sk, a->line, a->col, vv->ty ? vv->ty : tg->sty) + ";\n";
		return;
	}
	auto *ti = static_cast<IndexExpr *>(tg);
	if (ti->base->type != ExprType::VAR || ti->index->type == ExprType::SLICE || ti->index->type == ExprType::RANGE) unsup("assignment into a vector that is not a variable, or a slice", a->line, a->col);
	VarInfo *bv = find(static_cast<VarExpr *>(ti->base)->name);
	if (!bv || bv->k != K::VC || bv->isAlias) unsup("assignment into this vector", a->line, a->col);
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
	const bool ref = f->isRef.size() && f->isRef[0];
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

void Emitter::forEach(ForEachStmt *f, std::string &out, int d) {
	{ // a loop body that only reads and prints cannot change the element strings a temporary list shares with its source
		bool calls = false;
		visitStmts(f->body, [&](Stmt *st) { if (st->type == StmtType::ASSIGN || st->type == StmtType::DELETE || st->type == StmtType::MULTI_ASSIGN) calls = true; }, [&](Expr *x) {
			if (x->type == ExprType::CALL) { auto *c = static_cast<CallExpr *>(x); if (c->callee || !(c->name == "println" || c->name == "print" || c->name == "length" || c->name == "string" || c->name == "abs")) calls = true; }
			else if (x->type == ExprType::METHOD_CALL || x->type == ExprType::OWNERSHIP || x->type == ExprType::INC_DEC) calls = true;
		});
		if (!calls) for (Expr *fc : f->collections) forColls.insert(fc);
	}
	std::string I = ind(d);
	if (f->collections.size() == 1 && f->loopVars.size() == 1 && f->collections[0]->sty && f->collections[0]->sty->k == TK::Class && f->collections[0]->sty->name == "channel") { // `for v in ch`: until the channel is closed and empty
		TypeP ct = f->collections[0]->sty;
		if (!kNativeTasks) unsup("concurrency is VM-only on this platform: native tasks need Linux x86-64", f->line, f->col);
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
	if (f->collections.size() == 1 && f->loopVars.size() == 1 && f->collections[0]->sty && f->collections[0]->sty->k == TK::Vector) { vecLoop(f, out, d); return; }
	// `for @v in xs`: matched only for ONE local list of int / float / bool that the body never mentions (so it cannot change size or be reassigned), the variable
	// being the element itself; every other reference loop is refused (also `for k, @v in d`: S15 n01)
	bool refLoop = false;
	for (bool b : f->isRef) if (b) refLoop = true;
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
		bool cellsOk = rk == K::LO || (rk == K::G && rc->sty->args.size() == 1 && !bigT(rc->sty->args[0]) && (kindOf(rc->sty->args[0]) == K::LI || kindOf(rc->sty->args[0]) == K::LF || kindOf(rc->sty->args[0]) == K::LB || kindOf(rc->sty->args[0]) == K::S));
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
				if (cv->gcnt.empty() && !constNames.count(static_cast<VarExpr *>(rc)->name) && cur && cur->f && rebindOnlyBody(f->body, static_cast<VarExpr *>(rc)->name, rebindStmts) && !reassigns(cur->f->body, static_cast<VarExpr *>(rc)->name, &rebindStmts)) rebindLoop = true;
				else if (cur && cur->f && growSafeBody(f->body, static_cast<VarExpr *>(rc)->name, f->loopVars[0], cur->f->body)) growLoop = true;
				else if (!cv->gcnt.empty() && erefLoopOk(f)) ergLoop = true;
				else unsup("reference loop over a list that the body changes in a way the generation counter cannot follow", f->line, f->col);
			}
			if (!rebindLoop && (!cur || !cur->f || reassigns(cur->f->body, static_cast<VarExpr *>(rc)->name))) unsup("reference loop over a list that is reassigned or passed by reference in the function", f->line, f->col);
			if (cv->isAlias && !rowOk) unsup("reference loop over a global or shared list", f->line, f->col);
		}
	}
	if (f->collections.size() == 1 && f->loopVars.size() == 1 && f->collections[0]->sty && kindOf(f->collections[0]->sty) == K::SE) { // over a snapshot of the elements, in the set's order
		if (f->isRef.size() && f->isRef[0]) unsup("for with a reference variable", f->line, f->col);
		Em c = ex(f->collections[0]);
		TypeP want = c.ty->args[0];
		if (f->varStys.size() != 1 || cppT(f->varStys[0]) != cppT(want)) unsup("set loop variable type", f->line, f->col);
		if (objKey(want) && f->isConst.size() && f->isConst[0]) unsup("const loop variable over a set of objects", f->line, f->col);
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
		if (cellVals && f->loopVars.size() == 2 && !(f->isRef.size() > 1 && f->isRef[1]) && f->collections[0]->type != ExprType::VAR) unsup("loop over the lists of a computed dict (the VM shares them)", f->line, f->col);
		// S20: `for k, @v in d` over a local dict of scalars that the body never mentions: v is the entry itself (a C++ reference), the loop runs over a snapshot of the keys
		bool dictRef = false;
		struct { Stmt *st = nullptr; int line = 0, col = 0; } goneGuard;
		std::vector<Stmt *> delStmtsOut;
		if (f->isRef.size() && (f->isRef[0] || (f->isRef.size() > 1 && f->isRef[1]))) {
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
			out += I + "        " + cppT(want) + " " + vi.cpp + " = ys::unkey(" + kv + (f->loopVars.size() == 1 || i == 0 ? ".first" : ".second") + ");\n";
		}
		loops.push_back({dii + " += "});
		bodyOf(f, out, d + 2);
		loops.pop_back();
		pop();
		out += I + "    }\n" + I + "}\n";
		return;
	}
	if (f->collections.size() == 1 && f->loopVars.size() >= 2 && f->collections[0]->sty && kindOf(f->collections[0]->sty) == K::G && kindOf(f->collections[0]->sty->args[0]) == K::T) {
		// `for a, b in list_of_tuples`: the variables are copies of the elements of the tuple
		if (f->isRef.size() && f->isRef[0]) unsup("for with a reference variable", f->line, f->col);
		Expr *col = f->collections[0];
		Em c = ex(col);
		TypeP et = c.ty->args[0];
		if (et->args.size() != f->loopVars.size() || f->varStys.size() != f->loopVars.size()) unsup("unpacking loop shape", f->line, f->col);
		bool plainVar = col->type == ExprType::VAR;
		if (plainVar && reassigns(f->body, static_cast<VarExpr *>(col)->name)) unsup("loop over a list the body reassigns", f->line, f->col);
		std::string ii = tmp(), cc = tmp(), tt = tmp();
		out += I + "{\n";
		std::string ref = plainVar ? c.c : cc;
		if (!plainVar) out += I + "    " + cppK(c.k, c.ty) + " " + cc + " = " + c.c + ";\n";
		out += I + "    for (size_t " + ii + " = 0; " + ii + " < " + ref + ".size(); ++" + ii + ") {\n";
		out += I + "        " + cppT(et) + " " + tt + " = ys::dr(" + ref + "[" + ii + "]);\n";
		push();
		for (size_t i = 0; i < f->loopVars.size(); i++) {
			TypeP want = et->args[i];
			if (f->varStys[i] != want && cppT(f->varStys[i]) != cppT(want)) unsup("unpacking loop variable type", f->line, f->col);
			VarInfo &vi = declare(f->loopVars[i], kindOf(want), false, f->line, f->col, want);
			if (vi.boxed) unsup("loop variable that is put in a list", f->line, f->col);
			out += I + "        " + cppT(want) + " " + vi.cpp + " = std::get<" + std::to_string(i) + ">(" + tt + ");\n";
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
		bool tupRef = f->isRef.size() && f->isRef[0];
		if (tupRef) {
			K ek = f->varStys.empty() ? K::X : kindOf(f->varStys[0]);
			if (!(ek == K::I || ek == K::F || ek == K::B) || bigT(f->varStys[0]) || (f->varStys[0] && f->varStys[0]->k == TK::Union) || constNames.count(f->loopVars[0]) || !constRefUsesOk(f->loopVars[0], ek)) unsup("for with a reference variable", f->line, f->col);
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
		std::string ii = tmp();
		out += I + "{\n";
		std::vector<std::string> refs, elems;
		std::vector<K> ks;
		std::string cond;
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
				} else if (col->type == ExprType::CALL && static_cast<CallExpr *>(col)->res && static_cast<CallExpr *>(col)->res->kind == Resolved::Builtin && static_cast<CallExpr *>(col)->name == "range") {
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
					Sink sk{"ys::S_RANGE", "", f->line, f->col};
					std::string A = ra ? convE(ra, K::I, sk) : "0LL", B = convE(rb, K::I, sk), S = rs ? convE(rs, K::I, sk) : "1LL";
					std::string ia = tmp(), ib = tmp(), is = tmp(), cn = tmp();
					out += I + "    long long " + ia + " = " + A + ", " + ib + " = " + B + ", " + is + " = " + S + ";\n";
					out += I + "    ys::range_check(" + ia + ", " + ib + ", " + is + ", " + std::to_string(f->line) + ", " + std::to_string(f->col) + (col->type == ExprType::RANGE ? "" : ", true") + ");\n";
					out += I + "    const long long " + cn + " = ys::range_count(" + ia + ", " + ib + ", " + is + ", " + (incl ? "true" : "false") + ");\n";
					rngStart[i] = ia; rngStep[i] = is;
					refs.push_back(cn);
					ks.push_back(K::I);
					ets.push_back(nullptr);
					cond += (i ? " && " : "") + std::string("(long long)") + ii + " < " + cn;
					continue;
				}
			}

			Em c = ex(col);

			bool plainVar = col->type == ExprType::VAR;
			if (plainVar && reassigns(f->body, static_cast<VarExpr *>(col)->name)) unsup("loop over a list the body reassigns", f->line, f->col);
			if (c.k == K::O) {
				if (!travIter(col, f->line, f->col, I + "    ", out, c)) { // 8J: a __traverse__ that builds a fresh list: the loop runs over the list the call returns (evaluated once, here)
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
				plainVar = false;
			}
			if (c.k == K::S) {
				if (plainVar && mutatedNames(f->body).count(static_cast<VarExpr *>(col)->name) && !strPlainWrites(f->body, static_cast<VarExpr *>(col)->name)) unsup("loop over a string the body changes", f->line, f->col);
				plainVar = false;
			} else if (!(c.k == K::LI || c.k == K::LF || c.k == K::LB || c.k == K::LO || (c.k == K::G && !bigT(c.ty->args[0])))) unsup("for over several collections of this type", f->line, f->col);
			std::string ref = c.c;
			if (!plainVar) {
				ref = tmp();
				out += I + "    " + (c.k == K::S ? std::string("const std::string") : cppK(c.k, c.ty)) + " " + ref + " = " + c.c + ";\n";
			}
			refs.push_back(ref);
			ks.push_back(c.k);
			ets.push_back(c.k == K::G ? c.ty->args[0] : nullptr);
			cond += (i ? " && " : "") + ii + " < " + ref + ".size()";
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
			else if (ks[i] == K::LO) out += I + "        " + cppT(f->varStys[i]) + " " + vi.cpp + " = " + at + ";\n";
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
	} else if (col->type == ExprType::CALL && static_cast<CallExpr *>(col)->res && static_cast<CallExpr *>(col)->res->kind == Resolved::Builtin && static_cast<CallExpr *>(col)->name == "range") {
		auto *c = static_cast<CallExpr *>(col);
		for (auto *x : c->args) if (x->type == ExprType::BINARY && static_cast<BinExpr *>(x)->op == TokenType::COLON) unsup("named range argument", f->line, f->col);
		if (c->args.size() == 1) b = c->args[0];
		else if (c->args.size() == 2) { a = c->args[0]; b = c->args[1]; }
		else if (c->args.size() == 3) { a = c->args[0]; b = c->args[1]; st = c->args[2]; }
		else unsup("range arguments", f->line, f->col);
	}
	if (b && vk != K::F) {
		if (vk != K::I) unsup("range loop variable type", f->line, f->col);
		Sink sk{"ys::S_RANGE", "", f->line, f->col};
		std::string A = a ? convE(a, K::I, sk) : "0LL", B = convE(b, K::I, sk), S = st ? convE(st, K::I, sk) : "1LL";
		std::string ia = tmp(), ib = tmp(), is = tmp(), ii = tmp();
		out += I + "{\n";
		out += I + "    long long " + ia + " = " + A + ", " + ib + " = " + B + ", " + is + " = " + S + ";\n";
		out += I + "    ys::range_check(" + ia + ", " + ib + ", " + is + ", " + std::to_string(f->line) + ", " + std::to_string(f->col) + (col->type == ExprType::RANGE ? "" : ", true") + ");\n";
		for (const std::string &lst : appendsOf(f->body)) out += I + "    ys::reserve_for(" + lst + ", ys::range_count(" + ia + ", " + ib + ", " + is + ", " + (inclusive ? "true" : "false") + "));\n"; // B7
		std::string cmpPos = inclusive ? " <= " : " < ", cmpNeg = inclusive ? " >= " : " > ";
		std::string cond;
		auto *sn = st && st->type == ExprType::NUMBER ? static_cast<NumberExpr *>(st) : nullptr;
		if (!st || (sn && !sn->isFloat && sn->val > 0)) cond = ii + cmpPos + ib;
		else cond = "(" + is + " > 0 ? " + ii + cmpPos + ib + " : " + ii + cmpNeg + ib + ")";
		std::vector<const void *> versioned; // B8: lists indexed by the loop variable itself, proved against the bounds once
		bool shadowed = false; // `skip` moves the variable by hand; an inner binding of the same name is another variable
		visitStmts(f->body, [&](Stmt *b) {
			if (b->type == StmtType::SKIP) shadowed = true;
			if (b->type == StmtType::LET && static_cast<LetStmt *>(b)->name == name) shadowed = true;
			if (b->type == StmtType::MULTI_LET) for (auto &n : static_cast<MultiLetStmt *>(b)->names) if (n == name) shadowed = true;
			if (b->type == StmtType::FOR_EACH) for (auto &n : static_cast<ForEachStmt *>(b)->loopVars) if (n == name) shadowed = true;
			if (b->type == StmtType::TRY) for (auto &c : static_cast<TryStmt *>(b)->catches) if (c.binding == name) shadowed = true;
			if (b->type == StmtType::FUNC) shadowed = true;
		}, [&](Expr *x) { if (x->type == ExprType::LAMBDA || x->type == ExprType::COMPREHENSION) shadowed = true; });
		if (proofsOn && !st && !inclusive && !shadowed && !reassigns(f->body, name)) {
			std::map<std::string, std::string> flagOf;
			visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) {
				auto it = rf.cand.find(x);
				if (x->type != ExprType::INDEX || it == rf.cand.end() || it->second.second != name) return;
				const std::string &ln = it->second.first;
				if (!flagOf.count(ln)) {
					VarInfo *lv = find(ln);
					if (!lv || lv->boxed || lv->dyn || lv->viaRef || lv->refElem || lv->borrowed || lv->eref || lv->isAlias || lv->cpp.empty() || !(lv->k == K::LI || lv->k == K::LF || lv->k == K::LB)) { flagOf[ln] = ""; return; }
					std::string fl = tmp();
					out += I + "    const bool " + fl + " = " + ia + " >= 0 && " + ib + " <= (long long)" + lv->cpp + ".size();\n";
					flagOf[ln] = fl;
				}
				if (flagOf[ln].empty()) return;
				verFlags[x] = flagOf[ln];
				versioned.push_back(x);
			});
		}
		if (proofsOn) out += I + "    #pragma GCC unroll 4\n"; // 3b: measured -10..-27% instructions on counted loops with a small body, never a loss (docs/longtail.md)
		out += I + "    for (long long " + ii + " = " + ia + "; " + cond + "; " + ii + " += " + is + ") {\n";
		push();
		VarInfo &vi = declare(name, K::I, true, f->line, f->col);
		if (!reassigns(f->body, name)) {
			vi.bound = 9007199254740992.0;
			auto lit = [&](Expr *x, double dflt) { return !x ? dflt : (x->type == ExprType::NUMBER && !static_cast<NumberExpr *>(x)->isFloat) ? std::fabs(static_cast<NumberExpr *>(x)->val) : INFINITY; };
			double lb = lit(a, 0), hb = lit(b, 0);
			if (std::isfinite(lb) && std::isfinite(hb)) vi.bound = std::max(lb, hb); // a literal range: the variable stays between its bounds
		}
		out += I + "        long long " + vi.cpp + " = " + ii + ";\n";
		loops.push_back({ii + " += " + is + " * ", false, "", ii + ", " + ia + ", " + is});
		bodyOf(f, out, d + 2);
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
	if (libList(col->sty) && c.k == K::RG && !refLoop && f->loopVars.size() == 1 && f->varStys.size() == 1 && libClassType(f->varStys[0])) { // for over a list of library objects: the elements by position, as the VM reads them
		const std::string li = tmp(), lc = tmp();
		out += I + "{\n" + I + "    const ys::V " + lc + " = " + c.c + ";\n";
		out += I + "    for (size_t " + li + " = 0; " + li + " < ys::V::len(" + lc + "); ++" + li + ") {\n";
		push();
		VarInfo &vi = declare(f->loopVars[0], K::RG, false, f->line, f->col, f->varStys[0]);
		out += I + "        ys::V " + vi.cpp + " = ys::V::at(" + lc + ", " + li + ");\n";
		loops.push_back({li + " += "});
		bodyOf(f, out, d + 2);
		loops.pop_back();
		pop();
		out += I + "    }\n" + I + "}\n";
		return;
	}
	if (c.k == K::RG && c.ty && c.ty->k == TK::Tuple && c.ty->flex && !refLoop) c = fromV("ys::call_func(\"list\", {" + c.c + "}, " + loc(col) + ")", tList(c.ty->args[0]), f->line, f->col); // a tuple never changes: the loop runs over its list
	std::string ii = tmp(), cc = tmp();
	std::string cellKeep;
	bool livePlain = false; // the list is a field the loop reads in place (the VM iterates the list __traverse__ returned, which is that field's list)
	if (c.k == K::O) {
		// `for x in obj`: __traverse__ runs once; native only when its whole body is `return self.<field>` (a list field), with no effects and nobody overriding it
		const SType *ct = classOfType(col->sty);
		FuncStmt *tf = ct && classes.count(ct->name) ? findDunder(&classes[ct->name], "__traverse__") : nullptr;
		bool simpleTrav = tf && tf->params.empty() && tf->body.size() == 1 && tf->body[0]->type == StmtType::RETURN && !descDefines(&classes[ct->name], "__traverse__");
		if (simpleTrav) { Expr *r0 = static_cast<ReturnStmt *>(tf->body[0])->value; simpleTrav = r0 && r0->type == ExprType::GET && static_cast<GetExpr *>(r0)->object->type == ExprType::VAR && static_cast<VarExpr *>(static_cast<GetExpr *>(r0)->object)->name == "self"; }
		if (!simpleTrav && travIter(col, f->line, f->col, I, out, c)) goto travDone;
		if (!simpleTrav) { // a body that builds a fresh list: the loop runs over the list the call returns (a copy nobody else holds), as the VM runs over its fresh list
			if (!tf|| !fns.count(tf) || !tf->params.empty() || !freshListReturns(tf) || mayBeNull(col)) unsup("loop over an object whose __traverse__ is not `return self.field` or a body that returns a fresh list", f->line, f->col);
			FnInfo &tfi = fns[tf];
			K rk = kindOf(tf->retSty);
			if (!tf->retSty || !(isList(rk) || rk == K::G) || bigT(tf->retSty->args.empty() ? nullptr : tf->retSty->args[0]) || !col->sty) unsup("__traverse__ result of this type", f->line, f->col);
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
		c = Em{objv + "->f_" + fld, fk, false, rv->sty};
		livePlain = true;
		}
		travDone:;
	}
	if (col->type == ExprType::INDEX && static_cast<IndexExpr *>(col)->base->sty && kindOf(static_cast<IndexExpr *>(col)->base->sty) == K::D && dictCell(static_cast<IndexExpr *>(col)->base->sty->args[1]) && c.c.size() > 3 && c.c.compare(0, 2, "(*") == 0) {
		// the VM walks the very list the dict holds: keep the cell and read it live
		cellKeep = tmp();
		out += I + "auto " + cellKeep + " = " + c.c.substr(2, c.c.size() - 3) + ";\n";
		c.c = "(*" + cellKeep + ")";
		livePlain = true;
	}
	if (c.k == K::LO) {
		if (vk != K::O) unsup("list loop variable type", f->line, f->col);
		bool plainVar = col->type == ExprType::VAR;
		if (plainVar && reassigns(f->body, static_cast<VarExpr *>(col)->name)) unsup("loop over a list the body reassigns", f->line, f->col);
		out += I + "{\n";
		std::string ref = plainVar ? c.c : cc;
		if (!plainVar) out += I + "    " + cppT(c.ty) + " " + cc + " = " + c.c + ";\n";
		out += I + "    for (size_t " + ii + " = 0; " + ii + " < " + ref + ".size(); ++" + ii + ") {\n";
		push();
		VarInfo &vi = declare(name, vk, false, f->line, f->col, f->varStys[0]);
		{ auto hk = hookAt.find(col); const bool hooked = hk != hookAt.end() && hk->second == 3; // __copy__: the loop variable binds with the hook
		// a body that runs only handle-pure code leaves the list as it is, so the element stays alive and the loop variable can be a raw pointer
		bool walk = false;
		if (plainVar && !refLoop && !hooked && !compBodies.count(f) && cur && cur->f && cppT(f->varStys[0]).compare(0, 8, "ys::op<C") == 0) {
			computePure();
			VarInfo *lv = find(static_cast<VarExpr *>(col)->name);
			std::set<std::string> noRefs;
			walk = lv && lv->k == K::LO && !lv->boxed && !lv->capBoxed && !lv->isAlias && pBlockOk && pBlockOk(f->body, cur->f, noRefs) && onlyWalkUses(f->body, name);
		}
		if (walk) { vi.borrowed = true; std::string T = cppT(f->varStys[0]); out += I + "        " + T.substr(7, T.size() - 8) + " *" + vi.cpp + " = " + ref + "[" + ii + "].get();\n"; }
		else
		out += I + "        " + cppT(f->varStys[0]) + (refLoop ? " &" : " ") + vi.cpp + " = " + (hooked ? "ys::hk_held(" + ref + "[" + ii + "])" : ref + "[" + ii + "]") + ";\n"; } // a reference variable is the slot of the list
		loops.push_back({ii + " += "});
		bodyOf(f, out, d + 2);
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
		bool plainVar = col->type == ExprType::VAR || livePlain;
		if (col->type == ExprType::VAR && plainVar && !rebindLoop && reassigns(f->body, static_cast<VarExpr *>(col)->name)) unsup("loop over a list the body reassigns", f->line, f->col);
		out += I + "{\n";
		std::string ref = plainVar ? c.c : cc;
		if (rebindLoop) { // 8D: the loop runs over `*cur`; the first `l = ...` moves the old core into `holds` and cur follows it
			holdN = tmp(); curN = tmp();
			std::string V = "std::decay_t<decltype(" + c.c + ")>";
			out += I + "    std::vector<std::shared_ptr<" + V + ">> " + holdN + ";\n" + I + "    " + V + " *" + curN + " = &" + c.c + ";\n";
			for (Stmt *rs : rebindStmts) rebindHold[rs] = {holdN, curN, c.c, V};
			ref = "(*" + curN + ")";
		}
		if (!plainVar) out += I + "    " + cppK(c.k, c.ty) + " " + cc + " = " + c.c + ";\n";
		out += I + "    for (size_t " + ii + " = 0; " + ii + " < " + ref + ".size(); ++" + ii + ") {\n";
		push();
		VarInfo &vi = declare(name, vk, false, f->line, f->col, c.k == K::G ? elTy : nullptr);
		if (refLoop && c.k != K::G) vi.refElem = true;
		if (col->type == ExprType::LIST && vk == K::I && !reassigns(f->body, name)) { // a loop over a literal list of numbers: the variable stays within them
			double mx = 0;
			for (Expr *x : static_cast<ListExpr *>(col)->elements) mx = std::max(mx, x->type == ExprType::NUMBER ? std::fabs(static_cast<NumberExpr *>(x)->val) : (double)INFINITY);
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
			if (compBodies.count(f)) // a comprehension variable is the element itself (shared with the list)
				out += I + "        " + (vi.boxed ? "auto " + vi.cpp + " = " + ref + "[" + ii + "]" : "auto &" + vi.cpp + " = " + val) + ";\n";
			else if (!vi.boxed && !reassigns(f->body, name) && readOnlyBody(f->body)) // nothing changes the list or the element while the body runs: the variable names the element
				out += I + "        auto &" + vi.cpp + " = " + val + ";\n";
			else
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
		bodyOf(f, out, d + 2);
		loops.pop_back();
		pop();
		out += I + "    }\n" + I + "}\n";
		return;
	}
	if (c.k == K::RG && c.ty && c.ty->k == TK::Bytes) { // a bytes: the loop reads the live object by position like the VM (the body may append)
		if (refLoop) unsup("reference loop over a bytes", f->line, f->col);
		if (vk != K::FX || !f->varStys[0]) unsup("bytes loop variable type", f->line, f->col);
		out += I + "{\n" + I + "    ys::V " + cc + " = " + c.c + ";\n";
		out += I + "    for (long long " + ii + " = 0; " + ii + " < ys::bytes_len(" + cc + "); ++" + ii + ") {\n";
		push();
		VarInfo &vi = declare(name, K::FX, false, f->line, f->col, f->varStys[0]);
		out += I + "        " + cppT(f->varStys[0]) + " " + vi.cpp + " = ys::fx::from_v<" + cppT(f->varStys[0]) + ">(ys::bytes_at(" + cc + ", " + ii + "));\n";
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
		out += I + "    const std::string " + cc + " = " + c.c + ";\n";
		out += I + "    for (size_t " + ii + " = 0; " + ii + " < " + cc + ".size(); ++" + ii + ") {\n";
		push();
		VarInfo &vi = declare(name, K::S, false, f->line, f->col);
		if (vi.boxed) out += I + "        auto " + vi.cpp + " = ys::mkc<std::string>(std::string(1, " + cc + "[" + ii + "]));\n";
		else out += I + "        std::string " + vi.cpp + "(1, " + cc + "[" + ii + "]);\n";
		loops.push_back({ii + " += "});
		bodyOf(f, out, d + 2);
		loops.pop_back();
		pop();
		out += I + "    }\n" + I + "}\n";
		return;
	}
	if (c.k == K::RG && (vk == K::I || vk == K::F) && !bigT(f->varStys[0]) && !(f->isRef.size() && f->isRef[0]) && rangeKnown(col)) {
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
	unsup("for over this type", f->line, f->col);
}

Em Emitter::compExpr(CompExpr *c) {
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
	if (c->typeToken == TokenType::LBRACE) { // `{k: v for ...}` is a dict, `{x for ...}` a set: both fill in iteration order (probed in docs/strict-mode-log-s8.md)
		if (rk != (c->valueExpr ? K::D : K::SE) || (rk == K::D && (bigT(c->sty->args[1]) || dictCell(c->sty->args[1]) || kindOf(c->sty->args[1]) == K::NM || kindOf(c->sty->args[1]) == K::U))) unsup("comprehension of type " + c->sty->str(), c->line, c->col);
	} else if (c->valueExpr || !(isList(rk) || rk == K::G || rk == K::LO)) unsup("comprehension of type " + c->sty->str(), c->line, c->col);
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
	std::string out = "\001 " + cppK(rk, c->sty) + " " + r + ";\n";
	bool ovf = false;
	Sink dsk{"ys::S_TYPED", "", c->line, c->col};
	// the loops, from the outside in; the innermost body pushes the element
	std::function<void(size_t, size_t, std::string &, int)> gen = [&](size_t i, size_t vi, std::string &o, int d) {
		if (i == cls.size()) {
			if (rk == K::D) { // the key is evaluated first, then the value; the store is `d[k] = v`
				TypeP kt = c->sty->args[0], vt = c->sty->args[1];
				Em k = ex(c->expression), v = ex(c->valueExpr);
				if ((k.big && !safeInt(c->expression)) || (v.big && !safeInt(c->valueExpr))) unsup("dict comprehension with an int expression that can overflow", c->line, c->col);
				std::string tk = tmp(), tv = tmp();
				o += ind(d) + "{ " + cppT(kt) + " " + tk + " = " + conv(k, kindOf(kt), dsk, c->line, c->col) + "; " + cppT(vt) + " " + tv + " = " + conv(v, kindOf(vt), dsk, c->line, c->col) + "; " + r + "[std::move(" + tk + ")] = std::move(" + tv + "); }\n";
			} else if (rk == K::SE) {
				Em k = ex(c->expression);
				if (k.big && !safeInt(c->expression)) unsup("set comprehension with an int expression that can overflow", c->line, c->col);
				o += ind(d) + r + ".insert(" + conv(k, kindOf(c->sty->args[0]), dsk, c->line, c->col) + ");\n";
			} else if (rk == K::LO) {
				Sink sk{"ys::S_ELEM", "", c->line, c->col};
				o += ind(d) + r + ".push_back(" + convE(c->expression, K::O, sk) + ");\n";
			} else if (rk == K::G) {
				o += ind(d) + r + ".push_back(" + handle(c->expression, c->sty->args[0]) + ");\n";
			} else {
				K ek = elemOf(rk);
				Sink sk{"ys::S_ELEM", "", c->line, c->col};
				if (ek == K::I) {
					Em ee = ex(c->expression);
					if (ee.big && !safeInt(c->expression)) {
						if (compFast) { // typed fast pass: an overflow throws ys::CompOvf and the whole comprehension is redone with BigInts
							Sink fsk{"ys::S_COMP", "", c->line, c->col};
							o += ind(d) + r + ".push_back(" + convE(c->expression, K::I, fsk) + ");\n";
							return;
						}
						if (c != compSinkExpr) unsup("comprehension with an int expression that can overflow (the VM keeps the BigInt in an untyped list)", c->expression->line, c->expression->col);
						ovf = true; // the list holds ys::I: patched in where it is declared and returned
						o += ind(d) + r + ".push_back(" + ee.c + ");\n";
						return;
					}
				}
				std::string v = convE(c->expression, ek, sk);
				o += ind(d) + r + ".push_back(" + (ek == K::B ? "(ys::B8)(" + v + ")" : v) + ");\n";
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
		forEach(f, o, d);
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
		return Em{"\001 std::vector<long long> " + fv + ";\n" + reserveHint(c, fv) + "    try {\n" + fo + "    } catch (const ys::CompOvf &) {\n        std::vector<ys::I> " + slowVar + ";\n" + slowBody + "        return ys::comp_li(std::move(" + slowVar + "), " + quote(compSinkPre) + ", " + std::to_string(compSinkLine) + ", " + std::to_string(compSinkCol) + ");\n    }\n    " + fv + "; })", rk, false, c->sty};
	}
	if (ovf) {
		std::string decl = "\001 " + cppK(rk, c->sty) + " " + r + ";\n";
		out = "\001 std::vector<ys::I> " + r + ";\n" + out.substr(decl.size());
		if (compSinkSum) { compSumDone = true; return Em{out + "ys::sum_vi(" + r + "); })", K::I, true}; }
		if (compSinkPrint) return Em{out + "ys::fmt_vi(" + r + "); })", K::S};
		return Em{out + "ys::comp_li(std::move(" + r + "), " + quote(compSinkPre) + ", " + std::to_string(compSinkLine) + ", " + std::to_string(compSinkCol) + "); })", rk, false, c->sty};
	}
	if ((isList(rk) || rk == K::G || rk == K::LO) && !c->valueExpr) { // Perf 1: reserve the result when the size is known (no filter, one loop)
		std::string decl = "\001 " + cppK(rk, c->sty) + " " + r + ";\n";
		out.insert(decl.size(), reserveHint(c, r));
	}
	out += r + "; })";
	return Em{out, rk, false, c->sty};
}

Em Emitter::bindCall(FnInfo &fi, const std::vector<Expr *> &cargs, int line, int col, const std::string &recv, const std::string &name, K retK) {
		auto named = [&](Expr *a) { return a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON; };
		Guard gd = guard; // taken before the arguments are emitted: they may be calls themselves
		guard = Guard();
		int borrow = gd.on ? 0 : recvBorrow;
		recvBorrow = 0;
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
			std::string named;
			for (auto &pn : namedFixed) named += (named.empty() ? "" : ", ") + quote(pn);
			for (auto &kn : kwNamed) named += (named.empty() ? "" : ", ") + quote(kn.name);
			kwPre += "ys::kw_check(" + kwD + ", " + quote(dn(fd->name)) + ", {" + kwFixed + "}, {" + named + "}, " + (kIdx < np ? "true" : "false") + ", " + loc + "); ";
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
				if (extras.size() != 1 || static_cast<SpreadExpr *>(extras[0])->isDict || !(lk == K::LI || lk == K::LF || lk == K::LB || (lk == K::G && lt->args.size() == 1 && lt->args[0]->k == TK::Str))) unsup("spread argument", line, col);
				bound[vIdx] = static_cast<SpreadExpr *>(extras[0])->expr;
				spreadV = true;
			} else {
				auto *le = new ListExpr(extras);
				le->line = line; le->col = col; le->sty = lt;
				bound[vIdx] = le;
			}
		}
struct Arg { Em e; K want = K::X; TypeP wantTy = nullptr; Sink sk; bool ref = false; std::string refName; std::string refDecl; bool keep = false, cp = false; }; // keep: bound as it is (no temporary copy); cp: copied before the call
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
					for (CInfo *oc : classOrder)
						for (FuncStmt *g : oc->methods)
							if (g != fd && g->name == fd->name && g->params.size() == fd->params.size() && !same(g->params[i].defaultValue, p.defaultValue)) {
								const bool superCall = recv.empty() && name.find("::") != std::string::npos;
								bool simpleRecv = !recv.empty() && recv != "this" && recv.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_()>.-") == std::string::npos;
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
					if (fi.cls) unsup("default value that is not a constant (a method)", line, col);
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
				bool atMark = x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF;
				if (atMark) x = static_cast<OwnershipExpr *>(x)->expr;
				bool scalarP = ar.want == K::I || ar.want == K::F || ar.want == K::S;
				// S23: a plain argument of a method to an `@` scalar parameter, and any value that is not a place, is a copy: the callee changes a temporary
				bool copyArg = !(x->type == ExprType::VAR || x->type == ExprType::INDEX || x->type == ExprType::GET) || (fi.cls && !fi.isCtor && !passRef && !atMark);
				if (copyArg) {
					if (!scalarP || bigT(p.sty)) {
						if (fi.cls && !fi.isCtor && !passRef && !atMark) unsup("argument to a reference parameter that is not written with @", line, col);
						unsup("reference argument that is not a variable", line, col);
					}
					Em v = ex(x);
					if (v.k != ar.want || v.big) unsup("reference argument of another type", line, col);
					std::string t = tmp();
					ar.refDecl = cppK(ar.want, p.sty) + " " + t + " = " + conv(v, ar.want, ar.sk, line, col, p.sty) + "; ";
					ar.ref = true;
					ar.refName = t;
					continue;
				}
				if (x->type == ExprType::INDEX || x->type == ExprType::GET) { // S23: `@l[i]` of a local list of ints / floats, `@o.f` of an object field: a C++ reference that lives for the call
					if (!scalarP || bigT(p.sty)) unsup("reference argument that is not a variable", line, col);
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
							ar.refDecl = std::string(ar.want == K::I ? "long long" : "double") + " &" + t + " = ys::dref_arg(" + lv->cpp + ", " + conv(idx, idx.k, Sink{"ys::S_TYPED", "", ix->line, ix->col}, line, col, lv->ty->args[0]) + ", " + loc(ix) + "); ";
							ar.refName = t;
							ar.ref = true;
							continue;
						}
						if (idx.k != K::I) unsup("reference index of this type", line, col);
						std::string t = tmp();
						ar.refDecl = std::string(ar.want == K::I ? "long long" : ar.want == K::S ? "std::string" : "double") + " &" + t + " = " + (ar.want == K::S ? "*" : "") + "ys::at(" + lv->cpp + ", " + idx.c + ", " + loc(ix) + "); ";
						ar.refName = t;
					} else {
						auto *g = static_cast<GetExpr *>(x);
						StaticRef sr;
						if (staticRefOf(g, sr) || !g->object->sty || !classOfType(g->object->sty) || !simpleObj(g->object) || mayBeNull(g->object) || narrowedOpt(g) || kindOf(g->sty) != ar.want || cppK(ar.want, g->sty) != cppK(ar.want, p.sty)) unsup("reference to a field of this kind", line, col);
						if (trackedF(g->object->sty, g->name)) unsup("reference to a field that may be missing (constructor without super().__construct__)", line, col);
						ar.refName = objRef(g->object) + "->f_" + g->name;
					}
					ar.ref = true;
					continue;
				}
				if (constNames.count(static_cast<VarExpr *>(x)->name) && !constRefP.count(&p)) unsup("a const variable passed with @ (the VM raises ConstError)", line, col);
				VarInfo *vi = find(static_cast<VarExpr *>(x)->name);
				if (vi && vi->constRef) unsup("a const reference passed with @ (the VM raises ConstError)", line, col);
				if (!vi || vi->k != ar.want) unsup("reference argument of another type", line, col);
				if (vi->k == K::P) unsup("reference argument of an optional type (the checker's narrowing would not hold)", line, col);
				if (vi->boxed) unsup("reference argument that is put in a list", line, col);
				ar.ref = true;
				ar.refName = vi->cpp;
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
			ar.e = ex(x);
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
				VarInfo *vi = find(vn);
				bool safe = vi && !vi->global && !vi->boxed && !vi->isAlias && !vi->dyn && !vi->eref && !vi->capBoxed && !vi->viaRef && !vi->refElem && !vi->constRef && vi->k == ar.want;
				for (size_t q = 0; q < np && safe; q++) {
					if (!bound[q]) continue;
					bool atMe = false, mentions = false;
					visit(bound[q], [&](Expr *y) {
						if (y->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(y)->mode == CopyMode::REF) atMe = true;
						if (y->type == ExprType::VAR && static_cast<VarExpr *>(y)->name == vn) mentions = true;
					});
					if (atMe && mentions) safe = false;
					if (q != i && mentions && effectful(bound[q])) safe = false;
				}
				if (safe) ar.keep = true; else ar.cp = true;
			} else if (i < fi.cref.size() && fi.cref[i] && x->type == ExprType::LIST && plainConstLit(x) && ar.e.k == ar.want && !ar.e.big && !ar.e.c.empty() && ar.e.c[0] != '\001' && !getenv("YS_NO_PROOFS")) {
				// D149: a literal list of constants for a parameter the callee only reads (`const &`): built once per call site, not per call
				ar.e.c = hoistStatic(ar.e.c);
				ar.keep = true;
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
		bool temps = eff >= 2 || anyBig || (!recv.empty() && recv != "this" && eff >= 1) || gd.on || anyDecl;
		std::string pre, call;
		std::string recvT = recv;
		if (!recv.empty() && recv != "this") { recvT = tmp(); }
		call = (recv.empty() ? name : ((gd.on ? "ys::nn_call(" + recvT + ", " + quote(gd.name) + ", " + std::to_string(gd.line) + ", " + std::to_string(gd.col) + ")" : recvT) + "->" + name)) + "(";
		if (temps) {
			if (!recv.empty() && recv != "this") pre += borrow == 2 ? "auto *" + recvT + " = " + recv + "; " : borrow ? "auto *" + recvT + " = " + recv + ".get(); " : "auto " + recvT + " = " + recv + "; ";
			std::vector<bool> seen(np, false);
			for (size_t k : evalOrder) seen[k] = true;
			for (size_t i = 0; i < np; i++) if (!seen[i]) evalOrder.push_back(i);
			// the one argument that can raise or have an effect is a native-int expression: it is evaluated and converted (a failed store is the VM's TypeError at the call) in one go
			auto trivial = [&](Expr *x) { return x && (x->type == ExprType::VAR || x->type == ExprType::NUMBER || x->type == ExprType::BOOL || x->type == ExprType::STRING); };
			int effArgs = 0; // the arguments other than the one: none of them may raise while it is being evaluated
			for (size_t i = 0; i < np; i++) if (!args[i].ref && !trivial(bound[i])) effArgs++;
			for (size_t i : evalOrder) {
				if (args[i].ref) { pre += args[i].refDecl; args[i].refDecl.clear(); continue; }
				Em &e = args[i].e;
				if (args[i].keep) continue;
				std::string t = tmp();
				if (effArgs == 1 && !trivial(bound[i]) && args[i].want == K::I && !bigT(args[i].wantTy) && ftOk(e)) {
					pre += "long long " + t + " = " + conv(e, K::I, args[i].sk, line, col, args[i].wantTy) + "; ";
					e = Em{t, K::I};
					continue;
				}
				std::string ty = e.k == K::NL ? "std::nullptr_t" : e.big ? "ys::IT" : e.k == K::B ? "bool" : e.k == K::I ? "long long" : e.k == K::F ? "double" : cppK(e.k, e.ty);
				pre += ty + " " + t + " = " + e.c + "; ";
				e.c = t;
			}
			std::vector<std::string> conv2(np);
			for (size_t i = 0; i < np; i++) {
				if (args[i].ref) continue;
				std::string cv = conv(args[i].e, args[i].want, args[i].sk, line, col, args[i].wantTy);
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
		call += ")";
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
		if (!vi || (vi->k != K::FN && vi->k != K::CL)) unsup("call of this name", c->line, c->col);
		fv = Em{vi->cpp, vi->k, false, vi->ty};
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
		if (!av || av->k != ak || !(ak == K::I || ak == K::F || ak == K::B || ak == K::S) || bigT(fv.ty->args[i]) || av->boxed || av->dyn || av->typedBig || av->constRef || av->eref || av->isAlias || av->capBoxed || constNames.count(static_cast<VarExpr *>(x)->name) || !x->sty || cppT(x->sty) != cppT(fv.ty->args[i]))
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
	bool temps = eff >= 2 || (c->callee && eff >= 1);
	if (anyAt) { // the pointer form; falls back to the by-value call when the function has no `@` parameter
		std::string fn = tmp(), pre2 = "const auto &" + fn + " = " + fv.c + "; ", pa, va;
		for (size_t i = 0; i < c->args.size(); i++) {
			TypeP want = fv.ty->args[i];
			Sink sk{"ys::S_PARAM", "", c->line, c->col};
			if (atArg[i]) { std::string n = as[i].c; pa += (i ? ", " : "") + ("&" + n); va += (i ? ", " : "") + n; continue; }
			std::string t = tmp();
			pre2 += cppT(want) + " " + t + " = " + conv(as[i], kindOf(want), sk, c->line, c->col, want) + "; ";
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
		if (temps) { std::string t = tmp(); pre += cppT(want) + " " + t + " = " + cv[i] + "; "; cv[i] = t; }
	}
	for (size_t i = 0; i < cv.size(); i++) call += (i ? ", " : "") + cv[i];
	call += ")";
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
		if (!(rk == K::N || rk == K::I || rk == K::F || rk == K::B || rk == K::S)) unsup("function value from '" + name + "' (result of this type)", e->line, e->col);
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
	Stmt *body;
	if (ft->ret && ft->ret->k == TK::None) body = new ExprStmt(mc); else body = new ReturnStmt(mc);
	body->line = g->line; body->col = g->col;
	auto *l = new LambdaExpr(ps, ValueType::NOTYPE, {}, false, {body}, false);
	l->line = g->line; l->col = g->col;
	l->sty = ft; l->retSty = ft->ret; l->retWritten = true;
	if (bound) {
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
	// capture list (ruling 6): resolved against the variables this lambda can see; each one becomes a C++ init-capture (see the end of this function)
	struct Cap { std::string name, cname, cinit, ctype; VarInfo vi; CopyMode mode = CopyMode::SHALLOW; bool persist = false, byBox = false, byRef = false; };
	std::vector<Cap> caps;
	if (l->hasCaptures) {
		std::set<std::string> taken;
		for (auto &p : l->params) taken.insert(p.name);
		std::vector<std::pair<std::string, CopyMode>> want;
		for (auto &c : l->captures) if (!c.wildcard) { want.push_back({c.name, c.mode}); taken.insert(c.name); }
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
			if (!vi) unsup("capture of '" + w.first + "' (not a variable here)", l->line, l->col);
			K k = vi->k;
			if (spawnLam) { // a task owns copies; a handle (Channel, Mutex, Atomic, Task) and a `let const` value (`@const x`) are shared, which a copy of the handle / of the constant is
				if (!concCopiedKind(k) || vi->k == K::I && bigT(vi->ty)) unsup("native task capture of '" + w.first + "' (a " + (vi->ty ? vi->ty->str() : std::string("?")) + " is not held by native tasks yet: int, float, bool, str, flat lists of them and handles)", l->line, l->col);
				if (w.second == CopyMode::REF) w.second = CopyMode::SHALLOW;
				if (k == K::G) w.second = CopyMode::DEEP; // the task owns a deep copy
				if (k == K::LI || k == K::LF || k == K::LB || k == K::LX) w.second = CopyMode::DEEP; // several workers: a shared list would share its non-atomic count; a `@const` list is a copy per task (unobservable: it is const)
			}
			if (k == K::X || k == K::N || k == K::NL || (k == K::RG && !(vi->ty && vi->ty->k == TK::Bytes)) || k == K::TL || k == K::VC)
				unsup("capture of '" + w.first + "' (a variable of type " + (vi->ty ? vi->ty->str() : std::string("?")) + " is not captured natively)", l->line, l->col);
			if (vi->boxed || vi->isAlias || vi->viaRef || vi->eref || vi->refElem || vi->dyn || vi->typedBig || vi->vmixed || !vi->vrefVec.empty() || vi->constRef || !vi->gcnt.empty())
				unsup("capture of '" + w.first + "' (a reference, a cell shared with a list, a big int or a list with element references is not captured natively)", l->line, l->col);
			Cap c;
			c.name = w.first;
			c.vi = *vi;
			c.mode = w.second;
			c.cname = "c_" + w.first + "_" + std::to_string(++uniq);
			c.ctype = cppK(k, vi->ty);
			if (w.second == CopyMode::REF) {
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
				if (w.second == CopyMode::DEEP) {
					auto *oe = new OwnershipExpr(CopyMode::DEEP, ve);
					oe->sty = ve->sty;
					oe->line = l->line;
					oe->col = l->col;
					src = oe;
				}
				Em ce = ex(src);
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
	if (fi.ret == K::X || fi.ret == K::D) unsup("lambda result type " + l->retSty->str(), l->line, l->col);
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
		v.cpp = "v_" + p.name;
		v.k = k;
		v.ty = p.sty;
		bool scalar = k == K::I || k == K::F || k == K::B;
		v.boxed = isCellKind(k) && boxedNames.count(p.name);
		std::string t = cppT(p.sty);
		if (p.mode == CopyMode::REF) {
			ps += (i ? ", " : "") + t + " &v_" + p.name;
			v.aliasOk = true;
			v.viaRef = true;
			v.locked = true;
		} else if (scalar) ps += (i ? ", " : "") + t + " v_" + p.name;
		else {
			ps += (i ? ", " : "") + std::string("const ") + t + " &pi_" + p.name;
			if (v.boxed) prologue += "        auto v_" + p.name + " = ys::mkc<" + t + ">(pi_" + p.name + ");\n";
			else if (mut.count(p.name)) prologue += "        " + t + " v_" + p.name + " = pi_" + p.name + ";\n";
			else prologue += "        const " + t + " &v_" + p.name + " = pi_" + p.name + ";\n";
		}
		scopes.back()[p.name] = v;
	}
	std::string introducer;
	for (auto &c : caps) {
		introducer += (introducer.empty() ? "" : ", ") + c.cinit;
		VarInfo v = c.vi; // typed like the original; a copy is a new variable of the closure, per call
		v.global = false;
		v.capBoxed = false;
		v.box.clear();
		if (c.byRef) v.cpp = c.vi.cpp; // the same C++ variable
		else if (c.byBox) { // the variable lives in a heap box that the closure holds
			v.cpp = "v_" + c.name;
			v.capBoxed = true;
			v.box = c.cname;
			prologue += "        " + c.ctype + " &" + v.cpp + " = *" + c.cname + ";\n";
		} else {
			v.cpp = "v_" + c.name;
			prologue += c.persist ? "        " + c.ctype + " &" + v.cpp + " = *" + c.cname + ";\n" : "        " + c.ctype + " " + v.cpp + " = " + c.cname + ";\n";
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
	inner += fi.leaf ? "        ys::leaf_check();\n" : "        ys::Frame _frame;\n";
	inner += prologue + body;
	if (fi.ret == K::P) inner += "        return std::nullopt;\n";
	else if (fi.ret != K::N) inner += "        ys::raise(\"TypeError\", \"Return type mismatch in 'lambda': expected " + typeWord(fi.ret) + ", got None()\", 0, 0);\n";
	code += l->isCached ? memoWrap(l->params, fi.ret, fi.retTy, inner, "        ", true) : inner;
	code += lamRef ? "    }, \"\", std::make_shared<int>(0))" : "    }, \"\", std::make_shared<int>(0)}";
	cur = savedCur;
	hideLo = savedLo;
	hideHi = savedHi;
	loops = savedLoops;
	smStack = savedSm;
	fins = savedFins;
	refNames = savedRef;
	errVars = savedErr;
	zeroSign = savedZero;
	tryDepth = savedTry;
	tryCatches = savedTryCatches;
	capBox = savedCapBox;
	discardExpr = savedDiscard;
	guard = savedGuard;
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
	{"Regex.search", "SS", 'V', "ylt::RegexSearch", true}, {"Regex.find_all", "SS", 'V', "ylt::RegexFindAll", true},
	{"Random.RandFloat", "", 'F', "ylt::RandFloat", false},
};
} // namespace
Em Emitter::libCall(const std::string &owner, const std::string &name, const std::vector<Expr *> &args, TypeP sty, int line, int col) {
	if (owner == "System" && name == "Exit" && !dtorClasses.empty()) { // the VM destroys the survivors before it leaves (its own registry is empty here): the native sweep first, after the status check
		if (args.size() > 1 || (args.size() == 1 && !(args[0]->type == ExprType::NUMBER && !static_cast<NumberExpr *>(args[0])->isFloat && static_cast<NumberExpr *>(args[0])->val >= 0 && static_cast<NumberExpr *>(args[0])->val <= 255))) unsup("System.Exit with a status that is not a literal 0..255 in a file with destructors", line, col);
		Em r = libCall0(owner, name, args, sty, line, col);
		r.c = "(ys::run_exit_destructors(), " + r.c + ")";
		return r;
	}
	return libCall0(owner, name, args, sty, line, col);
}
Em Emitter::libCall0(const std::string &owner, const std::string &name, const std::vector<Expr *> &args, TypeP sty, int line, int col) {
	std::vector<Em> ems;
	std::string refDecls, refBack; // `f(@x)`: a reference out-parameter of a library function: x goes in a VM value, the function writes it, x reads it back
	for (auto *a : args) {
		if (a->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(a)->mode == CopyMode::REF) {
			Expr *t = static_cast<OwnershipExpr *>(a)->expr;
			Em place = t->type == ExprType::VAR ? ex(t) : Em{"", K::X};
			if (!(place.k == K::I || place.k == K::F || place.k == K::B || place.k == K::S) || place.big || !t->sty) unsup("reference argument of this kind to a library function", a->line, a->col);
			std::string tv = tmp();
			refDecls += "ys::V " + tv + " = " + vOf(place, a->line, a->col) + "; ";
			Sink sk{"ys::S_TYPED", "", a->line, a->col};
			refBack += place.c + " = " + conv(fromV(tv, t->sty, a->line, a->col), place.k, sk, a->line, a->col, t->sty) + "; ";
			ems.push_back(Em{"ys::make_ref(" + tv + ")", K::RG});
			continue;
		}
		ems.push_back(ex(a));
	}
	const std::string where = std::to_string(line) + ", " + std::to_string(col);
	const std::string key = owner + "." + name;
	static const bool boxedOnly = getenv("YMM_STRICT_BOXED_LIB") != nullptr; // benchmarks: the S20 path, every library call through ys::call_mod
	for (const TypedLib &t : typedLibs) {
		if (boxedOnly || !refDecls.empty()) break;
		if (key != t.key || strlen(t.args) != ems.size()) continue;
		std::vector<std::string> tv(ems.size()); // the typed argument
		std::vector<bool> big(ems.size(), false);
		bool ok = true, anyBig = false;
		int impure = 0;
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
		}
		if (!ok) continue;
		if (impure > 1 && !anyBig) continue; // C++ does not order the arguments of a call: at most one may be an expression that can have effects (the big path binds them in order)
		std::string decls, cond, boxedList;
		if (anyBig) { // an int that may be a BigInt: bind every argument in order; a small value takes the typed entry, a BigInt the VM's function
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
		Em r;
		switch (t.ret) {
		case 'F': r.k = K::F; r.c = call; break;
		case 'I': r.k = K::I; r.c = anyBig ? "ys::mk(" + call + ")" : call; r.big = anyBig; break;
		case 'B': r.k = K::B; r.c = call; break;
		case 'S': r.k = K::S; r.c = call; break;
		case 'N': r.k = K::N; r.c = "((void)" + call + ")"; break;
		case 'V': if (kindOf(sty) != K::G || cppT(sty) != "std::vector<ys::Cp<std::string>>") continue; r.k = K::G; r.c = "ys::strvec(" + call + ")"; break;
		}
		if (kindOf(sty) != r.k) continue;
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
	if (refDecls.empty()) return res;
	if (res.k == K::N) return Em{"((void)\001 " + refDecls + res.c + "; " + refBack + "0; }))", K::N};
	std::string rn = tmp();
	return Em{"\001 " + refDecls + "auto " + rn + " = " + res.c + "; " + refBack + rn + "; })", res.k, res.big, res.ty};
}

Em Emitter::callExpr(CallExpr *c) {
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
		if (it->second.cellTwin && twinKept.count(c) && !twinOk.count(c)) unsup("a generic call whose result the VM shares, kept here (a returned call, an element of a literal, an operand of and / or ...)", c->line, c->col);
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
		unsigned cmask = 0; // LT1: a const variable given to a plain scalar reference parameter
		if (it->second.f && !refMask) for (size_t i = 0; i < c->args.size() && i < it->second.f->params.size() && i < 31; i++) {
			Expr *x = c->args[i];
			if (x->type == ExprType::OWNERSHIP) x = static_cast<OwnershipExpr *>(x)->expr;
			const ParamSpec &pp = it->second.f->params[i];
			if (pp.mode != CopyMode::REF || x->type != ExprType::VAR || !constNames.count(static_cast<VarExpr *>(x)->name)) continue;
			K pk = kindOf(pp.sty);
			auto bi = binds.find(static_cast<VarExpr *>(x)->name);
			VarInfo *cv = find(static_cast<VarExpr *>(x)->name);
			if (anyLambda || bi == binds.end() || bi->second.n != 1 || bi->second.odd || !bi->second.isConst || !cv || cv->constRef || cv->k != pk || !(pk == K::I || pk == K::F || pk == K::B || pk == K::S) || bigT(pp.sty) || pp.isVariadic || pp.isKwargs || cv->boxed || cv->dyn) unsup("a const variable passed with @ (the VM raises ConstError)", c->line, c->col);
			cmask |= 1u << i;
		}
		if (refMask) {
			FnInfo *v = refVariant(it->second, refMask, c->line, c->col);
			return bindCall(*v, c->args, c->line, c->col, "", v->cpp, v->ret);
		}
		if (cmask) {
			FnInfo *v = constVariant(it->second, cmask, c->line, c->col);
			return bindCall(*v, c->args, c->line, c->col, "", v->cpp, v->ret);
		}
		if (!it->second.cls && it->second.f && rebound.count(it->second.f->name)) return bindCall(it->second, c->args, c->line, c->col, "", "gfn_" + it->second.f->name, it->second.ret); // LT2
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
			return Em{"ys::make_error(" + quote(c->res->owner) + ", " + msg + ", " + (hasCode ? "true" : "false") + ", " + code + ", 0, 0)", K::ER};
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
			if (named(a)) unsup("named argument to a built-in", c->line, c->col);
		if (n == "pair" || (n == "dict" && !c->args.empty() && c->args[0]->sty && c->args[0]->sty->k == TK::Pair)) { // the VM's own opaque pair object; `dict(pair(...), ...)` builds the dict there and reads it back
			std::string as;
			for (size_t i = 0; i < c->args.size(); i++) as += (i ? ", " : "") + vOf(ex(c->args[i]), c->line, c->col);
			std::string call = "ys::call_func(" + quote(n) + ", {" + as + "}, " + std::to_string(c->line) + ", " + std::to_string(c->col) + ")";
			if (n == "pair") return Em{call, K::RG, false, c->sty};
			return fromV(call, c->sty, c->line, c->col);
		}
		if (n == "vector") return vecCall(c);
		if (fwFromName(n) != FW_NONE) return fxCall(c, fwFromName(n));
		if (n == "println" || n == "print") {
			std::string s = "\001 ", post;
			const std::string lb = tmp(); // A10: the items of the line go through one buffer; an item whose formatting can run user code flushes it first, so the order of output is unchanged
			const std::string sep = lb + ".sp(); ", fl = lb + ".flush(); ";
			for (size_t i = 0; i < c->args.size(); i++) {
				if (VarInfo *ev = erefOf(c->args[i])) { // a reference that can die prints NoType (S20)
					std::string t = tmp();
					K ek = ev->k;
					s += "auto " + t + " = " + ev->cpp + (isList(ek) && ev->ty ? ".ref(); " : ".val(); "); // ruling 4: a dead reference raises ReferenceError here, before anything of this line is printed
					post += (i ? sep : "") + fl + "ys::out(" + fmtAny(Em{t, ek, false, ev->ty}, c->line, c->col) + "); ";
					continue;
				}
				if (c->args[i]->type == ExprType::COMPREHENSION) { compSinkExpr = c->args[i]; compSinkPrint = true; }
				if (c->args[i]->type == ExprType::VAR && c->args[i]->sty && c->args[i]->sty->k == TK::ClassObj && !find(static_cast<VarExpr *>(c->args[i])->name) && classes.count(static_cast<VarExpr *>(c->args[i])->name)) { // LT1: a class prints as <class 'Name'>
					post += (i ? sep : "") + lb + ".s(std::string(" + strLit("<class '" + static_cast<VarExpr *>(c->args[i])->name + "'>") + ")); ";
					continue;
				}
				printArg = c->args[i];
				printSiblings = &c->args;
				Em v = ex(c->args[i]);
				printArg = nullptr;
				printSiblings = nullptr;
				compSinkExpr = nullptr;
				if (varTuple.count(c->args[i])) v = Em{"ys::tuple_fix(" + fmtAny(v, c->line, c->col) + ", (long long)(" + v.c + ").size())", K::S};
				std::string t = tmp();
				// ys::IT: a BigInt temporary is freed if a later argument raises. A scalar is copied now (a string stays shared: a later argument can change it in place) (`println(c.tick().n, c.tick().n)`: the VM pushes the value of each argument in turn, S15 n05)
				// a string is copied too unless a later argument calls a method on a string (an in-place change shows in the earlier argument: `fuzz_regress`); `s += x` makes a new string (fuzz --s15)
				bool strShared = false;
				if (v.k == K::S) for (size_t j = i + 1; j < c->args.size(); j++)
					visit(c->args[j], [&](Expr *x) { if (x->type == ExprType::METHOD_CALL && static_cast<MethodCallExpr *>(x)->object->sty && static_cast<MethodCallExpr *>(x)->object->sty->k == TK::Str) strShared = true; });
				if (v.k == K::N && v.ty && v.ty->k == TK::None && !v.c.empty()) { // a call that returns nothing: it runs now, the value printed is None
					s += "(void)(" + v.c + "); ";
					post += (i ? sep : "") + lb + ".s(std::string(\"None\")); ";
					continue;
				}
				s += (v.big ? "ys::IT " : (v.k == K::I || v.k == K::F || v.k == K::B || (v.k == K::S && !strShared)) ? "auto " : "auto &&") + t + " = " + v.c + "; ";
				bool plain = v.k == K::I || v.k == K::F || v.k == K::B || v.k == K::S; // formatting these cannot run user code
				std::string item = fmtAny(Em{t, v.k, v.big, v.ty}, c->line, c->col);
				if (v.k == K::I && !v.big) post += (i ? sep : "") + lb + ".i(" + t + "); ";
				else if (plain) post += (i ? sep : "") + lb + ".s(" + item + "); ";
				else post += (i ? sep : "") + fl + "ys::out(" + item + "); ";
			}
			s += "ys::LB " + lb + "; " + post;
			s += n == "println" ? lb + ".nl(); " : fl;
			s += "})";
			return Em{s, K::N};
		}
		if (n == "length" && c->args.size() == 1) {
			Em v = ex(c->args[0]);
			if (v.k == K::S || isList(v.k) || v.k == K::G || v.k == K::LO || v.k == K::D || v.k == K::SE || v.k == K::LX) return Em{"((long long)(" + v.c + ").size())", K::I};
			if (v.k == K::T || v.k == K::TO) return Em{"ys::tlen(" + v.c + ")", K::I};
			if (v.k == K::VC) return Em{"ys::vec_len(" + v.c + ")", K::I};
			if (v.k == K::TL) return Em{"((void)(" + v.c + "), (long long)" + std::to_string(v.ty->args.size()) + ")", K::I};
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
		if ((n == "int" || n == "float" || n == "bool" || n == "string") && c->args.size() == 1) {
			Em v = ex(c->args[0]);
			if (n == "string") return Em{fmtAny(v, c->line, c->col), K::S};
			if (n == "bool") return Em{truthy(v), K::B};
			if (v.k == K::FX) { // a plain number with the same value (a uint64 past int64 is a BigInt)
				uint8_t fk = fxK(v.ty);
				if (n == "float") return Em{fk == FW_U64 ? "ys::tof(ys::fx::u64_to_I(" + v.c + "))" : "(double)(" + v.c + ")", K::F};
				if (fwIsFloat(fk)) return Em{"ys::d2i((double)(" + v.c + "), " + where + ")", K::I, true};
				if (fk == FW_U64) return n == "int" ? Em{"ys::int_of(ys::fx::u64_to_I(" + v.c + "), " + where + ")", K::I, true} : Em{"ys::fx::u64_to_I(" + v.c + ")", K::I, true};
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
				if (v.k == K::S) return Em{"ys::as_f(ys::call_func(\"float\", {ys::V::of(" + v.c + ")}, " + where + "))", K::F};
				unsup("float() of this type", c->line, c->col);
			}
			if (v.k == K::I) return v.big ? Em{"ys::int_of(" + v.c + ", " + where + ")", K::I, true} : v;
			if (v.k == K::B) return Em{"(long long)(" + v.c + ")", K::I};
			if (v.k == K::F) return Em{"ys::d2i(" + v.c + ", " + where + ")", K::I, true};
			if (v.k == K::S) return Em{"ys::as_I(ys::call_func(\"int\", {ys::V::of(" + v.c + ")}, " + where + "))", K::I, true};
			if (v.k == K::LI || v.k == K::LF || v.k == K::LB || v.k == K::G || v.k == K::N || v.k == K::NL || v.k == K::T || v.k == K::D || v.k == K::TL) // 8H: the VM's own TypeError ("Cannot cast ... to int")
				return Em{"ys::as_I(ys::call_func(\"int\", {" + vOf(v, c->line, c->col) + "}, " + where + "))", K::I, true};
			unsup("int() of this type", c->line, c->col);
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
			return Em{"ys::range_list(" + asI(a) + ", " + asI(b) + ", " + st.c + ", " + (r->endInclusive ? "true" : "false") + ", " + where + ")", K::LI};
		}
		if (n == "list" && c->args.size() == 1 && c->args[0]->type == ExprType::CALL && kindOf(c->sty) == K::LI) { // list(range(a, b, s)) (S16)
			auto *rc = static_cast<CallExpr *>(c->args[0]);
			if (rc->name == "range" && !rc->callee && rc->res && rc->res->kind == Resolved::Builtin && rc->args.size() >= 1 && rc->args.size() <= 3) {
				for (auto *x : rc->args) if (x->type == ExprType::BINARY && static_cast<BinExpr *>(x)->op == TokenType::COLON) unsup("named range argument", c->line, c->col);
				std::vector<Em> as;
				for (auto *x : rc->args) { as.push_back(ex(x)); if (as.back().k != K::I) unsup("range bound", c->line, c->col); }
				std::string A = as.size() == 1 ? "ys::mk(0)" : asI(as[0]), B = as.size() == 1 ? asI(as[0]) : asI(as[1]), S = as.size() == 3 ? asI(as[2]) : "ys::mk(1)";
				return Em{"ys::range_list(" + A + ", " + B + ", " + S + ", false, " + where + ", true)", K::LI};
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
			if (v.k == K::FN) return Em{"ys::typeof_fn(" + v.c + ")", K::S};
			if (v.k == K::VC) return Em{"((void)(" + v.c + "), std::string(\"vector\"))", K::S};
			if (v.k == K::CL) return Em{"((void)(" + v.c + "), std::string(\"class\"))", K::S}; // 8F
			if (v.k == K::TL) return Em{"((void)(" + v.c + "), std::string(\"tuple\"))", K::S};
			if (v.k == K::RG && v.ty && (v.ty->k == TK::Class || v.ty->k == TK::Pair || v.ty->k == TK::Slice || v.ty->k == TK::Bytes || v.ty->k == TK::Tuple || jsonT(v.ty) || isWideUnion(v.ty) || isFxUnion(v.ty))) return Em{"ys::as_s(ys::call_func(\"typeof\", {" + v.c + "}, " + where + "))", K::S}; // a file handle
			if (v.k == K::RG) return Em{"((void)(" + v.c + "), std::string(\"range\"))", K::S};
		}
		if (n == "abs" && c->args.size() == 1) {
			Em v = ex(c->args[0]);
			if (v.k == K::I || v.k == K::B) return Em{"ys::iabs(" + asIntLike(v) + ")", K::I, true};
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
				if (isC(c->args[0]) || isC(c->args[1])) return Em{"ys::raise(\"ConstError\", \"cannot swap constants\", " + std::to_string(c->line) + ", " + std::to_string(c->col) + ")", K::N};
			}
			for (int i = 0; i < 2; i++) {
				Expr *a = c->args[i];
				if (c->modes.size() != 2 || c->modes[i] != CopyMode::REF) unsup("swap of this argument", c->line, c->col);
				Expr *t = a;
				if (t->type == ExprType::VAR) {
					VarInfo *vi = find(static_cast<VarExpr *>(t)->name);
					K k = vi ? vi->k : K::X;
					if (!vi || vi->boxed || vi->dyn || vi->typedBig || vi->bound != INFINITY || constNames.count(static_cast<VarExpr *>(t)->name) || !(k == K::I || k == K::F || k == K::B || k == K::S || k == K::LI || k == K::LF || k == K::LB)) unsup("swap of this variable", c->line, c->col);
					if (vi->ty && vi->ty->k == TK::Union) unsup("swap of this variable", c->line, c->col);
					sides[i] = vi->cpp;
				} else if (t->type == ExprType::INDEX) {
					auto *ix = static_cast<IndexExpr *>(t);
					if (ix->index->type == ExprType::RANGE || ix->index->type == ExprType::SLICE || ix->base->type != ExprType::VAR) unsup("swap of this element", c->line, c->col);
					VarInfo *lv = find(static_cast<VarExpr *>(ix->base)->name);
					if (!lv || lv->boxed || !(lv->k == K::LI || lv->k == K::LF || lv->k == K::LB) || constNames.count(static_cast<VarExpr *>(ix->base)->name)) unsup("swap of this element", c->line, c->col);
					Em idx = ex(ix->index);
					if (idx.k != K::I || idx.big) unsup("swap of this element", c->line, c->col);
					sides[i] = "ys::at(" + lv->cpp + ", " + idx.c + ", " + loc(ix) + ")";
				} else unsup("swap of this argument", c->line, c->col);
			}
			return Em{"(std::swap(" + sides[0] + ", " + sides[1] + "), 0)", K::N};
		}
		static const std::set<std::string> banned = {"swap", "isConst", "isLocked", "cppCompile"};
		if (n == "repr") { // LT1: the VM's own repr for a scalar or a flat list (an object would call its magic methods)
			if (c->args.size() != 1) unsup("built-in function repr", c->line, c->col);
			Em av = ex(c->args[0]);
			if (!(av.k == K::I || av.k == K::F || av.k == K::B || av.k == K::S || av.k == K::LI || av.k == K::LF || av.k == K::LB || av.k == K::TL || (av.k == K::RG && jsonT(av.ty)))) unsup("built-in function repr of this type", c->line, c->col);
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
			return Em{std::string("ys::pick_") + n + "([](const " + cppT(ot) + " &a, const " + cppT(ot) + " &b) { return a->C_" + lt->cls->name + "::" + lt->cpp + "(b); }, std::initializer_list<" + cppT(ot) + ">{" + items + "})", K::O, false, ot};
		}
		if (banned.count(n)) unsup("built-in function " + n, c->line, c->col);
		std::string list;
		for (size_t i = 0; i < c->args.size(); i++) {
			const bool sumComp = n == "sum" && c->args.size() == 1 && c->args[0]->type == ExprType::COMPREHENSION;
			const Expr *oldSink = compSinkExpr;
			const bool oldPrint = compSinkPrint, oldSum = compSinkSum;
			if (sumComp) { compSinkExpr = c->args[0]; compSinkPrint = false; compSinkSum = true; }
			Em av = ex(c->args[i]);
			if (sumComp) { compSinkExpr = oldSink; compSinkPrint = oldPrint; compSinkSum = oldSum; }
			if (compSumDone) { compSumDone = false; return av; }
			if (av.k == K::RG && !rangeKnown(c->args[i])) unsup("range of unknown element type passed to " + n + "()", c->line, c->col);
			if (c->args[i]->sty && c->args[i]->sty->k == TK::Bytes && !(n == "list" || n == "sorted" || n == "sum" || n == "bytes" || n == "repr" || n == "string")) unsup("bytes passed to " + n + "()", c->line, c->col);
			if (av.k == K::VC) { // LT3: only the folds whose result kind follows from the element kind
				if (!(n == "sum" || n == "max" || n == "min") || c->args.size() != 1) unsup("vector passed to " + n + "()", c->line, c->col);
				noMixed(c->args[i]);
				if (n == "sum" && av.ty && av.ty->args[0]->k == TK::Float) unsup("sum of a float vector (an empty one gives the int 0)", c->line, c->col);
			}
			list += (i ? ", " : "") + vOf(av, c->line, c->col);
		}
		return fromV("ys::call_func(" + quote(n) + ", {" + list + "}, " + where + ")", c->sty, c->line, c->col);
	}
	case Resolved::ModuleFunction: { // `import Hypot, Gcd from Math` / `import * from Random`: the plain name calls the library function, as `Math.Hypot(...)` does
		for (auto *a : c->args)
			if (named(a)) unsup("named argument to a library function", c->line, c->col);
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

Em Emitter::methodCall(MethodCallExpr *m) {
	if (twinCallOf(m->object) && m->res && m->res->kind == Resolved::BuiltinMethod) return withTwinRecv(m->object, [&] { return methodCall(m); }); // generics v5 (5a): `first(xs).append(3)` changes the element
	{ Em cr; if (concMethodEmit(m, cr)) return cr; }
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
	if (!m->res) unsup("unresolved method call", m->line, m->col);
	// resize() that shrinks and reserve() that has no effect raise a Warning in the VM (shown, or taken by a `catch Warning`): not matched (S15 n22)
	if ((m->method == "resize" || m->method == "reserve") && m->res->kind == Resolved::BuiltinMethod) {
		// LT1: resize runs through the VM's own method (its Warning is printed by the VM); only when no catch of the program can take that Warning. reserve depends on the VM's capacity: refused
		if (m->method == "reserve") unsup("resize / reserve (the VM raises a Warning)", m->line, m->col);
		for (const char *w : {"DeprecationWarning", "Warning", "Error"}) if (catchNames.count(w)) unsup("resize in a program with a catch of Warning (the VM raises a Warning)", m->line, m->col);
		for (auto &n : catchNames) { std::vector<std::string> lin = errLineage(n); if (std::find(lin.begin(), lin.end(), "DeprecationWarning") != lin.end()) unsup("resize in a program with a catch of Warning (the VM raises a Warning)", m->line, m->col); }
	}
	if (m->method == "flatten" && m->res->kind == Resolved::BuiltinMethod && isPlace(m->object)) unsup("flatten() changes its receiver in place (and its type; S15 n18)", m->line, m->col);
	// float.clamp(lo, hi) with an int bound: the VM returns the bound itself (an int) when it clamps, the checker says float (S15, found by the manifest rerun)
	if (m->method == "clamp" && m->res->kind == Resolved::BuiltinMethod && m->object->sty && m->object->sty->k == TK::Float && m->args.size() == 2 && m == printArg
		&& (m->args[0]->sty && m->args[0]->sty->k != TK::Float || m->args[1]->sty && m->args[1]->sty->k != TK::Float)) { // 8L: printed at once: the VM's own method, its result (the bound as it is, an int) formatted by the VM
		Em r = ex(m->object), lo = ex(m->args[0]), hi = ex(m->args[1]);
		if (r.k != K::F || !(lo.k == K::I || lo.k == K::F) || !(hi.k == K::I || hi.k == K::F) || lo.big || hi.big) unsup("float.clamp with these bounds", m->line, m->col);
		return Em{"\001 ys::V _r = ys::V::f(" + r.c + "); ys::V::str(ys::call_method(_r, \"clamp\", {" + vOf(lo, m->line, m->col) + ", " + vOf(hi, m->line, m->col) + "}, " + std::to_string(m->line) + ", " + std::to_string(m->col) + ")); })", K::S};
	}
	if (m->method == "clamp" && m->res->kind == Resolved::BuiltinMethod && m->object->sty && m->object->sty->k == TK::Float)
		for (auto *a : m->args) if (a->sty && a->sty->k != TK::Float) unsup("float.clamp with a bound that is not a float (the VM returns the bound as it is)", m->line, m->col);
	std::string where = loc(m);
	for (auto *a : m->args)
		if (a->type == ExprType::SPREAD) unsup("spread argument", m->line, m->col);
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
	if (m->res->kind == Resolved::SuperCall && m->method == "__construct__" && cur && cur->cls && cur->isCtor && isErrC(cur->cls) && !cur->cls->par && (!m->res->decl || !fns.count(m->res->decl))) {
		// the built-in Error constructor: (message[, code])
		if (m->args.empty() || m->args.size() > 2) unsup("Error constructor with this many arguments", m->line, m->col);
		Em msg = ex(m->args[0]);
		if (msg.k != K::S) unsup("error message that is not a string", m->line, m->col);
		std::string r = "\001 this->f_message = " + msg.c + ";";
		if (m->args.size() == 2) {
			if (m->args[1]->type == ExprType::BINARY && static_cast<BinExpr *>(m->args[1])->op == TokenType::COLON) unsup("named argument to an error constructor", m->line, m->col);
			Em code = ex(m->args[1]);
			if (code.k != K::I || code.big) unsup("error code that is not a plain int", m->line, m->col);
			r += " this->f_code = " + code.c + ";";
		}
		return Em{r + " })", K::N};
	}
	if (m->res->kind == Resolved::Method || m->res->kind == Resolved::SuperCall) {
		auto it = fns.find(m->res->decl);
		if (it == fns.end() || !it->second.cls) unsup("method outside the file", m->line, m->col);
		FnInfo &fi = it->second;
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
					Em c = bindCall(tf, m->args, m->line, m->col, isAncestor(tf.cls, X) ? std::string() : "dynamic_cast<C_" + tf.cls->name + " *>(this)", "C_" + tf.cls->name + "::" + tf.cpp, tf.ret); // a sibling class: reached through the object
					rk = c.k;
					if (targets.size() == 1) return c;
					std::string cond;
					for (int id : targets[i].second) cond += (cond.empty() ? "" : " || ") + std::string("this->ys_cid() == ") + std::to_string(id);
					code += i + 1 == targets.size() ? c.c + std::string(targets.size() - 1, ')') : "(" + cond + ") ? " + c.c + " : (";
				}
				return Em{"(" + code + ")", rk, false, nullptr};
			}
			return bindCall(fi, m->args, m->line, m->col, "", "C_" + fi.cls->name + "::" + fi.cpp, fi.ret);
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
		return bindCall(fi, m->args, m->line, m->col, objRef(m->object), fi.cpp, fi.ret);
	}
	for (auto *a : m->args)
		if (a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON) unsup("named argument to a method", m->line, m->col);
	if (m->res->kind == Resolved::ModuleFunction) {
		return libCall(m->res->owner, m->res->name, m->args, m->sty, m->line, m->col);
	}
	std::string staticCls; // the class a class-called method belongs to: `A.f()`, or `self.__super__.f()` (the VM's `__super__` is lexical: the parent of the class that wrote the method, so the checker's static type is the target)
	if (m->object->type == ExprType::VAR && classes.count(static_cast<VarExpr *>(m->object)->name)) staticCls = static_cast<VarExpr *>(m->object)->name;
	else if (m->object->type == ExprType::GET && static_cast<GetExpr *>(m->object)->name == "__super__" && m->object->sty && m->object->sty->k == TK::ClassObj && classes.count(m->object->sty->name) && cur && cur->cls) staticCls = m->object->sty->name;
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
			bool usesSelf = false;
			visitStmts(fi.f->body, [](Stmt *) {}, [&](Expr *x) {
				if (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == "self") usesSelf = true;
				if (x->type == ExprType::METHOD_CALL) { Expr *o = static_cast<MethodCallExpr *>(x)->object; if (o->type == ExprType::VAR && static_cast<VarExpr *>(o)->name == "obj") usesSelf = true; if (x->res && x->res->kind == Resolved::SuperCall) usesSelf = true; }
			});
			bad = usesSelf;
		}
		if (bad) unsup("class-called method that uses self or obj methods", m->line, m->col);
		return bindCall(fi, m->args, m->line, m->col, "ys::omk<C_" + ci.name + ">()", fi.cpp, fi.ret);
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
	if (m->object->type == ExprType::VAR && m->res && !m->res->sig.empty()) { // S23: a method that changes a const reference raises ConstError
		VarInfo *cr = find(static_cast<VarExpr *>(m->object)->name);
		if (cr && cr->constRef) {
			bool inPlace = m->res->sig[0] == '!' || (m->object->sty && m->object->sty->k == TK::Str && m->sty && m->sty->k == TK::Str && !(!m->args.empty() && m->args[0]->type == ExprType::BOOL && !static_cast<BoolExpr *>(m->args[0])->value));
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
	if (m->res && !m->res->sig.empty() && m->res->sig[0] == '!' && m->object->type == ExprType::VAR && constNames.count(static_cast<VarExpr *>(m->object)->name)) unsup("in-place method on a const variable (the VM raises ConstError)", m->line, m->col);
	if (m->object->sty && m->object->sty->k == TK::Str && m->sty && m->sty->k == TK::Str && m->object->type == ExprType::VAR && constNames.count(static_cast<VarExpr *>(m->object)->name) && !(!m->args.empty() && m->args[0]->type == ExprType::BOOL && !static_cast<BoolExpr *>(m->args[0])->value))
		unsup("string method on a const variable that is not a copy (most string methods work in place and the VM raises ConstError)", m->line, m->col);
	if (m->object->type == ExprType::INDEX && static_cast<IndexExpr *>(m->object)->base->sty && kindOf(static_cast<IndexExpr *>(m->object)->base->sty) == K::TL && m->res && !m->res->sig.empty() && m->res->sig[0] == '!') return tlMutCall(m);
	if (m == discardExpr && m->object->type == ExprType::METHOD_CALL && m->res->kind == Resolved::BuiltinMethod) { // `s.add(1).add(2)`: every add / remove / discard of a set gives the set back; run as statements, innermost first
		auto setOp = [](Expr *x) { auto *c = x->type == ExprType::METHOD_CALL ? static_cast<MethodCallExpr *>(x) : nullptr; return c && c->args.size() == 1 && c->res && c->res->kind == Resolved::BuiltinMethod && (c->method == "add" || c->method == "remove" || c->method == "discard") ? c : nullptr; };
		std::vector<MethodCallExpr *> chain;
		Expr *o = m;
		while (setOp(o)) { chain.push_back(setOp(o)); o = setOp(o)->object; }
		if (chain.size() > 1 && isPlace(o) && o->sty && kindOf(o->sty) == K::SE) {
			Em recv = ex(o);
			TypeP et = recv.ty->args[0];
			K ek = kindOf(et);
			std::string r = "(";
			for (size_t i = chain.size(); i-- > 0;) {
				MethodCallExpr *c = chain[i];
				Em a = ex(c->args[0]);
				if (a.k != ek || (a.big && !safeInt(c->args[0]))) unsup("set element of this kind", c->line, c->col);
				Sink sk{"ys::S_TYPED", "", c->line, c->col};
				std::string v = conv(a, ek, sk, c->line, c->col, et);
				if (c->method == "add") r += recv.c + ".insert(" + v + "), ";
				else if (c->method == "discard") r += recv.c + ".erase(" + v + "), ";
				else r += "ys::sremove(" + recv.c + ", " + v + ", " + std::to_string(c->line) + ", " + std::to_string(c->col) + "), ";
			}
			return Em{r + "0)", K::N};
		}
	}
	Em recv = ex(m->object);
	if (recv.k == K::FX) return fxMethod(m, recv);
	if (recv.k == K::VC) return vecMethod(m, recv);
	if (recv.k == K::LO) {
		const std::string &mn = m->method;
		TypeP et = recv.ty->args[0];
		bool lv = isPlace(m->object), dc = m == discardExpr;
		Sink sk{"ys::S_ELEM", "", m->line, m->col};
		if (lv && dc && mn == "append" && m->args.size() == 1) return Em{"(" + recv.c + ".push_back(" + convE(m->args[0], K::O, sk) + "), 0)", K::N};
		if (lv && dc && mn == "insert" && m->args.size() == 2) {
			Em i = ex(m->args[0]);
			if (i.k != K::I || i.big) unsup("insert index", m->line, m->col);
			return Em{"(ys::list_insert(" + recv.c + ", " + i.c + ", " + cppT(et) + "(" + convE(m->args[1], K::O, sk) + "), " + where + "), 0)", K::N};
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
		if (mn == "copy" && m->args.empty()) return Em{cppT(recv.ty) + "(" + recv.c + ")", K::LO, false, recv.ty};
		if (mn == "map" && m->args.size() == 1) { // the function runs on each object, in order; the objects are shared, not boxed
			Em f = ex(m->args[0]);
			K rk = kindOf(m->sty);
			if (f.k != K::FN || !f.ty || f.ty->args.size() != 1 || cppT(f.ty->args[0]) != cppT(et) || !(isList(rk) || rk == K::G) || cppT(m->sty->args[0]) != cppT(f.ty->ret)) unsup("map on a list of objects with this function", m->line, m->col);
			if (rk == K::G && (kindOf(m->sty->args[0]) != K::NM && kindOf(m->sty->args[0]) != K::T)) unsup("map on a list of objects returning cells", m->line, m->col);
			return Em{"ys::list_map<" + cppT(m->sty) + ">(" + recv.c + ", " + f.c + ")", rk, false, m->sty};
		}
		if (lv && dc && mn == "sort" && m->args.empty()) { // LT7: a stable sort by the class's own __less__ (a hook without calls: its order of evaluation cannot be seen)
			FnInfo *lt = dunderOn(et, "__less__");
			bool pure = lt && lt->ret == K::B && lt->f->params.size() == 1;
			if (pure) visitStmts(lt->f->body, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL || x->type == ExprType::LAMBDA) pure = false; });
			if (!pure) unsup("list method sort on a list of objects whose __less__ is missing or has calls", m->line, m->col);
			return Em{"(std::stable_sort(" + recv.c + ".begin(), " + recv.c + ".end(), [](const " + cppT(et) + " &a, const " + cppT(et) + " &b) { return a->C_" + lt->cls->name + "::" + lt->cpp + "(b); }), 0)", K::N};
		}
		unsup("list method " + mn + " on a list of objects", m->line, m->col);
	}
	if (recv.k == K::SE) { // add / remove / discard as statements on a variable or field (the VM's setAdd is an insert; a loop runs over a snapshot)
		const std::string &mn = m->method;
		TypeP et = recv.ty->args[0];
		K ek = kindOf(et);
		if ((mn == "add" || mn == "remove" || mn == "discard") && m->args.size() == 1 && isPlace(m->object) && m == discardExpr) {
			Em a = ex(m->args[0]);
			if (a.k != ek || (a.big && !safeInt(m->args[0]))) unsup("set element of this kind", m->line, m->col);
			Sink sk{"ys::S_TYPED", "", m->line, m->col};
			std::string v = conv(a, ek, sk, m->line, m->col, et);
			if (mn == "add") return Em{"(" + recv.c + ".insert(" + v + "), 0)", K::N};
			if (mn == "discard") return Em{"(" + recv.c + ".erase(" + v + "), 0)", K::N};
			return Em{"(ys::sremove(" + recv.c + ", " + v + ", " + where + "), 0)", K::N};
		}
		static const std::map<std::string, std::string> algebra = {{"union", "ys::set_union"}, {"intersection", "ys::set_inter"}, {"difference", "ys::set_diff"}, {"symmetric_difference", "ys::set_symdiff"}};
		static const std::map<std::string, std::string> tests = {{"issubset", "ys::set_subset"}, {"is_subset", "ys::set_subset"}, {"issuperset", "ys::set_superset"}, {"is_superset", "ys::set_superset"}, {"isdisjoint", "ys::set_disjoint"}, {"is_disjoint", "ys::set_disjoint"}};
		auto al = algebra.find(mn);
		auto ts = tests.find(mn);
		if ((al != algebra.end() || ts != tests.end()) && m->args.size() == 1) { // the VM's own loops, in the same order (methods.cpp, methods_ext_misc.cpp)
			if (effectful(m->object) && effectful(m->args[0])) unsup("set method with two effectful operands", m->line, m->col);
			Em a = ex(m->args[0]);
			if (a.k != K::SE || cppT(a.ty) != cppT(recv.ty)) unsup("set method with a set of another type", m->line, m->col);
			if (al != algebra.end()) return Em{al->second + "(" + recv.c + ", " + a.c + ")", K::SE, false, recv.ty};
			return Em{ts->second + "(" + recv.c + ", " + a.c + ")", K::B};
		}
		if (mn == "to_list" && m->args.empty()) {
			K rk = kindOf(m->sty);
			if (!(rk == K::G || rk == K::LI)) unsup("set to_list() of this type", m->line, m->col);
			return Em{"ys::set_to_list<" + cppT(m->sty) + ">(" + recv.c + ")", rk, false, m->sty};
		}
		if (mn == "clear" && m->args.empty() && isPlace(m->object)) return Em{"(ys::set_clear(" + recv.c + "), 0)", K::N}; // LT2: emptied the VM's way (moved out, then cleared: the table starts over)
		if (mn == "pop" && m->args.empty() && isPlace(m->object) && (ek == K::I || ek == K::S) && !bigT(et)) return Em{"ys::set_pop(" + recv.c + ", " + where + ")", ek, false, et}; // LT2: the VM takes the first element of its table
		if (mn == "join" && m->args.size() <= 1 && ek == K::S) { // LT2: the elements in the table's order, a str separator
			std::string sep = "std::string()";
			if (m->args.size() == 1) { Em a = ex(m->args[0]); if (a.k != K::S) unsup("set join with a separator that is not a str", m->line, m->col); sep = a.c; }
			return Em{"ys::set_join(" + recv.c + ", " + sep + ")", K::S};
		}
		if (mn == "is_empty" && m->args.empty()) return Em{"(" + recv.c + ").empty()", K::B};
		if ((mn == "min" || mn == "max" || mn == "sum") && m->args.empty() && (ek == K::I || ek == K::S) && !bigT(et) && m->sty && kindOf(m->sty) == ek) { // the VM's own method on a set built from the elements
			std::string t = tmp(), loc2 = std::to_string(m->line) + ", " + std::to_string(m->col);
			Em r = fromV("ys::call_method(" + t + ", " + quote(mn) + ", {}, " + loc2 + ")", m->sty, m->line, m->col);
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
		if (dictCell(vt) && mn != "keys") unsup("dict method " + mn + " on a dict of lists", m->line, m->col);
		const bool unionVals = (vk == K::NM || vk == K::U) && !isClassUnion(vt); // 8L: the VM's own method on a dict of scalar unions (merge, invert, has_value ...)
		if ((vk == K::NM || vk == K::U) && mn != "keys" && !(unionVals && mn != "get" && mn != "values" && mn != "items" && mn != "sorted_by_value" && mn != "clear")) unsup("dict method " + mn + " on a dict of unions", m->line, m->col);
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
		if ((mn == "sorted_keys" || mn == "sorted_by_value") && m->args.size() <= 1 && (vk == K::I || vk == K::F || vk == K::B || vk == K::S || (vk == K::FN && mn == "sorted_keys"))) { // stable sort, then reversed when asked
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
				std::string r = tmp(), tk = tmp(), td = tmp();
				return Em{"\001 auto &&" + r + " = " + recv.c + "; " + cppT(kt) + " " + tk + " = " + k.c + "; " + cppT(vt) + " " + td + " = " + conv(dv, vk, sk, m->line, m->col) + "; ys::dget(" + r + ", " + tk + ", " + td + "); })", vk, false, vt};
			}
			if (kindOf(m->sty) == K::O && vt->k == TK::Class) { std::string r = tmp(), tk = tmp(); return Em{"\001 auto &&" + r + " = " + recv.c + "; " + cppT(kt) + " " + tk + " = " + k.c + "; ys::dget(" + r + ", " + tk + ", " + cppT(vt) + "()); })", K::O, false, m->sty}; } // a missing key: the null handle
			if (kindOf(m->sty) != K::P) unsup("dict get() result type", m->line, m->col);
			std::string r = tmp(), tk = tmp();
			return Em{"\001 auto &&" + r + " = " + recv.c + "; " + cppT(kt) + " " + tk + " = " + k.c + "; ys::dget(" + r + ", " + tk + "); })", K::P, false, m->sty};
		}
		if ((kk == K::I || kk == K::S) && (vk == K::I || vk == K::F || vk == K::B || vk == K::S || unionVals) && !bigT(kt)) { // any other method of a dict of scalars: the VM's own, on a copy of the dict, read back when it changes the dict
			bool mutating = m->res && !m->res->sig.empty() && m->res->sig[0] == '!';
			if (mutating && !isPlace(m->object)) unsup("in-place dict method on a temporary", m->line, m->col);
			std::string list;
			for (size_t i = 0; i < m->args.size(); i++) list += (i ? ", " : "") + vOf(ex(m->args[i]), m->line, m->col);
			std::string call = "ys::mcall(" + (mutating ? recv.c : "static_cast<const " + cppT(recv.ty) + " &>(" + recv.c + ")") + ", " + quote(mn) + ", {" + list + "}, " + where + ")";
			if (m->sty && m->sty->k == TK::None) return Em{"((void)" + call + ")", K::N};
			if (mutating && unionVals && m == discardExpr) return Em{"((void)" + call + ")", K::N}; // 8L: the result (the dict itself) is dropped
			return fromV(call, m->sty, m->line, m->col);
		}
		unsup("dict method " + mn, m->line, m->col);
	}
	if (recv.k == K::I || recv.k == K::F || recv.k == K::B || recv.k == K::NM || recv.k == K::RG || recv.k == K::T) { // (a tuple too: the VM's own method on a copy) a method of a number (or a range value, S21): the VM's own, on a copy (numbers are values)
		bool mutating = m->res && !m->res->sig.empty() && m->res->sig[0] == '!';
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
		if (mutating) unsup("in-place method on a number", m->line, m->col);
		if (recv.k == K::RG && !(recv.ty && recv.ty->k == TK::Tuple) && !libClassType(recv.ty) && !rangeKnown(m->object)) unsup("method of a range of unknown element type", m->line, m->col);
		std::string list;
		for (size_t i = 0; i < m->args.size(); i++) list += (i ? ", " : "") + vOf(ex(m->args[i]), m->line, m->col);
		std::string rv = tmp();
		std::string call = "\001 ys::V " + rv + " = " + (recv.k == K::NM ? "ys::vof(" + recv.c + ")" : recv.k == K::RG ? recv.c : "ys::V::of(" + recv.c + ")") + "; ys::call_method(" + rv + ", " + quote(m->method) + ", {" + list + "}, " + where + "); })";
		if (m->sty && m->sty->k == TK::None) return Em{"((void)" + call + ")", K::N};
		return fromV(call, m->sty, m->line, m->col);
	}
	if (recv.k == K::LX) {
		const std::string &mn = m->method;
		TypeP et = recv.ty->args[0];
		bool lv = isPlace(m->object), dc = m == discardExpr;
		bool mutating = m->res && !m->res->sig.empty() && m->res->sig[0] == '!';
		if (lv && dc && mn == "append" && m->args.size() == 1) {
			Sink sk{"ys::S_ELEM", "", m->line, m->col};
			return Em{"(" + recv.c + ".push_back(" + convE(m->args[0], K::FX, sk, et) + "), 0)", K::N};
		}
		if (mutating && !lv) unsup("in-place list method on a temporary", m->line, m->col);
		std::string list;
		for (size_t i = 0; i < m->args.size(); i++) list += (i ? ", " : "") + vOf(ex(m->args[i]), m->line, m->col);
		std::string call = "ys::mcall(" + (mutating ? recv.c : "static_cast<const " + cppT(recv.ty) + " &>(" + recv.c + ")") + ", " + quote(mn) + ", {" + list + "}, " + where + ")";
		if (m->sty && m->sty->k == TK::None) return Em{"((void)" + call + ")", K::N};
		return fromV(call, m->sty, m->line, m->col);
	}
	if (!(recv.k == K::S || isList(recv.k) || recv.k == K::G)) unsup("method on this type", m->line, m->col);
	bool dictStr = false; // 8H: `d["k"].upper()` edits the stored string; dat() of a plain (non-const) dict variable is the string itself
	if (m->object->type == ExprType::INDEX && recv.k == K::S && static_cast<IndexExpr *>(m->object)->base->sty && kindOf(static_cast<IndexExpr *>(m->object)->base->sty) == K::D) {
		Expr *db = static_cast<IndexExpr *>(m->object)->base;
		VarInfo *dv = db->type == ExprType::VAR ? find(static_cast<VarExpr *>(db)->name) : nullptr;
		if (!dv || dv->k != K::D || dv->global || dv->boxed || dv->isAlias || dv->eref || constNames.count(static_cast<VarExpr *>(db)->name) || m->object->sty->k != TK::Str) unsup("string method on a dict value (the VM changes the stored string in place; S15 n16)", m->line, m->col);
		dictStr = true;
	}
	if (m->object->type == ExprType::GET && recv.k == K::S && !(m->sty && (m->sty->k == TK::List || m->sty->k == TK::Int || m->sty->k == TK::Bool) && m->method != "reserve" && m->method != "resize" && m->method != "append" && m->method != "sort" && m->method != "reverse")) unsup("string method on a field (the VM does not change a field string in place consistently)", m->line, m->col);
	if ((m->object->type == ExprType::CALL || m->object->type == ExprType::METHOD_CALL) && m->object->res && (m->object->res->kind == Resolved::Method || m->object->res->kind == Resolved::UserFunction || m->object->res->kind == Resolved::ImportedFunction || m->object->res->kind == Resolved::SuperCall) && (recv.k == K::S || (m->res->sig.size() && m->res->sig[0] == '!')))
		unsup("in-place method on the result of a user call (the VM returns the very object)", m->line, m->col);
	bool lvalue = isPlace(m->object) || dictStr;
	bool disc = m == discardExpr;
	if (recv.k == K::S && !lvalue && m->object->type == ExprType::METHOD_CALL) { // `t.trim().title()`: the VM's string method returns the receiver itself, so the next method edits `t` too
		auto *in = static_cast<MethodCallExpr *>(m->object);
		bool chain = in->res && in->res->kind != Resolved::Method && m->object->sty && m->object->sty->k == TK::Str;
		while (chain && in->object->type == ExprType::METHOD_CALL) { // a longer chain: down to the variable
			in = static_cast<MethodCallExpr *>(in->object);
			chain = in->res && in->res->kind != Resolved::Method && in->sty && in->sty->k == TK::Str;
		}
		if (chain && in->object->type == ExprType::VAR && in->object->sty && in->object->sty->k == TK::Str && isPlace(in->object)) {
			Em base = ex(in->object);
			if (base.k == K::S) { recv.c = "(" + recv.c + ", " + base.c + ")"; lvalue = true; }
		}
	}
	if (recv.k == K::G) {
		const std::string &mn = m->method;
		TypeP et = recv.ty->args[0];
		K ek = kindOf(et);
		bool mutating = m->res && !m->res->sig.empty() && m->res->sig[0] == '!';
		if (lvalue && disc && mn == "append" && m->args.size() == 1) return Em{"(" + recv.c + ".push_back(" + handle(m->args[0], et) + "), 0)", K::N};
		if (lvalue && disc && mn == "insert" && m->args.size() == 2) {
			Em i = ex(m->args[0]);
			if (i.k != K::I || i.big) unsup("insert index", m->line, m->col);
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
				chain += "if (a->index() == " + std::to_string(i) + ") return std::get<" + std::to_string(i) + ">(*a)->C_" + lt->cls->name + "::" + lt->cpp + "(std::visit([](const auto &y) -> " + cppT(lt->f->params[0].sty) + " { return y; }, *b)); ";
			}
			return Em{"(std::stable_sort(" + recv.c + ".begin(), " + recv.c + ".end(), [](const ys::Cp<" + cppT(et) + "> &a, const ys::Cp<" + cppT(et) + "> &b) -> bool { " + chain + "return false; }), 0)", K::N};
		}
		if (lvalue && disc && mn == "sort" && m->args.empty() && ek == K::U && !hasListAlt(et) && !bigT(et)) return Em{"(ys::list_sort_vm(" + recv.c + ", " + where + "), 0)", K::N}; // LT8I: a list of scalar unions: the VM's own sort (its order of comparisons, its TypeError)
		if (lvalue && disc && mn == "sort" && m->args.empty() && ek == K::S) return Em{"(ys::list_sort_str(" + recv.c + "), 0)", K::N};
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
		if (lvalue && mn == "pop" && m->args.size() == 1 && !bigT(et) && (ek == K::S || ek == K::T || ek == K::NM || ek == K::U)) {
			Em i = ex(m->args[0]);
			if (i.k != K::I || i.big) unsup("pop index", m->line, m->col);
			return Em{"ys::dr(ys::list_pop_at(" + recv.c + ", " + i.c + ", " + where + "))", ek, false, et}; // a copy, as pop() returns
		}
		if (lvalue && mn == "pop" && m->args.empty()) return Em{"ys::dr(ys::list_pop(" + recv.c + ", " + where + "))", ek, false, et}; // the VM returns a copy
		if (mn == "sorted" && m->args.empty() && ek == K::S) return Em{"ys::list_sorted_str(" + recv.c + ")", K::G, false, recv.ty};
		if (mn == "copy" && m->args.empty()) return Em{"std::vector<" + std::string("ys::Cp<") + cppT(et) + ">>(" + recv.c + ")", K::G, false, recv.ty};
		if (mn == "reversed" && m->args.empty() && !mutating) return Em{"ys::list_reversed(" + recv.c + ")", K::G, false, recv.ty};
		const bool onceUse = m == printArg || forColls.count(m) > 0; // a temporary list read once (printed, looped over): nothing can see the shared element strings later
		if (lvalue && mn == "reverse" && m->args.empty() && (disc || onceUse) && !bigT(et)) // 8L: the cells swap places in the receiver; the value (the receiver itself) is only printed or dropped
			return disc ? Em{"(std::reverse(" + recv.c + ".begin(), " + recv.c + ".end()), 0)", K::N} : Em{"\001 std::reverse(" + recv.c + ".begin(), " + recv.c + ".end()); " + cppT(recv.ty ? recv.ty : m->sty) + "(" + recv.c + "); })", K::G, false, recv.ty ? recv.ty : m->sty};
		if (mutating && ek != K::T && ek != K::NM && !bigT(et) && !(ek == K::S && mn == "sort" && (lvalue || onceUse)) && !(onceUse && !lvalue)) unsup("list method " + mn + " on a list of lists or strings (the VM keeps the element objects)", m->line, m->col);
		std::string tpre; // an in-place method on a temporary (`d.keys().sort()`): it edits a local copy, the result is read back from the VM's list
		if (mutating && !lvalue) { std::string t = tmp(); tpre = "auto " + t + " = " + recv.c + "; "; recv.c = t; }
		bool freshRows = mn == "transpose" && m->args.empty() && (isList(ek) || (ek == K::G && et->args.size() == 1 && bigT(et->args[0]))); // new rows of immutable elements
		if (kindOf(m->sty) == K::G && !freshRows && !((disc || onceUse) && ek == K::S && mn == "sort") && !onceUse && !((ek == K::T || ek == K::NM || bigT(et)) && m->sty->args.size() == 1 && (bigT(et) ? bigT(m->sty->args[0]) : kindOf(m->sty->args[0]) == ek))) unsup("list method " + mn + " returning a list of lists or strings (element sharing not probed)", m->line, m->col);
		std::string list;
		for (size_t i = 0; i < m->args.size(); i++) list += (i ? ", " : "") + vOf(ex(m->args[i]), m->line, m->col);
		std::string call = "ys::mcall(" + (mutating ? recv.c : "ys::cv(" + recv.c + ")") + ", " + quote(m->method) + ", {" + list + "}, " + where + ")";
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
	if (isList(recv.k) && lvalue && m->method == "pop" && m->args.empty() && kindOf(m->sty) == elemOf(recv.k)) {
		K ek = elemOf(recv.k);
		std::string c = "ys::list_pop(" + recv.c + ", " + where + ")";
		return Em{ek == K::B ? "(bool)" + c : c, ek};
	}
	std::string list;
	for (size_t i = 0; i < m->args.size(); i++) list += (i ? ", " : "") + vOf(ex(m->args[i]), m->line, m->col);
	std::string call = "ys::mcall(" + (lvalue ? recv.c : std::string(cppOf(recv.k)) + "(" + recv.c + ")") + ", " + quote(m->method) + ", {" + list + "}, " + where + ")";
	if (m->sty && m->sty->k == TK::None) return Em{"((void)" + call + ")", K::N};
	return fromV(call, m->sty, m->line, m->col);
}


// The emitter writes a statement expression `({ stmts; value; })` (a GCC extension cl.exe lacks) as "\001 stmts; value; })": "\001" stands for
// the `({`. This pass turns each into the immediately-invoked lambda `[&]() { stmts; return value; }()`, which GCC inlines at -O1 and up.
static size_t skipLit(const std::string &s, size_t i) { // s[i] is a quote: the index after the literal
	char q = s[i++];
	while (i < s.size() && s[i] != q) i += s[i] == '\\' ? 2 : 1;
	return i + 1;
}
static std::string lowerStmtExprs(const std::string &s) {
	std::string out;
	out.reserve(s.size() + s.size() / 8);
	for (size_t i = 0; i < s.size();) {
		char c = s[i];
		if (c == '"' || c == '\'') { size_t e = skipLit(s, i); out.append(s, i, e - i); i = e; continue; }
		if (c != '\001') { out += c; i++; continue; }
		size_t j = i + 1;
		int depth = 1; // the `{` of `({` is the sentinel
		while (j < s.size()) {
			char d = s[j];
			if (d == '"' || d == '\'') { j = skipLit(s, j); continue; }
			if (d == '{' || d == '\001') depth++;
			else if (d == '}' && --depth == 0) break;
			j++;
		}
		std::string body = lowerStmtExprs(s.substr(i + 1, j - i - 1));
		i = j + 2; // `})`
		size_t last = body.find_last_not_of(" \t\n");
		if (last == std::string::npos || body[last] != ';') { out += "[&]() __attribute__((always_inline)) {" + body + "}()"; continue; }
		body.resize(last); // drop the final ';'
		size_t st = 0; // start of the last statement: after the last top-level ';' or statement-ending '}'
		int d2 = 0;
		for (size_t k = 0; k < body.size(); k++) {
			char d = body[k];
			if (d == '"' || d == '\'') { k = skipLit(body, k) - 1; continue; }
			if (d == '(' || d == '{' || d == '[') d2++;
			else if (d == ')' || d == ']') d2--;
			else if (d == '}') {
				d2--;
				size_t n = body.find_first_not_of(" \t\n", k + 1);
				if (d2 == 0 && n != std::string::npos && (isalpha((unsigned char)body[n]) || body[n] == '_') && body.compare(n, 4, "else") != 0) st = k + 1;
			} else if (d == ';' && d2 == 0) st = k + 1;
		}
		size_t b = body.find_first_not_of(" \t\n", st);
		bool noValue = b == std::string::npos;
		for (const char *kw : {"if", "for", "while", "do", "switch", "{"}) if (!noValue && body.compare(b, strlen(kw), kw) == 0 && (kw[0] == '{' || !isalnum((unsigned char)body[b + strlen(kw)]))) noValue = true;
		if (noValue) out += "[&]() __attribute__((always_inline)) {" + body + "; }()";
		else out += "[&]() __attribute__((always_inline)) {" + body.substr(0, st) + " return " + body.substr(b) + "; }()";
	}
	return out;
}

bool gPrettyCpp = false; // --emit-cpp: readable output (Perf 1): readable variable names, `ys::i64`, indentation by brace depth

// Perf 1, item 5. The emitted text is rewritten for a reader only when --emit-cpp is asked for; `-t` compiles the unchanged text.
//  1. `v_count` becomes `count_` when no other name of the file is `count_` (a user variable never clashes with the emitter's `_t12`, `f_main_0`, `ys`, `std`)
//  2. `long long` becomes `ys::i64` (the same type: std::int64_t is `long` on LP64 Linux, a different type from the `long long` the runtime's overloads use)
//  3. every line is indented by its brace depth (the lowered lambdas arrive with the indentation of the statement that held them)
static std::string prettyCpp(const std::string &s) {
	auto idStart = [](char c) { return isalpha((unsigned char)c) || c == '_'; };
	auto idChar = [](char c) { return isalnum((unsigned char)c) || c == '_'; };
	// identifier tokens outside literals and comments; onId(a, b) gets the span of each
	auto scan = [&](const std::function<void(size_t, size_t)> &onId) {
		for (size_t i = 0; i < s.size();) {
			char c = s[i];
			if (c == '"' || c == '\'') { i = skipLit(s, i); continue; }
			if (c == '/' && i + 1 < s.size() && s[i + 1] == '/') { size_t e = s.find('\n', i); i = e == std::string::npos ? s.size() : e; continue; }
			if (isdigit((unsigned char)c)) { while (i < s.size() && (idChar(s[i]) || s[i] == '.')) i++; continue; } // a number (`0x1p+0`, `1LL`): one token, never a name
			if (idStart(c)) { size_t e = i; while (e < s.size() && idChar(s[e])) e++; onId(i, e); i = e; continue; }
			i++;
		}
	};
	std::set<std::string> all;
	scan([&](size_t a, size_t b) { all.insert(s.substr(a, b - a)); });
	std::map<std::string, std::string> ren;
	for (const std::string &t : all)
		if (t.size() > 2 && t.compare(0, 2, "v_") == 0 && !all.count(t.substr(2) + "_")) ren[t] = t.substr(2) + "_";
	std::string out;
	out.reserve(s.size());
	size_t last = 0;
	scan([&](size_t a, size_t b) {
		std::string t = s.substr(a, b - a), rep;
		auto it = ren.find(t);
		size_t end = b;
		if (it != ren.end()) rep = it->second;
		else if (t == "long" && s.compare(b, 5, " long") == 0 && !(b + 5 < s.size() && idChar(s[b + 5])) && !(a >= 9 && s.compare(a - 9, 9, "unsigned ") == 0)) { rep = "ys::i64"; end = b + 5; }
		if (rep.empty()) return;
		out.append(s, last, a - last);
		out += rep;
		last = end;
	});
	out.append(s, last, std::string::npos);
	// indentation by brace depth
	std::string res;
	res.reserve(out.size() + out.size() / 8);
	int depth = 0;
	for (size_t i = 0; i < out.size();) {
		size_t e = out.find('\n', i);
		if (e == std::string::npos) e = out.size();
		std::string body = out.substr(i, e - i);
		i = e + 1;
		size_t f = body.find_first_not_of(" \t");
		if (f == std::string::npos) { res += "\n"; continue; }
		body.erase(0, f);
		int d = 0, lead = 0;
		bool seenOther = false;
		for (size_t k = 0; k < body.size(); k++) {
			char c = body[k];
			if (c == '"' || c == '\'') { k = skipLit(body, k) - 1; seenOther = true; continue; }
			if (c == '/' && k + 1 < body.size() && body[k + 1] == '/') break;
			if (c == '{') { d++; seenOther = true; }
			else if (c == '}') { d--; if (!seenOther) lead++; }
			else if (c != ' ') seenOther = true;
		}
		int ind = body[0] == '#' ? 0 : std::max(0, depth - lead);
		res.append((size_t)ind * 4, ' ');
		res += body;
		res += "\n";
		depth = std::max(0, depth + d);
	}
	return res;
}


// ======================================================================================================= native tasks
// spawn, Task / Channel / Mutex / Atomic methods, select, sleep / yield (docs/concurrency.md, "Native tasks"). The values a task holds are copied when they cross: the closure of a
// task is built from init-captures (a copy of each scalar, string and flat list), a handle (Channel, Mutex, Atomic, Task) is shared.
bool Emitter::concCallEmit(CallExpr *c, Em &out) {
	if (c->callee) return false;
	std::string n = c->name;
	std::vector<Expr *> cargsAll = c->args;
	std::string prioArg = "-1";
	const bool isThread = n == "__thread_block";
	if (n == "__spawn_at" || n == "__spawn_block_at") { // `spawn ... at high`: the level is the first argument (a number)
		if (c->args.empty() || c->args[0]->type != ExprType::NUMBER) unsup("a task level that is not written as low, normal or high", c->line, c->col);
		prioArg = std::to_string((int)static_cast<NumberExpr *>(c->args[0])->val);
		cargsAll.erase(cargsAll.begin());
		n = n.substr(0, n.size() - 3);
	}
	if (isThread) n = "__spawn_block";
	const bool isDetached = n == "__spawn_detached" || n == "__spawn_block_detached";
	if (isDetached) n = n == "__spawn_detached" ? "__spawn" : "__spawn_block";
	bool spawnC = n == "__spawn" || n == "__spawn_block";
	bool ctor = (n == "Channel" || n == "Mutex" || n == "RwLock" || n == "Atomic") && c->sty && c->sty->k == TK::Class;
	bool glob = (n == "sleep" || n == "yield" || n == "current_task") && c->res && c->res->kind == Resolved::Builtin;
	bool sel = n == "__select_new";
	if (!spawnC && !ctor && !glob && !sel) return false;
	if (!kNativeTasks) unsup("concurrency (Task, Channel, Mutex, Atomic, spawn, select) is VM-only on this platform: native tasks need Linux x86-64", c->line, c->col);
	gUsesConc = true;
	const std::string L = loc(c);
	if (glob) {
		if (n == "yield") { out = Em{"ys::tk::yield_(" + L + ")", K::N}; return true; }
		if (n == "sleep") {
			Em a = ex(c->args.at(0));
			if (a.big || !(a.k == K::I || a.k == K::F)) unsup("sleep with this argument", c->line, c->col);
			out = Em{"ys::tk::sleep_s((double)(" + a.c + "), " + L + ")", K::N};
			return true;
		}
		unsup("current_task() as a value (only `current_task().id` and `.name` are native)", c->line, c->col);
	}
	if (sel) {
		bool hasElse = c->args.size() > 0 && c->args[0]->type == ExprType::BOOL && static_cast<BoolExpr *>(c->args[0])->value;
		Expr *af = c->args.size() > 1 ? c->args[1] : nullptr;
		std::string after = "0", has = "false";
		if (af && af->sty && af->sty->k != TK::None) {
			Em a = ex(af);
			if (a.big || !(a.k == K::I || a.k == K::F)) unsup("select after with this argument", c->line, c->col);
			after = "(double)(" + a.c + ")";
			has = "true";
		}
		out = Em{std::string("ys::tk::Select(") + (hasElse ? "true" : "false") + ", " + has + ", " + after + ")", K::HD, false, c->sty};
		return true;
	}
	if (ctor) {
		if (kindOf(c->sty) != K::HD) unsup("a " + c->name + " of this element type (native tasks hold int, float, bool, str and flat lists of them)", c->line, c->col);
		std::vector<Expr *> args = c->args;
		if (!args.empty() && args[0]->type == ExprType::STRING && static_cast<StringExpr *>(args[0])->val.compare(0, 3, "\x01T:") == 0) args.erase(args.begin());
		TypeP et = c->sty->args[0];
		std::string T = cppT(c->sty);
		if (n == "Channel") {
			std::string cap = "0";
			if (!args.empty()) { Em a = ex(args[0]); if (a.big || a.k != K::I) unsup("a channel capacity of this type", c->line, c->col); cap = a.c; }
			out = Em{T + "(" + cap + ", " + L + ")", K::HD, false, c->sty};
		} else {
			Em a = ex(args.at(0));
			if (a.big) unsup("a " + n + " holding a big int", c->line, c->col);
			std::string v = a.c;
			if (kindOf(et) == K::F && a.k == K::I) v = "(double)(" + v + ")";
			out = Em{T + "(" + v + ")", K::HD, false, c->sty};
		}
		return true;
	}
	// spawn
	TypeP tt = c->sty;
	if (isDetached) { // no handle: the checker typed it `None`, the task's own result type does not matter
		gDetachedSpawn = true;
		struct Reset { ~Reset() { gDetachedSpawn = false; } } reset_;
		const std::string tailD = ", " + prioArg;
		if (n == "__spawn_block") {
			auto *lam = static_cast<LambdaExpr *>(cargsAll.at(0));
			bool saved = spawnLam;
			spawnLam = true;
			Em f = ex(lam);
			spawnLam = saved;
			out = Em{"[&]() { ys::tk::spawn_detached(" + f.c + ", " + L + tailD + "); }()", K::N};
			return true;
		}
		return spawnNamedEmit(c->spawnInner, c->sty, "ys::tk::Unit", c->line, c->col, L, tailD, out);
	}
	if (!tt || tt->k != TK::Class || kindOf(tt) != K::HD) unsup("spawn of a task whose result type is not held natively (int, float, bool, str, flat lists of them, None)", c->line, c->col);
	std::string R = concElem(tt->args[0], true);
	const std::string spawnTail = ", " + prioArg + (isThread ? ", true" : "");
	if (n == "__spawn_block") {
		auto *lam = static_cast<LambdaExpr *>(cargsAll.at(0));
		bool retRef = false;
		visitStmts(lam->body, [&](Stmt *st) { if (st->type == StmtType::RETURN) { Expr *rv = static_cast<ReturnStmt *>(st)->value; if (rv && rv->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(rv)->mode == CopyMode::REF) retRef = true; } }, [](Expr *) {});
		if (retRef) { // a task cannot return a reference: TransferError when the task runs, raised in the joiner
			out = Em{"ys::tk::spawn<" + R + ">([]() -> " + (R == "ys::tk::Unit" ? std::string("void") : R) + " { ys::raise(\"TransferError\", " + quote("a task cannot return a reference: the variable belongs to the task and dies with it (return the value, not '@')") + ", " + L + "); }, " + L + spawnTail + ")", K::HD, false, c->sty};
			return true;
		}
		bool saved = spawnLam;
		spawnLam = true;
		Em f = ex(lam);
		spawnLam = saved;
		out = Em{"ys::tk::spawn<" + R + ">(" + f.c + ", " + L + spawnTail + ")", K::HD, false, c->sty};
		return true;
	}
	CallExpr *in = c->spawnInner;
	return spawnNamedEmit(in, c->sty, R, c->line, c->col, L, spawnTail, out);
}

// `spawn f(args)` / `Thread.start(f, args)` of a named function: the call is emitted from the checked copy, inside the task
bool Emitter::spawnNamedEmit(CallExpr *in, TypeP styT, const std::string &R, int line, int col, const std::string &L, const std::string &spawnTail, Em &out) {
	if (!in) unsup("spawn of a function value (only `spawn name(args)` of a named function is native)", line, col);
	if (find(in->name)) unsup("spawn of a function value held in a variable (only `spawn name(args)` of a named function is native)", line, col);
	std::vector<Em> ev;
	std::vector<Expr *> srcs;
	for (Expr *a : in->args) {
		Expr *a0 = a;
		if (a0->type == ExprType::BINARY && static_cast<BinExpr *>(a0)->op == TokenType::COLON) unsup("spawn with a named argument", line, col);
		while (a0->type == ExprType::OWNERSHIP) a0 = static_cast<OwnershipExpr *>(a0)->expr;
		Sink sk;
		sk.name = "spawn";
		sk.line = line;
		sk.col = col;
		K ak = kindOf(a0->sty);
		Em e;
		if (ak == K::G) { auto *dx = new OwnershipExpr(CopyMode::DEEP, a0); dx->sty = a0->sty; dx->line = a0->line; dx->col = a0->col; e = ex(dx); } // a list of lists / strings: the task gets a deep copy
		else e = concHeldKind(ak) ? Em{convE(a0, ak, sk, a0->sty), ak, false, a0->sty} : ex(a0);
		if (e.big || !concCopiedKind(e.k)) unsup("spawn with an argument of type " + (a0->sty ? a0->sty->str() : std::string("?")) + " (native tasks take int, float, bool, str, flat lists of them and handles)", line, col);
		ev.push_back(e);
		srcs.push_back(a0);
	}
	std::string caps;
	push();
	auto *syn = new CallExpr(*in);
	syn->args.clear();
	for (size_t i = 0; i < ev.size(); i++) {
		std::string pn = "sp" + std::to_string(++uniq);
		caps += (caps.empty() ? "" : ", ") + pn + " = " + ev[i].c;
		VarInfo v;
		v.cpp = pn;
		v.k = ev[i].k;
		v.ty = srcs[i]->sty;
		v.locked = true;
		std::string vn = "__spawn_arg" + std::to_string(i);
		scopes.back()[vn] = v;
		auto *ve = new VarExpr(vn);
		ve->sty = srcs[i]->sty;
		ve->line = srcs[i]->line;
		ve->col = srcs[i]->col;
		syn->args.push_back(ve);
	}
	syn->modes.assign(syn->args.size(), CopyMode::SHALLOW);
	Em r = callExpr(syn);
	pop();
	std::string body = kindOf(in->sty) == K::N ? r.c + ";" : "return " + r.c + ";";
	if (gDetachedSpawn) out = Em{"[&]() { ys::tk::spawn_detached([" + caps + "]() mutable { " + body + " }, " + L + spawnTail + "); }()", K::N};
	else out = Em{"ys::tk::spawn<" + R + ">([" + caps + "]() mutable { " + body + " }, " + L + spawnTail + ")", K::HD, false, styT};
	return true;
}

static std::string concNamed(Emitter *, MethodCallExpr *m, const char *name, Expr *&val) { // `timeout: 0.5` among the arguments
	val = nullptr;
	std::string rest;
	for (Expr *a : m->args)
		if (a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON && static_cast<BinExpr *>(a)->left->type == ExprType::STRING && static_cast<StringExpr *>(static_cast<BinExpr *>(a)->left)->val == name) val = static_cast<BinExpr *>(a)->right;
	return rest;
}

// `Task.each(items, f)`, `Task.map(items, f)`, `Task.fold(items, init, f, combine)` and `Thread.start(f, args)`: the receiver is the built-in class
bool Emitter::concStaticEmit(MethodCallExpr *m, Em &out) {
	if (!kNativeTasks) unsup("concurrency (Task, Thread) is VM-only on this platform: native tasks need Linux x86-64", m->line, m->col);
	gUsesConc = true;
	const std::string L = loc(m);
	const std::string cls = static_cast<VarExpr *>(m->object)->name;
	if (cls == "Thread") {
		TypeP tt = m->sty;
		if (!tt || tt->k != TK::Class || kindOf(tt) != K::HD || !m->spawnInner) unsup("Thread.start of a function value (only `Thread.start(name, args)` of a named function is native)", m->line, m->col);
		return spawnNamedEmit(m->spawnInner, tt, concElem(tt->args[0], true), m->line, m->col, L, ", -1, true", out);
	}
	std::vector<Expr *> a;
	for (Expr *x : m->args) if (!(x->type == ExprType::BINARY && static_cast<BinExpr *>(x)->op == TokenType::COLON)) a.push_back(x);
	const std::string &mn = m->method;
	if (a.size() != (mn == "fold" ? 4u : 2u)) unsup("Task." + mn + " with these arguments", m->line, m->col);
	TypeP it = a[0]->sty;
	K ik = it ? kindOf(it) : K::X;
	if (!it || it->k != TK::List || !(ik == K::LI || ik == K::LF || ik == K::LB)) unsup("Task." + mn + " over a collection that is not a list of int, float or bool (native tasks hold flat lists of those)", m->line, m->col);
	Em items = ex(a[0]);
	if (items.big) unsup("Task." + mn + " over big ints", m->line, m->col);
	std::string V = elemCpp(ik);
	std::vector<std::string> fs;
	bool pure = true; // every function given is a lambda with an empty capture list: it keeps no state of its own, so the chunks of a parallel run may each hold a copy
	for (size_t i = 1; i < a.size(); i++)
		if (!(mn == "fold" && i == 1)) {
			fs.push_back(ex(a[i]).c);
			pure = pure && a[i]->type == ExprType::LAMBDA && static_cast<LambdaExpr *>(a[i])->captures.empty();
		}
	const std::string pr = pure ? ", true" : "";
	if (mn == "each") { out = Em{"ys::tk::task_each(" + items.c + ", " + fs[0] + pr + ")", K::N, false, m->sty}; return true; }
	K rk = kindOf(m->sty);
	if (mn == "map") {
		if (!(rk == K::LI || rk == K::LF || rk == K::LB)) unsup("Task.map giving a list of this element type (native tasks hold flat lists of int, float and bool)", m->line, m->col);
		out = Em{std::string("ys::tk::task_map<") + elemCpp(rk) + ">(" + items.c + ", " + fs[0] + pr + ")", rk, false, m->sty};
		return true;
	}
	if (!(rk == K::I || rk == K::F || rk == K::B || rk == K::S) || bigT(m->sty)) unsup("Task.fold with an accumulator of this type", m->line, m->col);
	if (!a[1]->sty) a[1]->sty = m->sty; // a literal given for the generic accumulator keeps no type of its own
	Em init = ex(a[1]);
	std::string iv = init.c;
	if (rk == K::F && init.k == K::I) iv = "(double)(" + iv + ")";
	out = Em{"ys::tk::task_fold<" + cppT(m->sty) + ">(" + items.c + ", " + iv + ", " + fs[0] + ", " + fs[1] + pr + ")", rk, false, m->sty};
	return true;
}

bool Emitter::concMethodEmit(MethodCallExpr *m, Em &out) {
	if (m->object->type == ExprType::VAR && !m->object->sty && (static_cast<VarExpr *>(m->object)->name == "Task" || static_cast<VarExpr *>(m->object)->name == "Thread") && !find(static_cast<VarExpr *>(m->object)->name) && m->sty && (m->method == "each" || m->method == "map" || m->method == "fold" || m->method == "start"))
		return concStaticEmit(m, out);
	TypeP ot = m->object->sty;
	if (!ot || ot->k != TK::Class || !(tkName(ot->name) || ot->name == "channel" || ot->name == "mutex" || ot->name == "rwlock" || ot->name == "atomic" || ot->name == "selecth")) return false;
	if (!kNativeTasks) unsup("concurrency (Task, Channel, Mutex, Atomic, spawn, select) is VM-only on this platform: native tasks need Linux x86-64", m->line, m->col);
	if (kindOf(ot) != K::HD) unsup("a " + ot->str() + " whose element type native tasks cannot hold (int, float, bool, str and flat lists of them)", m->line, m->col);
	gUsesConc = true;
	const std::string L = loc(m), &mn = m->method;
	Expr *timeout = nullptr;
	concNamed(this, m, "timeout", timeout);
	std::vector<Expr *> pos;
	for (Expr *a : m->args)
		if (!(a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON)) pos.push_back(a);
		else if (a != nullptr && !timeout) unsup("a named argument of " + mn, m->line, m->col);
	auto valueOf = [&](Expr *a, TypeP want) -> std::string {
		TypeP w = want ? want : a->sty;
		K wk = kindOf(w);
		if (!concHeldKind(wk) || (wk == K::I && bigT(w))) unsup("a value of type " + (a->sty ? a->sty->str() : std::string("?")) + " given to " + ot->name + "." + mn, m->line, m->col);
		Sink sk;
		sk.name = ot->name + "." + mn;
		sk.line = m->line;
		sk.col = m->col;
		return convE(a, wk, sk, w);
	};
	auto secs = [&](Expr *t) {
		Em e = ex(t);
		if (e.big || !(e.k == K::I || e.k == K::F)) unsup("a timeout of this type", m->line, m->col);
		return "(double)(" + e.c + ")";
	};
	K rk = m->sty ? kindOf(m->sty) : K::N;
	auto res = [&](const std::string &c, K k) { out = Em{c, k, false, m->sty}; return true; };
	auto elemT = [&](TypeP t) { return t->args.empty() ? std::string() : cppT(t->args[0]); };
	if (ot->name == "selecth") {
		const std::string sv = ex(m->object).c;
		if (mn == "recv" && pos.size() == 1) {
			TypeP ct = pos[0]->sty;
			if (!ct || ct->k != TK::Class || ct->name != "channel" || kindOf(ct) != K::HD) unsup("a select case on this channel", m->line, m->col);
			Em c = ex(pos[0]);
			selElems[sv].push_back(ct->args[0]);
			return res(sv + ".recv<" + elemT(ct) + ">(" + c.c + ")", K::N);
		}
		if (mn == "send" && pos.size() == 2) {
			TypeP ct = pos[0]->sty;
			if (!ct || ct->k != TK::Class || ct->name != "channel" || kindOf(ct) != K::HD) unsup("a select case on this channel", m->line, m->col);
			Em c = ex(pos[0]);
			selElems[sv].push_back(ct->args[0]);
			return res(sv + ".send<" + elemT(ct) + ">(" + c.c + ", " + valueOf(pos[1], ct->args[0]) + ")", K::N);
		}
		if (mn == "wait" && pos.empty()) return res("(long long)" + sv + ".wait(" + L + ")", K::I);
		if (mn == "value" && pos.size() == 1 && pos[0]->type == ExprType::NUMBER) {
			size_t i = (size_t)static_cast<NumberExpr *>(pos[0])->val;
			auto it = selElems.find(sv);
			if (it == selElems.end() || i >= it->second.size()) unsup("select value", m->line, m->col);
			return res(sv + ".value<" + cppT(it->second[i]) + ">(" + std::to_string(i) + ")", kindOf(it->second[i]));
		}
		unsup("select method " + mn, m->line, m->col);
	}
	Em r = ex(m->object);
	if (tkName(ot->name)) {
		if (mn == "join" && pos.empty()) return res(r.c + ".join(" + L + ")", ot->args.empty() || ot->args[0]->k == TK::Any || ot->args[0]->k == TK::None ? K::N : rk);
		if (mn == "done" && pos.empty()) return res(r.c + ".done()", K::B);
		if (mn == "cancel" && pos.empty()) return res(r.c + ".cancel()", K::N);
		if (mn == "cancelled" && pos.empty()) return res(r.c + ".cancelled()", K::B);
		if (mn == "timed_out" && pos.empty()) return res(r.c + ".timed_out()", K::B);
		if (mn == "cancel_after" && pos.size() == 1) {
			if (pos[0]->sty && pos[0]->sty->k == TK::None) return res(r.c + ".cancel_after(0, " + L + ")", K::N);
			return res(r.c + ".cancel_after(" + secs(pos[0]) + ", " + L + ")", K::N);
		}
		unsup("Task." + mn, m->line, m->col);
	}
	if (ot->name == "channel") {
		TypeP el = ot->args[0];
		if (mn == "send" && pos.size() == 1) {
			if (timeout) return res(r.c + ".send_t(" + valueOf(pos[0], el) + ", " + secs(timeout) + ", " + L + ")", K::N);
			return res(r.c + ".send(" + valueOf(pos[0], el) + ", " + L + ")", K::N);
		}
		if (mn == "recv" && pos.empty()) {
			if (timeout) return res(r.c + ".recv_t(" + secs(timeout) + ", " + L + ")", rk);
			return res(r.c + ".recv(" + L + ")", rk);
		}
		if (mn == "try_send" && pos.size() == 1) return res(r.c + ".try_send(" + valueOf(pos[0], el) + ", " + L + ")", K::B);
		if (mn == "try_recv" && pos.empty()) {
			if (rk != K::P) unsup("try_recv of a channel of this element type", m->line, m->col);
			return res(r.c + ".try_recv()", K::P);
		}
		if (mn == "close" && pos.empty()) return res(r.c + ".close()", K::N);
		if (mn == "is_closed" && pos.empty()) return res(r.c + ".is_closed()", K::B);
		if (mn == "len" && pos.empty()) return res(r.c + ".len()", K::I);
		if (mn == "capacity" && pos.empty()) return res(r.c + ".capacity()", K::I);
		unsup("Channel." + mn, m->line, m->col);
	}
	if (ot->name == "mutex") {
		if (mn == "lock" && pos.empty()) return res("ys::tk::lock_copy(" + r.c + ", " + L + ")", rk);
		unsup("Mutex." + mn, m->line, m->col);
	}
	if (ot->name == "rwlock") {
		if (mn == "read" && pos.empty()) return res("ys::tk::read_copy(" + r.c + ", " + L + ")", rk);
		if (mn == "write" && pos.empty()) return res("ys::tk::write_copy(" + r.c + ", " + L + ")", rk);
		unsup("RwLock." + mn + " (a result that is `T | None` is not native; use read() / write())", m->line, m->col);
	}
	// atomic
	TypeP el = ot->args[0];
	if ((mn == "load") && pos.empty()) return res(r.c + ".load()", rk);
	if ((mn == "store" || mn == "exchange" || mn == "wrapping_add" || mn == "wrapping_sub") && pos.size() == 1) return res(r.c + "." + mn + "(" + valueOf(pos[0], el) + ")", mn == "store" ? K::N : rk);
	if ((mn == "add" || mn == "sub" || mn == "fetch_add" || mn == "fetch_sub") && pos.size() == 1) return res(r.c + "." + mn + "(" + valueOf(pos[0], el) + ", " + L + ")", rk);
	if (mn == "compare_exchange" && pos.size() == 2) return res(r.c + ".compare_exchange(" + valueOf(pos[0], el) + ", " + valueOf(pos[1], el) + ")", K::B);
	unsup("Atomic." + mn, m->line, m->col);
	return false;
}

// `t.id`, `t.name`, `current_task().name`
bool Emitter::concGetEmit(GetExpr *g, Em &out) {
	if (g->object->type == ExprType::CALL && !static_cast<CallExpr *>(g->object)->callee && static_cast<CallExpr *>(g->object)->name == "current_task" && static_cast<CallExpr *>(g->object)->res && static_cast<CallExpr *>(g->object)->res->kind == Resolved::Builtin) {
		if (!kNativeTasks) unsup("concurrency is VM-only on this platform: native tasks need Linux x86-64", g->line, g->col);
		gUsesConc = true;
		if (g->name == "name") { out = Em{"ys::tk::current_name()", K::S, false, g->sty}; return true; }
		if (g->name == "id") { out = Em{"ys::tk::current_id()", K::I, false, g->sty}; return true; }
		unsup("current_task()." + g->name, g->line, g->col);
	}
	TypeP ot = g->object->sty;
	if (!ot || ot->k != TK::Class || !tkName(ot->name)) return false;
	if (kindOf(ot) != K::HD) unsup("a Task whose result type native tasks cannot hold", g->line, g->col);
	gUsesConc = true;
	Em r = ex(g->object);
	if (g->name == "name") { out = Em{r.c + ".name()", K::S, false, g->sty}; return true; }
	if (g->name == "id") { out = Em{r.c + ".id()", K::I, false, g->sty}; return true; }
	unsup("Task." + g->name, g->line, g->col);
	return false;
}

// `let n = m.lock()`: the guard is held to the end of the scope and n is a reference to the value; `let x = __select_new(...)`: the select object
bool Emitter::concLetEmit(LetStmt *l, std::string &out, bool global) {
	if (!l->value || !l->sty) return false;
	if (l->value->type == ExprType::CALL && !static_cast<CallExpr *>(l->value)->callee && static_cast<CallExpr *>(l->value)->name == "__select_new") {
		Em e = ex(l->value);
		VarInfo &vi = declare(l->name, K::HD, true, l->line, l->col, l->sty);
		out += ind(1) + "ys::tk::Select " + vi.cpp + " = " + e.c + ";\n";
		return true;
	}
	if (l->value->type == ExprType::METHOD_CALL) {
		auto *m = static_cast<MethodCallExpr *>(l->value);
		const bool rwG = (m->method == "read" || m->method == "write") && m->args.empty() && m->object->sty && m->object->sty->k == TK::Class && m->object->sty->name == "rwlock";
		if (rwG) {
			if (!kNativeTasks) unsup("concurrency is VM-only on this platform: native tasks need Linux x86-64", l->line, l->col);
			if (global) unsup("a lock guard in a global variable", l->line, l->col);
			TypeP vt = m->object->sty->args.empty() ? nullptr : m->object->sty->args[0];
			K k = kindOf(vt);
			if (kindOf(m->object->sty) != K::HD || !(k == K::I || k == K::F || k == K::B || k == K::S || k == K::LI || k == K::LF || k == K::LB)) unsup("a lock guard of this value type", l->line, l->col);
			gUsesConc = true;
			const bool wr = m->method == "write";
			Em r = ex(m->object);
			VarInfo &vi = declare(l->name, k, false, l->line, l->col, vt);
			vi.aliasOk = true;
			vi.viaRef = true;
			vi.locked = true;
			std::string g = "g_" + vi.cpp;
			out += ind(1) + std::string("ys::tk::") + (wr ? "WriteGuard<" : "ReadGuard<") + cppT(vt) + "> " + g + "(" + r.c + ", " + loc(m) + ");\n";
			out += ind(1) + (wr && !l->isConst ? "" : "const ") + cppT(vt) + " &" + vi.cpp + " = " + g + ".ref();\n";
			return true;
		}
		if (m->method == "lock" && m->args.empty() && m->object->sty && m->object->sty->k == TK::Class && m->object->sty->name == "mutex") {
			if (!kNativeTasks) unsup("concurrency is VM-only on this platform: native tasks need Linux x86-64", l->line, l->col);
			if (global) unsup("a mutex guard in a global variable", l->line, l->col);
			TypeP vt = m->object->sty->args.empty() ? nullptr : m->object->sty->args[0];
			K k = kindOf(vt);
			if (kindOf(m->object->sty) != K::HD || !(k == K::I || k == K::F || k == K::B || k == K::S || k == K::LI || k == K::LF || k == K::LB)) unsup("a lock guard of this value type", l->line, l->col);
			gUsesConc = true;
			Em r = ex(m->object);
			VarInfo &vi = declare(l->name, k, false, l->line, l->col, vt);
			vi.aliasOk = true;
			vi.viaRef = true;
			vi.locked = true;
			std::string g = "g_" + vi.cpp;
			out += ind(1) + "ys::tk::Guard<" + cppT(vt) + "> " + g + "(" + r.c + ", " + loc(m) + ");\n";
			out += ind(1) + (l->isConst ? "const " : "") + cppT(vt) + " &" + vi.cpp + " = " + g + ".ref();\n";
			return true;
		}
	}
	return false;
}

void strictSetTaskFlags(const std::string &flags, bool usesSpawn) { gTaskFlags = flags; gSpawnTicks = usesSpawn && kNativeTasks; }
bool strictEmitCpp(const std::vector<Stmt *> &program, const std::string &scriptName, std::string &cpp, std::string &why) {
	gUsesConc = false;
	Emitter em;
	try {
		if (!em.run(program, scriptName, cpp)) return false;
		if (getenv("YMM_GNU_STMT_EXPR")) { // benchmark baseline: the GCC statement expressions the emitter used to write
			std::string g;
			for (char c : cpp) { if (c == '\001') g += "({"; else g += c; }
			cpp = g;
		} else cpp = lowerStmtExprs(cpp);
		if (gPrettyCpp) cpp = prettyCpp(cpp);
		return true;
	} catch (const Unsup &u) {
		why = u.what + " at " + std::to_string(u.line) + ":" + std::to_string(u.col);
		return false;
	}
}

// ---------------------------------------------------------------------------------------------- FFI (docs/ffi.md)
// An `extern` block was parsed into ordinary statements (src/parser_extern.cpp): a `let __ffib_N := __ffi_bind(H, "key")` per function and a function whose
// body is the generated `__ffi_call`. Native code does not run those: the let becomes "load the library and find the symbol, now" (the same ImportError as the VM,
// raised at the same point of the program) and the function body becomes a direct call through the resolved pointer.
static std::string ffiCType(const ffi::Type &t) {
	if (t.ref) return std::string(t.k == ffi::K::Bool ? "bool" : t.k == ffi::K::Ptr ? "void *" : ffi::cTypeName(t.fw)) + " *";
	switch (t.k) {
	case ffi::K::Void: return "void";
	case ffi::K::Fixed: return ffi::cTypeName(t.fw);
	case ffi::K::Bool: return "bool";
	case ffi::K::Str: return "const char *";
	case ffi::K::OwnedStr: return "char *";
	default: return "void *"; // Ptr
	}
}
// what the native backend can call directly; anything else (structs, callbacks, buffers, lists, varargs) runs in the VM (`ymm file.ymm`)
static bool ffiNative(const ffi::Sig &s, std::string &why) {
	if (!s.problems.empty()) { why = s.problems[0].msg; return false; }
	if (s.varargs) { why = "a variadic extern function"; return false; }
	auto ok = [&](const ffi::Type &t, bool res) {
		if (t.ref) return t.k == ffi::K::Fixed || t.k == ffi::K::Bool || (t.k == ffi::K::Ptr && !t.nullable);
		switch (t.k) {
		case ffi::K::Fixed: case ffi::K::Bool: return true;
		case ffi::K::Str: return true;
		case ffi::K::OwnedStr: return res;
		case ffi::K::Ptr: return !t.nullable;
		case ffi::K::Void: return res;
		default: return false;
		}
	};
	for (auto &p : s.params)
		if (!ok(p.second, false)) { why = "the parameter '" + p.first + "' of type " + p.second.text; return false; }
	if (!ok(s.ret, true)) { why = "the result type " + s.ret.text; return false; }
	return true;
}
void Emitter::ffiPrepare(const std::vector<Stmt *> &prog) {
	for (Stmt *st : prog) {
		if (!st) continue;
		if (st->type == StmtType::FUNC && !static_cast<FuncStmt *>(st)->ffiKey.empty()) static_cast<FuncStmt *>(st)->body.clear();
		if (st->type != StmtType::CLASS) continue;
		auto *c = static_cast<ClassStmt *>(st);
		if (!c->ffiKey.empty()) unsup("an extern struct (the VM passes structs through libffi; native support is not built yet)", c->line, c->col);
		for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody})
			for (Stmt *m : *body)
				if (m->type == StmtType::FUNC && !static_cast<FuncStmt *>(m)->ffiKey.empty()) static_cast<FuncStmt *>(m)->body.clear();
	}
}
void Emitter::ffiTop(LetStmt *l) {
	if (l->name.compare(0, 7, "__ffis_") == 0) unsup("an extern struct (the VM passes structs through libffi; native support is not built yet)", l->line, l->col);
	auto *call = l->value && l->value->type == ExprType::CALL ? static_cast<CallExpr *>(l->value) : nullptr;
	if (!call || call->args.size() != 2 || call->args[1]->type != ExprType::STRING) unsup("an extern declaration of this shape", l->line, l->col);
	const std::string &key = static_cast<StringExpr *>(call->args[1])->val;
	ffi::Sig sig;
	ffi::parseKey(key, sig);
	std::string why;
	if (!ffiNative(sig, why)) unsup("extern " + sig.symbol + "(): " + why + " is not called directly by the native backend (the VM supports it)", l->line, l->col);
	uint64_t h = ffi::keyHash(key);
	std::string libs;
	for (auto &n : sig.libs) libs += (libs.empty() ? "" : ", ") + quote(n);
	std::string where = std::to_string(l->line) + ", " + std::to_string(l->col);
	if (sig.symbol.empty()) { // an empty block: the library is all it loads
		top += "    ys::ffi_rt::resolve({" + libs + "}, \"\", " + where + ");\n";
		return;
	}
	if (!ffiDeclared.insert(h).second) { // the same declaration again: resolved again (a missing symbol raises there too)
		top += "    ys::ffi_rt::resolve({" + libs + "}, " + quote(sig.symbol) + ", " + where + ");\n";
		return;
	}
	std::string ps;
	for (size_t i = 0; i < sig.params.size(); i++) ps += (i ? ", " : "") + ffiCType(sig.params[i].second);
	std::string id = std::to_string(h);
	protos += "static " + ffiCType(sig.ret) + " (*ffi_fp_" + id + ")(" + (ps.empty() ? "void" : ps) + ") = nullptr;\nstatic void *ffi_fr_" + id + " = nullptr;\n";
	top += "    ffi_fp_" + id + " = (decltype(ffi_fp_" + id + "))ys::ffi_rt::resolve({" + libs + "}, " + quote(sig.symbol) + ", " + where + ");\n";
	if (sig.ret.k == ffi::K::OwnedStr)
		top += "    ffi_fr_" + id + " = ys::ffi_rt::free_fn({" + libs + "}, " + quote(sig.freeName.empty() ? "free" : sig.freeName) + ", " + where + ");\n";
}
std::string Emitter::ffiBody(FuncStmt *f) {
	ffi::Sig sig;
	ffi::parseKey(f->ffiKey, sig);
	std::string why;
	if (!ffiNative(sig, why)) unsup("extern " + sig.symbol + "(): " + why + " is not called directly by the native backend (the VM supports it)", f->line, f->col);
	std::string id = std::to_string(ffi::keyHash(f->ffiKey)), where = std::to_string(f->line) + ", " + std::to_string(f->col), fn = quote(sig.symbol);
	std::string args;
	for (size_t i = 0; i < sig.params.size() && i < f->params.size(); i++) {
		const ffi::Type &t = sig.params[i].second;
		std::string v = "v_" + f->params[i].name, a;
		if (t.ref) a = t.k == ffi::K::Ptr ? "(void **)&" + v + ".v" : "&" + v;
		else if (t.k == ffi::K::Ptr) a = "(void *)" + v + ".v";
		else if (t.k == ffi::K::Str) {
			std::string conv = "ys::ffi_rt::cstr(" + std::string(t.nullable ? "*" : "") + v + ", " + fn + ", " + quote(sig.params[i].first) + ", " + where + ")";
			a = t.nullable ? "(" + v + " ? " + conv + " : nullptr)" : conv;
		} else a = v;
		args += (i ? ", " : "") + a;
	}
	std::string call = "ffi_fp_" + id + "(" + args + ")";
	std::string pre = sig.errnoMark ? "    ys::ffi_rt::errno_pre();\n" : "", post = sig.errnoMark ? "    ys::ffi_rt::errno_post();\n" : "";
	const ffi::Type &r = sig.ret;
	if (r.k == ffi::K::Void) return pre + "    " + call + ";\n" + post;
	std::string out = pre + "    auto _r = " + call + ";\n" + post;
	switch (r.k) {
	case ffi::K::Fixed: return out + "    return (" + fxCpp(r.fw) + ")_r;\n";
	case ffi::K::Bool: return out + "    return _r;\n";
	case ffi::K::Ptr: return out + "    return ys::fx::Ptr((uintptr_t)_r);\n";
	case ffi::K::Str: return out + "    return ys::ffi_rt::" + (r.nullable ? "str_opt(_r, " + fn + ", " + where + ")" : "str_result(_r, " + fn + ", " + quote(r.text) + ", " + where + ")") + ";\n";
	default: return out + "    return ys::ffi_rt::" + (r.nullable ? "owned_opt(_r, ffi_fr_" + id + ", " + fn + ", " + where + ")" : "owned_result(_r, ffi_fr_" + id + ", " + fn + ", " + quote(r.text) + ", " + where + ")") + ";\n";
	}
}
