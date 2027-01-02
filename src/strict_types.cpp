// Stage S2 of `#mode=strict`: the static type checker. Declarations, types, scopes and statements live here;
// expressions are in strict_expr.cpp and calls in strict_calls.cpp.
#include "ylang/features.hpp"
#include "installed_ymm.hpp"
#include "strict_internal.hpp"
#include "strict_generic.hpp"
#include "strict_walk.hpp"
#include "ylang/lexer.hpp"
#include "ylang/fixed_kinds.hpp"
#include "ylang/ffi.hpp"
#include "ylang/parser.hpp"
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>

// ------------------------------------------------------------------ reporting
Diagnostic &StrictTc::err(const char *kind, const std::string &title, int line, int col, const std::string &focus, const std::string &label) {
	static Diagnostic sink;
	if (!line)
		line = assignLine, col = assignCol;
	if (quiet) {
		quietErrs++;
		sink = Diagnostic();
		return sink;
	}
	if (inImported) { // inside an instance of an imported generic the positions are the module's: one message at the import says it
		if (importedMsg.empty()) { importedMsg = title; importedWhat = importedCur; }
		sink = Diagnostic();
		return sink;
	}
	Diagnostic d;
	d.kind = kind;
	d.title = title;
	if (lastConstWasGuard && std::string(kind) == "const-write") { // a write through a read guard: its own code and text
		lastConstWasGuard = false;
		d.kind = "read-guard-write";
		size_t at = d.title.find("is const (ConstError");
		if (at != std::string::npos)
			d.title.replace(at, 8, "is a read guard of a RwLock"); // "is const" -> "is a read guard of a RwLock"
		else
			d.title += " (a read guard of a RwLock: ConstError at run time)";
		d.helps.push_back("take the lock with write() to change the value; read() is for readers");
	}
	d.line = line;
	d.col = col;
	d.focus = focus;
	d.label = label;
	// one message per position and kind: a cascade reports once
	for (auto &o : out)
		if (o.line == line && o.col == col && o.kind == d.kind)
			return sink = Diagnostic();
	out.push_back(d);
	return out.back();
}
void StrictTc::mismatch(const std::string &what, TypeP got, TypeP want, Expr *at, const std::string &extra) {
	if (got->k == TK::Invalid || want->k == TK::Invalid)
		return;
	if (got->k == TK::Class && want->k == TK::Class && got != want) { // generics 4: Box[Circle] where Box[Shape] is wanted (or the other way): invariant, with the reasons and the ways out
		const GenInst *gi = gen::instOf(got->name), *wi = gen::instOf(want->name);
		if (gi && wi && gi->generic == wi->generic && gi->args.size() == wi->args.size()) {
			bool related = false;
			for (size_t i = 0; i < gi->args.size(); i++)
				related = related || (gi->args[i] != wi->args[i] && (strictAssignable(gi->args[i], wi->args[i]) || strictAssignable(wi->args[i], gi->args[i])));
			if (related) {
				err("generic-variance", "cannot " + what + ": found " + got->str() + ", expected " + want->str() + ": a generic class is invariant", at->line, at->col, "", got->str())
					.helps.push_back("`" + got->str() + "` and `" + want->str() + "` are different types (as `list[Circle]` is not a `list[Shape]`): the value can be changed through either name, and natively they are two classes. Make the value with the wanted type (`let b: " + want->str() + " = " + gi->generic + "(...)` takes the type argument from the declaration), or give the function a type parameter: `[S](b: " + gi->generic + "[S])` (a constraint such as `[S: Shape]` gives it the members it needs)");
				return;
			}
		}
	}
	Diagnostic &d = err("type-mismatch", "cannot " + what + ": found " + got->str() + ", expected " + want->str(), at->line, at->col, "", got->str());
	if (got->k == TK::Int && want->k == TK::BigInt)
		return;
	if (want->hasNone() == false && got->hasNone())
		d.helps.push_back("the value may be None: test `x is not None` first, or declare the target `" + want->str() + " | None`");
	else if (got->k == TK::Float && want->k == TK::Int)
		d.helps.push_back("a float never becomes an int by itself: write `int(x)` (truncates) or `Math.Floor(x)`");
	else if (got->k == TK::BigInt && (want->k == TK::Int || (want->k == TK::Union && std::any_of(want->args.begin(), want->args.end(), [](TypeP a) { return a->k == TK::Int; }) && std::none_of(want->args.begin(), want->args.end(), [](TypeP a) { return a->k == TK::BigInt; }))))
		d.helps.push_back("a bigint never becomes an int by itself, even when its value is small: write `int(x)` (it raises OverflowError when the value does not fit 64 bits)");
	else if (got->k == TK::Bool && want->isNum())
		d.helps.push_back("bool is not a number here: write `int(x)` or `1 if x else 0`");
	else if (got->k == TK::Json)
		d.helps.push_back("a json value must be narrowed first: `if v is int as n:` gives an int (`is dict as d`: dict[str, json], `is list as l`: list[json], `is str`, `is float`, `is bool`, `is None`); see docs/json-type.md");
	else if (want->k == TK::Enum && got->k != TK::Enum)
		d.helps.push_back("only a member of " + want->str() + " fits; get one from its name with `" + want->str() + ".value(\"NAME\")`, or from a number with `" + want->str() + ".value(" + want->str() + ".name(n))` (raises KeyError when n is not a member)");
	else if (want->k == TK::Enum)
		d.helps.push_back("members of different enums are different types; " + want->str() + " takes only its own members (and those of its parent enums)");
	else if (got->k == TK::Enum)
		d.helps.push_back("a " + got->str() + " member converts to " + strictEnumUnder(got)->str() + ", not to " + want->str());
	else if (!extra.empty())
		d.helps.push_back(extra);
	else
		d.helps.push_back("the only implicit conversion is int to float (and int to bigint)");
}

// ------------------------------------------------------------------ types
static TypeP plain(ValueType t) {
	switch (t) {
	case ValueType::INT: return tInt();
	case ValueType::FLOAT: return tFloat();
	case ValueType::STRING: return tStr();
	case ValueType::BOOL: return tBool();
	case ValueType::BIGINT: return tBigInt();
	case ValueType::NONE: return tNone();
	case ValueType::RANGE: return tRange();
	case ValueType::SLICE: return tSlice();
	case ValueType::BYTES: return tBytes();
	case ValueType::FILE: return tClass("file"); // S22: the handle FileStream.Open returns, writable as a type
	default: return nullptr;
	}
}
TypeP StrictTc::resolveSpec(const TypeSpec *s, ValueType base, bool havePlain, int line, int col, const std::string &what) {
	if (!s) {
		if (!havePlain)
			return tInvalid();
		if (TypeP p = plain(base))
			return p;
		if (base == ValueType::CLASS)
			return tClassObj(""); // a bare `class` as a parameter or result type: any class (LT8D)
		if (base == ValueType::INSTANCE)
			return tClass("object"); // `object()`: any class instance (members need `is C as v` first)
		if (base == ValueType::FUNCTION) {
			err("no-signature", "the type of " + what + " is a bare 'function': it has no signature", line, col, "", "function")
				.helps.push_back("write the signature: `function[(int) -> int]`");
			return tInvalid();
		}
		return tInvalid(); // NoType and bare collections are S0006 / S0007
	}
	if (!s->tvar.empty()) {
		if (!s->tbound) return tVar(s->tvar);
		if (!s->tbound->has.empty()) { // `[T: has __plus__]`
			int hl = line, hc = col;
			if (!s->tbound->className.empty()) std::sscanf(s->tbound->className.c_str(), "%d:%d", &hl, &hc); // the constraint's own position: the parameter and the result of one declaration report it once
			std::vector<std::pair<std::string, TypeP>> hm;
			for (auto &m : s->tbound->hasMethods) { // generics 6: `has size() -> int`
				std::vector<TypeP> ps;
				ps.reserve(m.params.size());
				for (auto &p : m.params) ps.push_back(resolveSpec(p.get(), ValueType::NOTYPE, false, hl, hc, "a parameter of `" + m.name + "` in the constraint of " + s->tvar));
				hm.push_back({m.name, tFunc(ps, resolveSpec(m.ret.get(), ValueType::NOTYPE, false, hl, hc, "the result of `" + m.name + "` in the constraint of " + s->tvar))});
			}
			for (auto &n : s->tbound->has)
				if (!hasOpKnown(n) && !isHasMethod(*s->tbound, n))
					err("generic-bound", "'" + n + "' in the constraint of " + s->tvar + " is not an operator method", hl, hc, n, "unknown operator method")
						.helps.push_back("the names are the operator methods of the language: __plus__, __minus__, __times__, __divide__, __int_divide__, __modulo__, __power__, __less__, __greater__, __less_eq__, __greater_eq__, __negative__, __bit_and__, __bit_or__, __bit_xor__, __bit_shl__, __bit_shr__");
			return tVarHas(s->tvar, s->tbound->has, hm);
		}
		TypeP b = resolveSpec(s->tbound.get(), ValueType::NOTYPE, false, line, col, "the constraint of " + s->tvar);
		if (b->k == TK::Invalid) return tVar(s->tvar);
		if (!s->tbound->excluded.empty()) { // generics 7: `Number and not float`: the excluded members are not allowed
			std::vector<TypeP> keep;
			for (TypeP m : b->k == TK::Union ? b->args : std::vector<TypeP>{b}) {
				bool out = false;
				for (auto &ex : s->tbound->excluded) {
					TypeP et = resolveSpec(ex.get(), ValueType::NOTYPE, false, line, col, "the excluded type of " + s->tvar);
					out = out || (et->k != TK::Invalid && strictExcludedBy(m, et));
				}
				if (!out) keep.push_back(m);
			}
			if (keep.empty()) return tVar(s->tvar);
			b = keep.size() == 1 ? keep[0] : tUnion(keep);
		}
		return tVarBound(s->tvar, b->k == TK::Union ? b->args : std::vector<TypeP>{b});
	}
	if (s->isJson)
		return tJson();
	if (!s->alts.empty()) {
		std::vector<TypeP> alts;
		alts.reserve(s->alts.size());
		for (auto &a : s->alts)
			alts.push_back(resolveSpec(a.get(), ValueType::NOTYPE, false, line, col, what));
		for (TypeP a : alts)
			if (a->k == TK::Json)
				return tJson(); // json already holds None, scalars, lists and dicts: `json | None` is json
		{ // `T | bigint` with a fixed-width int T widens at run time (uint8 -> uint16 -> uint32 -> uint64 -> bigint): statically it is the whole family,
		  // so narrowing (`is bigint`, `is uint8 as n`) removes members and a plain `let z: uint8 = x` is refused until it is narrowed
			bool big = false;
			std::vector<TypeP> flat;
			for (TypeP a : alts)
				for (TypeP m : a->k == TK::Union ? a->args : std::vector<TypeP>{a}) {
					big |= m->k == TK::BigInt;
					flat.push_back(m);
				}
			if (big) {
				std::vector<TypeP> fam = flat;
				for (TypeP m : flat)
					if (m->k == TK::Fixed && !fwIsFloat(fwFromName(m->name))) {
						uint8_t k = fwFromName(m->name);
						for (uint8_t w = k + 1; fwIsSigned(w) == fwIsSigned(k) && w <= FW_U64; w++)
							fam.push_back(tFixed(fwName(w)));
					}
				if (fam.size() != flat.size())
					return tUnion(fam);
			}
		}
		return tUnion(alts);
	}
	if (!s->nativeKind.empty())
		return nativeSpec(s, line, col, what);
	switch (s->base) {
	case ValueType::LIST:
	case ValueType::SET:
	case ValueType::VECTOR: {
		if (s->args.empty())
			return tInvalid();
		std::vector<TypeP> el;
		el.reserve(s->args.size());
		for (auto &a : s->args)
			el.push_back(resolveSpec(a.get(), ValueType::NOTYPE, false, line, col, what));
		for (TypeP x : el)
			if (isStackArray(x) || isBitset(x) || isOrdered(x)) {
				err("native-collection", "a " + x->str() + " cannot be an element of a collection: version 1 keeps stack_array, bitset and ordered_map out of list, set, dict and tuple (the sharing rule would need a heap cell per element)", line, col, "", "in the type of " + what)
					.helps.push_back("use a class with the fields, a flat list[T] indexed 3 * i + k, or a stack_array of plain numbers");
				return tInvalid();
			}
		TypeP e = tUnion(el);
		return s->base == ValueType::LIST ? tList(e) : s->base == ValueType::SET ? tSet(e) : tVector(e);
	}
	case ValueType::DICT:
		if (s->args.size() != 2)
			return tInvalid();
		return tDict(resolveSpec(s->args[0].get(), ValueType::NOTYPE, false, line, col, what), resolveSpec(s->args[1].get(), ValueType::NOTYPE, false, line, col, what));
	case ValueType::PAIRED:
		if (s->args.size() != 2)
			return tInvalid();
		return tPair(resolveSpec(s->args[0].get(), ValueType::NOTYPE, false, line, col, what), resolveSpec(s->args[1].get(), ValueType::NOTYPE, false, line, col, what));
	case ValueType::TUPLE: {
		if (s->args.empty())
			return tInvalid();
		std::vector<TypeP> el;
		el.reserve(s->args.size());
		for (auto &a : s->args)
			el.push_back(resolveSpec(a.get(), ValueType::NOTYPE, false, line, col, what));
		return s->variadic ? tVarTuple(el[0]) : tTuple(el);
	}
	case ValueType::CLASS: { // `class` (any class) or `class[Shape]` (Shape or a subclass)
		if (s->className.empty())
			return tClassObj("");
		ClassData *cd = ownClass(s->className);
		if (!cd) {
			err("unknown-name", "unknown class '" + s->className + "' in class[" + s->className + "] of " + what, line, col, s->className, "not a class")
				.helps.push_back("write the name of a class that is defined in this file or imported");
			return tInvalid();
		}
		return tClassObj(s->className);
	}
	case ValueType::FUNCTION: {
		if (!s->hasSig) {
			err("no-signature", "the type of " + what + " is a bare 'function': it has no signature", line, col, "", "function")
				.helps.push_back("write the signature: `function[(int) -> int]`");
			return tInvalid();
		}
		std::vector<TypeP> ps;
		ps.reserve(s->fnParams.size());
		for (auto &p : s->fnParams)
			ps.push_back(resolveSpec(p.get(), ValueType::NOTYPE, false, line, col, what));
		return tFunc(ps, resolveSpec(s->fnRet.get(), ValueType::NOTYPE, false, line, col, what));
	}
	case ValueType::INSTANCE: {
		if (s->className.empty() || s->className == "object")
			return tClass("object");
		if (const GenericDecl *g = gen::decl(s->className); g && g->isClass && !ownClass(s->className)) { // Stack[int]
			if (!s->nsQual && bareNamespaceClass(g, s->className, line, col)) return tInvalid();
			if (s->typeArgs.size() < g->minArgs() || s->typeArgs.size() > g->tparams.size()) {
				err("generic-arity", "'" + g->name + "' takes " + std::to_string(g->minArgs()) + (g->minArgs() == g->tparams.size() ? "" : " to " + std::to_string(g->tparams.size())) + " type argument(s): write " + g->name + "[" + g->tparams[0] + (g->tparams.size() > 1 ? ", ..." : "") + "]", line, col, g->name, "in the type of " + what);
				return tInvalid();
			}
			std::vector<TypeP> args;
			args.reserve(s->typeArgs.size());
			for (auto &ta : s->typeArgs) args.push_back(resolveSpec(ta.get(), ValueType::NOTYPE, false, line, col, what));
			if (!completeTypeArgs(*g, args, line, col)) return tInvalid();
			if (!checkBounds(*g, args, line, col)) return tInvalid();
			const GenInst *gi = gen::request(g->name, args);
			if (!gi) return tInvalid();
			if (mono) { const_cast<TypeSpec *>(s)->className = gi->name; const_cast<TypeSpec *>(s)->typeArgs.clear(); }
			return tClass(gi->name);
		}
		if ((s->className == "Task" || s->className == "Thread" || s->className == "Channel" || s->className == "Mutex" || s->className == "RwLock" || s->className == "Atomic") && s->typeArgs.empty() && !ownClass(s->className) && !gen::decl(s->className) && s->className != "Atomic" && s->className != "Mutex" && s->className != "RwLock") { // a bare `Task` / `Channel`: any element type
			std::string lc = s->className;
			lc[0] = (char)(lc[0] + 32);
			if (lc == "rwLock") lc = "rwlock";
			return tClassArgs(lc, {tAny("")});
		}
		if ((s->className == "Task" || s->className == "Thread" || s->className == "Channel" || s->className == "Mutex" || s->className == "RwLock" || s->className == "Atomic") && s->typeArgs.size() == 1 && !ownClass(s->className) && !gen::decl(s->className)) {
			TypeP el = resolveSpec(s->typeArgs[0].get(), ValueType::NOTYPE, false, line, col, what);
			if (el->k == TK::Invalid) return tInvalid();
			if (s->className == "Atomic" && el->k != TK::Int && el->k != TK::Bool && !(el->k == TK::Fixed && el->name.find("float") == std::string::npos)) {
				err("type-mismatch", "an Atomic holds bool, int or a fixed-width integer (int8 ... uint64), not " + el->str(), line, col, s->className, "in the type of " + what);
				return tInvalid();
			}
			std::string lc = s->className;
			lc[0] = (char)(lc[0] + 32);
			if (lc == "rwLock") lc = "rwlock";
			return tClassArgs(lc, {el});
		}
		if (!s->typeArgs.empty() && !gen::decl(s->className)) {
			err("generic-arity", "'" + s->className + "' is not a generic class: it takes no type arguments", line, col, s->className, "not generic");
			return tInvalid();
		}
		ClassData *cd = ownClass(s->className);
		if (!cd && (s->className == "Path" || s->className == "Permission" || s->className == "Serial" || s->className == "OutStream" || s->className == "InStream")) // the library handle types (a user class of the same name wins)
			return tClass(s->className == "Path" ? "path" : s->className == "Permission" ? "permission" : s->className == "OutStream" ? "outstream" : s->className == "InStream" ? "instream" : "serial");
		if (!cd) { // a library class or enum: `KitTest.Buffer`, or `Buffer` after `import KitTest {Buffer}`
			std::string q = s->className;
			if (q.find('.') == std::string::npos) {
				auto from = importedFrom.find(q);
				if (from != importedFrom.end()) q = from->second + "." + q;
			}
			if (TypeP lt = strictLibType(q))
				return lt;
		}
		if (!cd) {
			err("unknown-name", "unknown type '" + s->className + "' in the type of " + what, line, col, s->className, "not a class")
				.helps.push_back(hiddenClasses.count(s->className) ? "it is a class of an imported module that this file does not import: add it to the names of `import ... from`" : "types are int, float, bool, str, bigint, None, list[T], set[T], dict[K, V], tuple[...], function[(...) -> R] and class names");
			return tInvalid();
		}
		if (cd->isEnum)
			return tEnum(s->className);
		return tClass(s->className);
	}
	case ValueType::NOTYPE:
		return tInvalid();
	case ValueType::FIXED:
		return tFixed(fwName(s->fw));
	default:
		if (TypeP p = plain(s->base))
			return p;
		err("unsupported-in-strict", std::string("the type '") + typeName(s->base) + "' of " + what + " has no strict representation yet", line, col, "", typeName(s->base));
		return tInvalid();
	}
}
TypeP StrictTc::specOrNull(const std::shared_ptr<TypeSpec> &s, ValueType t, bool written, int line, int col, const std::string &what) {
	if (!written)
		return tInvalid();
	return resolveSpec(s.get(), t, true, line, col, what);
}

// ------------------------------------------------------------------ classes
ClassData *StrictTc::ownClass(const std::string &n) { // a class this file can name
	if (inImported && !hiddenClasses.empty()) { // the code of an instance is the module's code: its helper classes are the module's, even when this file has a class of that name
		auto h = hiddenClasses.find(n);
		if (h != hiddenClasses.end()) return h->second.get();
	}
	auto it = classes.find(n);
	return it == classes.end() ? nullptr : it->second.get();
}
ClassData *StrictTc::findClass(const std::string &n) { // also a class of an imported module that this file did not import: the type of a field, an element or a result of one it did
	if (ClassData *cd = ownClass(n)) return cd;
	auto h = hiddenClasses.find(n);
	return h == hiddenClasses.end() ? nullptr : h->second.get();
}
bool StrictTc::descends(const std::string &a, const std::string &b, int depth) {
	if (a == b || b == "object")
		return true;
	ClassData *cd = findClass(a);
	if (!cd || depth > 50)
		return false;
	for (auto &p : cd->parents)
		if (descends(p, b, depth + 1))
			return true;
	return false;
}
// C3 linearisation, as ClassObject::computeMRO does at run time; on a contradiction (checked once in buildClass) the class stands alone
std::vector<std::string> StrictTc::mro(const std::string &c) { return mroC3(c, 0, nullptr); }
std::vector<std::string> StrictTc::mroC3(const std::string &c, int depth, bool *ok) {
	std::vector<std::string> r{c};
	ClassData *cd = findClass(c);
	if (!cd || depth > 50 || cd->parents.empty())
		return r;
	std::vector<std::vector<std::string>> lists;
	lists.reserve(cd->parents.size());
	for (auto &p : cd->parents)
		lists.push_back(mroC3(p, depth + 1, ok));
	lists.push_back(cd->parents);
	for (;;) {
		lists.erase(std::remove_if(lists.begin(), lists.end(), [](const std::vector<std::string> &l) { return l.empty(); }), lists.end());
		if (lists.empty())
			return r;
		std::string cand;
		bool found = false;
		for (auto &l : lists) {
			bool good = true;
			for (auto &o : lists)
				if (std::find(o.begin() + 1, o.end(), l[0]) != o.end())
					good = false;
			if (good) {
				cand = l[0];
				found = true;
				break;
			}
		}
		if (!found) {
			if (ok)
				*ok = false;
			return {c};
		}
		r.push_back(cand);
		for (auto &l : lists)
			if (l[0] == cand)
				l.erase(l.begin());
	}
}
// a `weak` field holds one class and None (`Node | None`): nothing else can be "gone"
void StrictTc::checkWeakField(const FieldInfo &fi, LetStmt *l) {
	bool ok = fi.type && fi.type->k == TK::Union;
	int cls = 0, none = 0;
	if (ok)
		for (TypeP a : fi.type->args) {
			if (a->k == TK::None) none++;
			else if (a->k == TK::Class && findClass(a->name)) cls++;
			else ok = false;
		}
	if (fi.isStatic) { err("weak-field", "a `weak` field must be an instance field (`let weak self.name`)", l->line, l->col, fi.name, "static"); return; }
	if (!ok || none != 1 || cls != 1)
		err("weak-field", "the type of the weak field '" + fi.name + "' must be one class and None, like `Node | None`: it reads None once the object is gone" + (fi.type ? " (it is " + fi.type->str() + ")" : ""), l->line, l->col, fi.name, "weak field")
			.helps.push_back("write `let weak self." + fi.name + ": Node | None = None`");
}

const FieldInfo *StrictTc::findField(const std::string &cls, const std::string &name, std::string *where) {
	for (auto &c : mro(cls)) {
		ClassData *cd = findClass(c);
		if (!cd)
			continue;
		auto it = cd->fields.find(name);
		if (it != cd->fields.end()) {
			if (where)
				*where = c;
			return &it->second;
		}
	}
	return nullptr;
}
std::vector<std::shared_ptr<FuncInfo>> *StrictTc::findMethods(const std::string &cls, const std::string &name, std::string *where) {
	for (auto &c : mro(cls)) {
		ClassData *cd = findClass(c);
		if (!cd)
			continue;
		auto it = cd->methods.find(name);
		if (it != cd->methods.end()) {
			if (where)
				*where = c;
			return &it->second;
		}
	}
	return nullptr;
}
bool StrictTc::accessible(AccessLevel a, const std::string &owner) {
	if (a == AccessLevel::PUBLIC)
		return true;
	if (!fn.cls)
		return false;
	if (a == AccessLevel::PRIVATE)
		return fn.cls->name == owner;
	return descends(fn.cls->name, owner) || descends(owner, fn.cls->name);
}

static const std::map<const FuncStmt *, const SType *> *gInferredReturns = nullptr;
static std::shared_ptr<FuncInfo> makeInfo(StrictTc &ck, FuncStmt *f, const std::string &owner, AccessLevel acc) {
	auto fi = std::make_shared<FuncInfo>();
	fi->name = f->name;
	fi->owner = owner;
	fi->decl = f;
	fi->access = acc;
	fi->isCached = f->isCached;
	std::vector<TypeP> pts;
	for (auto &p : f->params) {
		ParamInfo pi;
		pi.name = p.name;
		ck.allowSpan = true;
		pi.type = p.spec || p.written ? ck.resolveSpec(p.spec.get(), p.type, true, p.line, p.col, "parameter '" + p.name + "' of '" + f->name + "'") : tInvalid();
		ck.allowSpan = false;
		if (isSpan(pi.type) && p.mode != CopyMode::REF)
			ck.err("span-position", "the span parameter '" + p.name + "' must be written with the reference mark: `@" + p.name + ": span[T]` (elements writable) or `@const " + p.name + ": span[T]` (read only)", p.line, p.col, p.name, "a view is a reference");
		pi.hasDefault = p.defaultValue != nullptr;
		pi.variadic = p.isVariadic;
		pi.kwargs = p.isKwargs;
		pi.isRef = p.mode == CopyMode::REF;
		pi.isConst = p.isConst;
		pi.defaultValue = p.defaultValue;
		const_cast<ParamSpec &>(p).sty = pi.type;
		fi->params.push_back(pi);
		pts.push_back(pi.type);
	}
	bool ctor = !owner.empty() && f->name == "__construct__";
	if (ctor)
		fi->ret = tClass(owner);
	else if (!owner.empty() && f->name == "__destruct__")
		fi->ret = tNone();
	else if (f->retWritten)
		fi->ret = ck.resolveSpec(f->returnSpec.get(), f->returnType, true, f->nameLine ? f->nameLine : f->line, f->nameLine ? f->nameCol : f->col, "the result of '" + f->name + "'");
	else if (gInferredReturns && gInferredReturns->count(f))
		fi->ret = gInferredReturns->at(f);
	else
		fi->ret = tInvalid();
	fi->type = tFunc(pts, fi->ret);
	f->retSty = fi->ret;
	f->sty = fi->type;
	return fi;
}

void StrictTc::buildClass(ClassStmt *c, const std::shared_ptr<StrictModule> &) {
	ClassData *cd = ownClass(c->name);
	if (!cd || cd->resolved)
		return;
	cd->resolved = true;
	cd->decl = c;
	cd->parents = genericParents(c);
	for (auto &p : cd->parents) {
		if (p == "Enum")
			cd->isEnum = true;
		else if (ClassData *pd = ownClass(p)) {
			if (pd->decl && !pd->resolved)
				buildClass(pd->decl, nullptr);
			if (pd->isEnum)
				cd->isEnum = true;
		} else
			err("unknown-name", "the parent class '" + p + "' of '" + c->name + "' is not defined", c->line, c->col, p, "unknown class");
	}
	if (cd->parents.size() > 1) {
		bool ok = true;
		mroC3(c->name, 0, &ok);
		if (!ok)
			err("bad-mro", "class '" + c->name + "': the parents' method resolution orders contradict each other (the VM raises MROError)", c->line, c->col, c->name, "inconsistent parents");
	}
	struct Sect {
		std::vector<Stmt *> *body;
		AccessLevel acc;
	} sects[] = {{&c->publicBody, AccessLevel::PUBLIC}, {&c->privateBody, AccessLevel::PRIVATE}, {&c->protectedBody, AccessLevel::PROTECTED}};
	for (auto &sec : sects) {
		for (Stmt *m : *sec.body) {
			if (!m)
				continue;
			if (m->type == StmtType::FUNC) {
				auto *f = static_cast<FuncStmt *>(m);
				auto fi = makeInfo(*this, f, c->name, sec.acc);
				fi->index = (int)cd->methods[f->name].size();
				cd->methods[f->name].push_back(fi);
			} else if (m->type == StmtType::LET) {
				auto *l = static_cast<LetStmt *>(m);
				std::string n = l->name;
				bool isSelf = n.rfind("self.", 0) == 0, isObj = n.rfind("obj.", 0) == 0;
				if (isSelf || isObj)
					n = n.substr(n.find('.') + 1);
				FieldInfo fi;
				fi.name = n;
				fi.owner = c->name;
				fi.access = l->accessExplicit ? l->access : sec.acc;
				fi.isConst = l->isConst;
				fi.isStatic = !isSelf;
				fi.isWeak = l->isWeak; fi.acyclic = l->isAcyclic;
				fi.line = l->line;
				if (cd->isEnum && !isSelf) {
					TypeP t = tInt();
					if (l->value && l->value->type == ExprType::STRING)
						t = tStr();
					fi.type = t;
					fi.isConst = true;
					fi.type = tEnum(c->name);
					cd->enumMembers.push_back({n, t});
				} else if (l->spec) {
					fi.type = resolveSpec(l->spec.get(), ValueType::NOTYPE, false, l->line, l->col, "field '" + n + "'");
					fi.viaTvar = l->spec->viaTvar();
				}
				if (fi.isWeak) checkWeakField(fi, l);
				cd->fields[n] = fi;
			} else if (m->type == StmtType::MULTI_LET) {
				auto *ml = static_cast<MultiLetStmt *>(m);
				for (size_t k = 0; k < ml->names.size(); k++) {
					std::string n = ml->names[k];
					bool isSelf = n.rfind("self.", 0) == 0, isObj = n.rfind("obj.", 0) == 0;
					if (isSelf || isObj)
						n = n.substr(n.find('.') + 1);
					FieldInfo fi;
					fi.name = n;
					fi.owner = c->name;
					fi.access = sec.acc;
					fi.isStatic = !isSelf;
					if (k < ml->specs.size() && ml->specs[k])
						fi.type = resolveSpec(ml->specs[k].get(), ValueType::NOTYPE, false, ml->line, ml->col, "field '" + n + "'");
					cd->fields[n] = fi;
				}
			}
		}
	}
	// a field the constructor adds (`let self.x: T = ...` in __construct__)
	auto it = cd->methods.find("__construct__");
	if (it != cd->methods.end())
		for (auto &ci : it->second)
			for (Stmt *s : const_cast<FuncStmt *>(ci->decl)->body) {
				if (!s || s->type != StmtType::LET)
					continue;
				auto *l = static_cast<LetStmt *>(s);
				if (l->name.rfind("self.", 0) != 0 && l->name.rfind("obj.", 0) != 0)
					continue;
				std::string n = l->name.substr(l->name.find('.') + 1);
				if (cd->fields.count(n))
					continue;
				FieldInfo fi;
				fi.name = n;
				fi.owner = c->name;
				fi.access = l->accessExplicit ? l->access : AccessLevel::PUBLIC;
				fi.isConst = l->isConst;
				fi.isStatic = l->name[0] == 'o';
				fi.isWeak = l->isWeak; fi.acyclic = l->isAcyclic;
				fi.line = l->line;
				if (l->spec) {
					fi.type = resolveSpec(l->spec.get(), ValueType::NOTYPE, false, l->line, l->col, "field '" + n + "'");
					fi.viaTvar = l->spec->viaTvar();
				}
				if (fi.isWeak) checkWeakField(fi, l);
				cd->fields[n] = fi;
			}
}

// field types the written type does not give (`let self.x := param`, class-level `let x := 5`): from the initialiser
void StrictTc::scanCtorFields(ClassData *cd) {
	if (!cd->decl)
		return;
	quiet++;
	FnCtx saved = fn;
	auto it = cd->methods.find("__construct__");
	// class-level lets
	for (auto *body : {&cd->decl->publicBody, &cd->decl->privateBody, &cd->decl->protectedBody})
		for (Stmt *m : *body)
			if (m && m->type == StmtType::LET) {
				auto *l = static_cast<LetStmt *>(m);
				std::string n = l->name.substr(l->name.find('.') == std::string::npos ? 0 : l->name.find('.') + 1);
				auto f = cd->fields.find(n);
				if (f != cd->fields.end() && !f->second.type && l->value) {
					fn = FnCtx();
					fn.cls = cd;
					push();
					TypeP t = expr(l->value);
					pop();
					if (t->k != TK::Invalid)
						f->second.type = t;
				}
			}
	if (it != cd->methods.end())
		for (auto &ci : it->second) {
			FuncStmt *fs = const_cast<FuncStmt *>(ci->decl);
			fn = FnCtx();
			fn.cls = cd;
			fn.isCtor = true;
			push();
			for (size_t i = 0; i < ci->params.size(); i++) {
				VarInfo vi;
				vi.kind = VarInfo::Param;
				TypeP pt = ci->params[i].type;
				vi.type = ci->params[i].variadic ? tVarTuple(pt) : ci->params[i].kwargs ? tDict(tStr(), pt) : pt;
				declare(ci->params[i].name, vi);
			}
			VarInfo self;
			self.type = tClass(cd->name);
			declare("self", self);
			for (Stmt *s : fs->body) {
				if (!s || s->type != StmtType::LET)
					continue;
				auto *l = static_cast<LetStmt *>(s);
				if (l->name.rfind("self.", 0) != 0 && l->name.rfind("obj.", 0) != 0) { // a local of the constructor (`let g := gcd(a, b)`), so a later `let self.x := a // g` has a type
					if (l->value && l->name.find('.') == std::string::npos) {
						TypeP lt = l->spec ? resolveSpec(l->spec.get(), ValueType::NOTYPE, false, l->line, l->col, "'" + l->name + "'") : expr(l->value);
						if (lt && lt->k != TK::None)
							declare(l->name, VarInfo{VarInfo::Local, lt});
					}
					continue;
				}
				std::string n = l->name.substr(l->name.find('.') + 1);
				auto f = cd->fields.find(n);
				if (f != cd->fields.end() && !f->second.type && l->value) {
					TypeP t = expr(l->value);
					if (t->k != TK::Invalid)
						f->second.type = t;
				}
			}
			pop();
		}
	fn = std::move(saved);
	quiet--;
}

// ------------------------------------------------------------------ scopes
void StrictTc::push() {
	scopes.emplace_back();
	narrows.emplace_back();
}
void StrictTc::pop() {
	scopes.pop_back();
	narrows.pop_back();
}
VarInfo *StrictTc::lookup(const std::string &n) {
	for (size_t i = scopes.size(); i-- > 0;) {
		if (i == 0 && inImported && !hiddenFuncs.empty()) { // the code of an instance is the module's code: a name of the module's top level is the module's, before the importing file's own
			auto h = hiddenFuncs.find(n);
			if (h != hiddenFuncs.end()) return &h->second;
		}
		auto it = scopes[i].find(n);
		if (it != scopes[i].end())
			return &it->second;
	}
	return nullptr;
}
TypeP StrictTc::varType(const std::string &n, VarInfo *vi) {
	for (size_t i = narrows.size(); i-- > 0;) {
		auto it = narrows[i].v.find(n);
		if (it != narrows[i].v.end()) {
			auto st = narrows[i].store.find(n);
			if (st != narrows[i].store.end() && !fn.name.empty()) { // used: the narrowing must be stable (checked when the function is done)
				bool seen = false;
				for (auto &r : pendingNarrow)
					seen = seen || (r.byStore && r.name == n && r.line == st->second.first && r.col == st->second.second);
				if (!seen)
					pendingNarrow.push_back({n, st->second.first, st->second.second, vi->kind == VarInfo::Global, vi->isRefParam, true});
			}
			return it->second;
		}
	}
	return vi->type;
}
void StrictTc::declare(const std::string &n, VarInfo vi) {
	scopes.back()[n] = vi;
	killNarrow(n);
}
void StrictTc::setNarrow(const std::string &n, TypeP t) {
	narrows.back().v[n] = t;
	narrows.back().store.erase(n);
}
void StrictTc::killNarrow(const std::string &n) {
	std::string pre = n + ".";
	for (auto &nr : narrows) {
		nr.v.erase(n);
		nr.store.erase(n);
		for (auto it = nr.v.lower_bound(pre); it != nr.v.end() && it->first.compare(0, pre.size(), pre) == 0;) // `n.f`, `n.f.g`: n is a new value
			it = nr.v.erase(it);
	}
}
void StrictTc::killField(const std::string &name) {
	std::string suf = "." + name;
	for (auto &nr : narrows)
		for (auto it = nr.v.begin(); it != nr.v.end();) {
			const std::string &k = it->first;
			it = k.size() > suf.size() && k.compare(k.size() - suf.size(), suf.size(), suf) == 0 ? nr.v.erase(it) : std::next(it);
		}
}
void StrictTc::killPaths() {
	for (auto &nr : narrows)
		for (auto it = nr.v.begin(); it != nr.v.end();)
			it = it->first.find('.') != std::string::npos ? nr.v.erase(it) : std::next(it);
}
std::string StrictTc::pathKey(Expr *e) {
	std::string k;
	while (e && e->type == ExprType::GET) {
		k = "." + static_cast<GetExpr *>(e)->name + k;
		e = static_cast<GetExpr *>(e)->object;
	}
	if (!e || e->type != ExprType::VAR || k.empty())
		return "";
	VarInfo *vi = lookup(static_cast<VarExpr *>(e)->name);
	if (!vi || (vi->kind != VarInfo::Local && vi->kind != VarInfo::Param && vi->kind != VarInfo::Global))
		return "";
	return static_cast<VarExpr *>(e)->name + k;
}
TypeP StrictTc::pathNarrowed(GetExpr *g, TypeP declared) {
	if (g == assignTargetNode || narrows.empty())
		return declared;
	std::string k = pathKey(g);
	if (k.empty())
		return declared;
	for (size_t i = narrows.size(); i-- > 0;) {
		auto it = narrows[i].v.find(k);
		if (it != narrows[i].v.end())
			return it->second;
	}
	return declared;
}

// ------------------------------------------------------------------ imports and modules
static std::map<std::string, StrictModuleSource> gModuleSources;
static std::map<std::string, StrictBadModule> gBadModules;
static std::map<std::string, std::set<std::string>> gDynPrivate; // `#private:` names of a `#module` file that is not strict (the importer may not use them: S0062)
static std::map<std::string, std::shared_ptr<StrictModule>> gModulesByFile;
std::shared_ptr<StrictModule> StrictTc::loadModule(const std::string &path, ImportStmt *at) {
	auto it = modules.find(path);
	if (it != modules.end())
		return it->second;
	size_t dirEnd = file.find_last_of("/\\"); // Windows paths use a backslash
	std::string dir = dirEnd == std::string::npos ? "" : file.substr(0, dirEnd + 1);
	std::string full = std::filesystem::path(path).is_absolute() ? path : dir + path;
	if (full.find("./") != std::string::npos) full = std::filesystem::path(full).lexically_normal().generic_string(); // `sub/../m.ymm` is the file `m.ymm`
	auto known = [&] { // one module object per file: every importer sees the same declarations (the native backend emits it once)
		auto g = gModulesByFile.find(full);
		if (g == gModulesByFile.end()) return false;
		modules[path] = g->second;
		if (auto src = gModuleSources.find(path); src != gModuleSources.end() && src->second.full != full) src->second.ambiguous = true; // "b.ymm" means another file for another importer
		else if (src == gModuleSources.end()) // the backend looks the file up under the name written in the import
			for (auto &kv : gModuleSources)
				if (kv.second.full == full) {
					StrictModuleSource again = kv.second;
					again.ambiguous = false;
					gModuleSources[path] = again;
					break;
				}
		return true;
	};
	if (known()) return modules[path];
	std::ifstream in(full, std::ios::binary);
	if (!in) {
		in.open(path, std::ios::binary);
		if (in) full = path; // found in the working directory: its own imports start there
		if (!in) { std::string inst = installedYmmPath(path); if (!inst.empty()) { full = inst; in.open(full, std::ios::binary); } }
		if (!in) {
			err("unknown-name", "cannot find the module \"" + path + "\"", at->line, at->col, "", "no such file");
			return modules[path] = nullptr;
		}
		if (known()) return modules[path]; // the same file for another importer: found in the working directory or an installed library
	}
	std::stringstream ss;
	ss << in.rdbuf();
	PragmaInfo pragma = scanPragma(ss.str());
	if (!pragma.strict) {
		if (path.size() > 4 && path.compare(path.size() - 4, 4, ".ymm") == 0) try { vmParseModuleOrThrow(path, ss.str()); } catch (LangError &) { gBadModules[path] = StrictBadModule{path, ss.str()}; } // the import raises a SyntaxError at run time (the native backend reproduces it)
		if (pragma.module) { // the sections of a dynamic module are readable: remember its private names
			auto saveLex2 = lexErrors;
			lexErrors.clear();
			try {
				auto toks = tokenize(pragma.cleaned);
				Parser dp(toks);
				dp.checkFallOff = false;
				dp.moduleFile = true;
				while (!dp.isAtEnd()) dp.parseStmtRecovering();
				if (!dp.privateNames.empty()) gDynPrivate[path] = dp.privateNames;
			} catch (...) {}
			lexErrors = std::move(saveLex2);
		}
		dynImport = true; // S19 rule: a file that is not strict is imported untyped; the VM checks every use at run time, the native backend refuses the program
		return modules[path] = nullptr;
	}
	auto mod = std::make_shared<StrictModule>();
	mod->path = full;
	mod->strict = true;
	auto saveLex = lexErrors;
	lexErrors.clear();
	LexPathScope lexPath(full);
	auto tokens = tokenize(pragma.cleaned);
	Parser parser(tokens);
	parser.checkFallOff = false; // the strict checker reports it
	parser.strictFile = true;
	parser.moduleFile = pragma.module;
	while (!parser.isAtEnd())
		if (Stmt *st = parser.parseStmtRecovering())
			mod->program.push_back(st);
	bool bad = !lexErrors.empty() || !parser.errors.empty();
	if (bad) { // said here: otherwise only what follows from it is shown ("unknown type 'Report'")
		const LangError &first = !lexErrors.empty() ? lexErrors.front() : parser.errors.front();
		err("interop-import", "the strict module \"" + path + "\" has a syntax error (line " + std::to_string(first.line) + ": " + first.message + ")", at->line, at->col, "", "module has errors")
			.helps.push_back("run `ymm " + path + "` to see it");
	}
	mod->privateNames = parser.privateNames;
	lexErrors = saveLex;
	if (bad) {
		dynImport = true; // the import fails (or not) at run time, like any other import of a file the checker cannot type
		return modules[path] = nullptr;
	}
	if (auto md = moduleDiagnostics(pragma, mod->program, full); !md.empty()) { // `#module`: a main(), a wrong name
		err("interop-import", "the module \"" + path + "\" has errors (line " + std::to_string(md[0].line) + ": " + md[0].title + ")", at->line, at->col, "", "module has errors")
			.helps.push_back("run `ymm -c " + path + "` to see them");
		return modules[path] = nullptr;
	}
	modules[path] = mod; // before checking: a module importing itself cycles once
	gModulesByFile[full] = mod;
	StrictTc subLocal;
	std::unique_ptr<StrictTc> keep;
	std::vector<Stmt *> emitProg = mod->program;
	{
		bool modGenerics = false;
		for (Stmt *t : mod->program)
			if (t && t->type == StmtType::IMPORT && static_cast<ImportStmt *>(t)->libName.find(".ymm") != std::string::npos) modGenerics = true; // the imported file may have generics (`Deque` of Collections is such a file) and this one makes instances of them
			else if (t && ((t->type == StmtType::CLASS && !static_cast<ClassStmt *>(t)->typeParams.empty()) || (t->type == StmtType::FUNC && !static_cast<FuncStmt *>(t)->typeParams.empty()))) modGenerics = true;
		if (!modGenerics) {
			subLocal.file = full;
			subLocal.isSub = true; // (it finds its modules itself: "util.ymm" in another folder is another file; gModulesByFile keeps one module per file)
			subLocal.knownBuiltins = knownBuiltins;
			subLocal.program(mod->program);
		} else { // a module with generics of its own: its registry is separate from the importing file's while it is checked (its instances are for its own use)
			auto saved = gen::save();
			gen::reset(mod->program);
			for (int pass = 0;; pass++) {
				gen::clearPendingSeen();
				auto one = std::make_unique<StrictTc>();
				one->file = full;
				one->isSub = true;
				one->knownBuiltins = knownBuiltins;
				one->mono = mono;
				one->program(gen::augment(mod->program, false));
				if (gen::pending() && pass < 60 && gen::count() < 400) {
					gen::materialize();
					continue;
				}
				keep = std::move(one);
				break;
			}
			if (mono) emitProg = gen::augment(mod->program, true);
			gen::restore(saved);
		}
	}
	StrictTc &sub = keep ? *keep : subLocal;
	for (auto &d : sub.out)
		if (d.severity == Severity::Error) {
			err("interop-import", "the strict module \"" + path + "\" has errors (line " + std::to_string(d.line) + ": " + d.title + ")", at->line, at->col, "", "module has errors")
				.helps.push_back("run `ymm " + path + "` to see them all");
			break;
		}
	mod->funcs = sub.funcs;
	for (auto &kv : mod->funcs)
		for (auto &f : kv.second) {
			f->module = mod;
			f->modulePath = path;
		}
	for (auto &kv : sub.classes) {
		kv.second->module = mod;
		mod->classes[kv.first] = kv.second;
	}
	mod->hidden = sub.hiddenClasses;
	mod->globals = sub.globalTypes;
	{
		auto &e = gModuleSources[path];
		if (!e.full.empty() && e.full != full) e.ambiguous = true;
		e.full = full;
		e.program = emitProg;
		e.privateNames = mod->privateNames;
		e.keyNames.clear();
		e.keysOk = true;
		for (Stmt *st : mod->program) { // what the VM's module dictionary lists, in definition order (LT8K)
			if (st->type == StmtType::LET) e.keyNames.push_back(static_cast<LetStmt *>(st)->name);
			else if (st->type == StmtType::FUNC) e.keyNames.push_back(static_cast<FuncStmt *>(st)->name);
			else if (st->type == StmtType::CLASS) e.keyNames.push_back(static_cast<ClassStmt *>(st)->name);
			else if (st->type == StmtType::IMPORT && static_cast<ImportStmt *>(st)->symbols.empty() && static_cast<ImportStmt *>(st)->libName.find_first_of("./\\") == std::string::npos) e.keyNames.push_back(static_cast<ImportStmt *>(st)->libName);
			else e.keysOk = false;
		}
	}
	return mod;
}
// the VM's own parse of a module file (vm.cpp, the import opcode): the first lexer / pragma / syntax error is thrown, as the VM does at the import
void vmParseModuleOrThrow(const std::string &file, const std::string &source) {
	auto saveLex = lexErrors;
	lexErrors.clear();
	try {
		PragmaInfo pragma = scanPragma(source);
		LexPathScope lexPath(file);
		auto tokens = tokenize(pragma.cleaned);
		Parser parser(tokens);
		parser.checkFallOff = !pragma.strict;
		parser.strictFile = pragma.strict;
		while (!parser.isAtEnd()) parser.parseStmtRecovering();
		if (!pragma.errors.empty()) throw pragma.errors.front();
		if (!lexErrors.empty()) { LangError first = lexErrors.front(); throw first; }
		if (!parser.errors.empty()) throw parser.errors.front();
	} catch (...) {
		lexErrors = std::move(saveLex);
		throw;
	}
	lexErrors = std::move(saveLex);
}
const StrictBadModule *strictBadModule(const std::string &path) {
	auto it = gBadModules.find(path);
	return it == gBadModules.end() ? nullptr : &it->second;
}
const StrictModuleSource *strictModuleSource(const std::string &path) {
	auto it = gModuleSources.find(path);
	return it == gModuleSources.end() ? nullptr : &it->second;
}

const std::set<std::string> *strictDynPrivate(const std::string &path) {
	auto it = gDynPrivate.find(path);
	return it == gDynPrivate.end() ? nullptr : &it->second;
}

bool StrictTc::privateDynName(const std::string &name, const std::string &lib, int line, int col) {
	auto *p = strictDynPrivate(lib);
	if (!p || !p->count(name)) return false;
	err("private-name", "'" + name + "' is private in the module \"" + lib + "\"", line, col, name, "private")
		.helps.push_back("a name under `#private:` is for the module's own code: use a public name, or move '" + name + "' above `#private:` in the module");
	return true;
}

bool StrictTc::bareNamespaceClass(const GenericDecl *g, const std::string &name, int line, int col) {
	if (!g || !g->isClass || g->nsAlias.empty() || inImported) return false;
	err("unknown-name", "'" + name + "' is in the namespace '" + g->nsAlias + "': write " + g->nsAlias + "." + name, line, col, name, "not declared")
		.helps.push_back("the module was imported as `import \"" + g->importPath + "\"`, so its names are reached through `" + g->nsAlias + "`: `" + g->nsAlias + "." + name + "`, or import the name itself: `import " + name + " from \"" + g->importPath + "\"`");
	return true;
}

bool StrictTc::privateModuleName(const StrictModule &mod, const std::string &name, const std::string &lib, int line, int col) {
	if (!mod.privateNames.count(name))
		return false;
	err("private-name", "'" + name + "' is private in the module \"" + lib + "\"", line, col, name, "private")
		.helps.push_back("a name under `#private:` is for the module's own code: use a public name, or move '" + name + "' above `#private:` in the module");
	return true;
}

// generics 5: the (non-generic) classes of an imported module are the helper classes of its generics' instances: found by name while an instance is checked, never by the importing file's own code
void StrictTc::hideModuleClasses(const StrictModule &mod) {
	for (auto &kv : mod.classes) {
		if (gen::decl(kv.first) || kv.second->decl == nullptr || !kv.second->decl->typeParams.empty()) continue; // a generic: not a helper. (An instance made from one is known: a field or a result of the module's classes may have its type.)
		if (hiddenClasses.count(kv.first)) continue;
		hiddenClasses[kv.first] = kv.second;
		VarInfo hv;
		hv.kind = VarInfo::Class;
		hv.cls = kv.first;
		hv.type = tClassObj(kv.first);
		hv.isConst = true;
		hiddenFuncs[kv.first] = hv;
	}
	for (auto &kv : mod.hidden) hiddenClasses.insert(kv); // what the module itself reaches through its imports
}

void StrictTc::checkImport(ImportStmt *s) {
	const std::string &lib = s->libName;
	bool isFile = lib.size() > 4 && (lib.compare(lib.size() - 4, 4, ".ymm") == 0 || lib.find('/') != std::string::npos);
	if (isFile) {
		auto mod = loadModule(lib, s);
		if (!mod) {
			for (auto &n : s->symbols)
				if (n != "*") privateDynName(n, lib, s->line, s->col);
			for (auto &n : s->symbols)
				declare(n, VarInfo{VarInfo::Local, tInvalid()});
			if (s->symbols.empty() && strictDynPrivate(lib)) { // `import "dm.ymm"`: the namespace is known so that `dm.secret` can be refused
				size_t slash = lib.find_last_of("/\\");
				std::string nm = slash == std::string::npos ? lib : lib.substr(slash + 1);
				if (nm.size() > 4 && nm.compare(nm.size() - 4, 4, ".ymm") == 0) nm.resize(nm.size() - 4);
				VarInfo vi;
				vi.kind = VarInfo::Module;
				vi.module = "file:" + lib;
				vi.type = tModule(vi.module);
				vi.isConst = true;
				declare(nm, vi);
			}
			return;
		}
		if (s->symbols.empty()) { // `import "geometry.ymm"`: the namespace `geometry` (a constant of the block it is written in)
			size_t slash = lib.find_last_of("/\\");
			std::string nm = slash == std::string::npos ? lib : lib.substr(slash + 1);
			if (nm.size() > 4 && nm.compare(nm.size() - 4, 4, ".ymm") == 0)
				nm.resize(nm.size() - 4);
			VarInfo vi;
			vi.kind = VarInfo::Module;
			vi.module = "file:" + lib;
			vi.type = tModule(vi.module);
			vi.isConst = true;
			declare(nm, vi);
			gen::addImported(mod->program, s, s->line, s->col, lib, nm, &mod->privateNames); // generic functions of the module: `nm.first(xs)` (the instances are made in this file)
			for (auto &kv : mod->funcs) { // the helpers an instance may call, found in the module's scope
				if (kv.second.empty() || (kv.second[0]->decl && !kv.second[0]->decl->typeParams.empty())) continue;
				VarInfo hv;
				hv.kind = VarInfo::Function;
				hv.funcs = kv.second;
				hv.type = kv.second[0]->type;
				hv.isConst = true;
				hiddenFuncs[kv.first] = hv;
			}
			hideModuleClasses(*mod);
			return;
		}
		gen::addImported(mod->program, s, s->line, s->col, lib, "", &mod->privateNames); // generics of the module: their instances are made in this file
		for (auto &kv : mod->funcs) { // the helpers an instance of one of those generics may call, found in the module's scope
			if (kv.second.empty() || (kv.second[0]->decl && !kv.second[0]->decl->typeParams.empty())) continue;
			VarInfo hv;
			hv.kind = VarInfo::Function;
			hv.funcs = kv.second;
			hv.type = kv.second[0]->type;
			hv.isConst = true;
			hiddenFuncs[kv.first] = hv;
		}
		hideModuleClasses(*mod);
		std::vector<std::string> names = s->symbols;
		if (names.size() == 1 && names[0] == "*") {
			names.clear();
			for (auto &kv : mod->funcs)
				if (!mod->privateNames.count(kv.first)) names.push_back(kv.first);
			for (auto &kv : mod->classes)
				if (!mod->privateNames.count(kv.first)) names.push_back(kv.first);
			for (auto &kv : mod->globals)
				if (!mod->privateNames.count(kv.first)) names.push_back(kv.first);
		}
		for (auto &n : names) {
			VarInfo vi;
			vi.isConst = true;
			if (privateModuleName(*mod, n, lib, s->line, s->col)) {
				vi.type = tInvalid();
			} else if (mod->funcs.count(n)) {
				vi.kind = VarInfo::Function;
				vi.funcs = mod->funcs[n];
				vi.type = vi.funcs[0]->type;
			} else if (mod->classes.count(n)) {
				vi.kind = VarInfo::Class;
				vi.cls = n;
				classes[n] = mod->classes[n];
				vi.type = tClassObj(n);
			} else if (mod->globals.count(n)) {
				vi.kind = VarInfo::Import;
				vi.type = mod->globals[n];
			} else if (gen::isImported(n)) {
				continue; // a generic of the module: found by name where it is used
			} else {
				err("unknown-name", "the module \"" + lib + "\" has no name '" + n + "'", s->line, s->col, n, "not in the module");
				vi.type = tInvalid();
			}
			declare(n, vi);
		}
		return;
	}
	if (std::string out = ylang::leftOutModule(lib); !out.empty()) {
		err("module-left-out", out, s->line, s->col, lib, "left out of this build");
		for (auto &n : s->symbols)
			if (n != "*") declare(n, VarInfo{VarInfo::Local, tInvalid()});
		declare(lib, VarInfo{VarInfo::Local, tInvalid()});
		return;
	}
	if (!strictKnownModule(lib)) {
		std::string why;
		strictLibrary(lib, &why);
		bool installed = why.find("has no signature file") != std::string::npos || why.find("not valid JSON") != std::string::npos; // the library is there, its description is not
		const bool absent = !installed && libraryFile(lib).empty();
		Diagnostic &d = err("no-signature", absent ? "the library '" + lib + "' is not installed" : "the library '" + lib + "' has no strict signatures" + (installed ? "" : " yet"), s->line, s->col, lib, absent ? "not installed" : "no signatures");
		if (absent) d.helps.push_back("install it with `yenv install " + lib + "`, or to import a file name it with its extension: import \"" + lib + ".ymm\"");
		if (installed) {
			d.helps.push_back("covered: the modules of the standard library and every library with a signature file (docs/libraries.md); the rest need a file without `#mode=strict`");
			d.helps.push_back(why);
		} else
			d.helps.push_back("covered: the modules of the standard library and every library with a signature file (docs/libraries.md); the rest need a file without `#mode=strict`");
		for (auto &n : s->symbols)
			if (n != "*")
				declare(n, VarInfo{VarInfo::Local, tInvalid()});
		declare(lib, VarInfo{VarInfo::Local, tInvalid()});
		return;
	}
	if (lib == "Vector" && (s->symbols.empty() || std::find(s->symbols.begin(), s->symbols.end(), "vector") != s->symbols.end() || (s->symbols.size() == 1 && s->symbols[0] == "*")))
		vectorLib = true;
	if (s->symbols.empty()) {
		VarInfo vi;
		vi.kind = VarInfo::Module;
		vi.module = lib;
		vi.type = tModule(lib);
		vi.isConst = true;
		declare(lib, vi);
		return;
	}
	std::vector<std::string> names = s->symbols;
	if (names.size() == 1 && names[0] == "*") {
		names.clear();
		for (auto &n : strictRowNames("@" + lib))
			names.push_back(n);
		for (auto &kv : strictModuleConstants(lib))
			if (!strictLibrary(lib) || strictRows("@" + lib, kv.first).empty()) // a library class with a constructor is a function row; its name is not read
				names.push_back(kv.first);
	}
	for (auto &n : names) {
		if (lib == "Vector" && n == "vector") continue; // the constructor: a built-in name once imported
		VarInfo vi;
		vi.isConst = true;
		vi.module = lib;
		auto c = strictModuleConstants(lib).find(n);
		if (c != strictModuleConstants(lib).end() && (!strictLibrary(lib) || strictRows("@" + lib, n).empty())) {
			vi.kind = VarInfo::Import;
			vi.type = c->second;
		} else if (!strictRows("@" + lib, n).empty()) {
			vi.kind = VarInfo::Import;
			vi.type = tAny("@fn");
		} else if (const StrictLib *sl = strictLibrary(lib); sl && sl->classes.count(n)) { // a class with no constructor: its name is a type here
			vi.kind = VarInfo::Import;
			vi.type = tModule(sl->classes.at(n));
		} else {
			err("no-signature", "'" + n + "' of the library '" + lib + "' has no strict signature yet", s->line, s->col, n, "no signature");
			vi.type = tInvalid();
		}
		declare(n, vi);
		importedFrom[n] = lib;
	}
}

// ------------------------------------------------------------------ narrowing
// does evaluating this (already typed) expression possibly run code that changes a field? (see callCanMutate)
bool StrictTc::mayMutate(Expr *e) {
	bool r = false;
	sw::visit(e, [&](Expr *x) { r = r || callCanMutate(x); });
	return r;
}

// two tests of one name hold at once (`x is not None and x is not int`): the alternatives both leave
static TypeP bothNarrow(TypeP a, TypeP b) {
	if (a == b) return a;
	auto alts = [](TypeP t) { return t->k == TK::Union ? t->args : std::vector<TypeP>{t}; };
	std::vector<TypeP> both;
	const std::vector<TypeP> bs = alts(b);
	for (TypeP t : alts(a))
		if (std::find(bs.begin(), bs.end(), t) != bs.end()) both.push_back(t);
	return both.empty() ? b : tUnion(both);
}
static void addNarrows(std::map<std::string, TypeP> &to, const std::map<std::string, TypeP> &from) {
	for (auto &kv : from) {
		auto it = to.find(kv.first);
		if (it == to.end()) to[kv.first] = kv.second;
		else it->second = bothNarrow(it->second, kv.second);
	}
}

void StrictTc::narrowFor(Expr *c, std::map<std::string, TypeP> &pos, std::map<std::string, TypeP> &neg) {
	if (!c || c->type != ExprType::BINARY)
		return;
	auto *b = static_cast<BinExpr *>(c);
	if (b->op == TokenType::NOT && b->right) {
		narrowFor(b->right, neg, pos);
		return;
	}
	TestInfo ti;
	if (parseTest(c, ti)) { // S18: `x is int`, `typeof(x) === "integer"`, `x !== None`, `x is Circle`
		if (ti.src && ti.src->type == ExprType::GET) { // a field path (only `C | None` -> `C`: the native backend reads such a field the same way narrowed or not) (`b.inner`, `self.top`): see killPaths for when it stops holding
			std::string key = pathKey(ti.src);
			TypeP cur = ti.src->sty;
			if (key.empty() || !cur)
				return;
			TypeP y = narrowedBy(cur, ti, true), no = narrowedBy(cur, ti, false);
			// `C | None` -> `C`, and `T | None` -> `T` for a scalar T (the native backend holds the latter as a std::optional and unwraps a narrowed read)
			auto okTo = [&](TypeP t) {
				if (t->k == TK::Class)
					return true;
				bool scalar = t->k == TK::Int || t->k == TK::Float || t->k == TK::Bool || t->k == TK::Str || t->k == TK::Enum || t->k == TK::Fixed;
				return scalar && cur->k == TK::Union && cur->args.size() == 2 && (cur->args[0]->k == TK::None || cur->args[1]->k == TK::None);
			};
			if (y != cur && !okTo(y))
				y = cur;
			if (no != cur && !okTo(no))
				no = cur;
			if (y != cur || no != cur)
				narrowAt[key] = {b->line, b->col};
			if (y != cur)
				pos[key] = y;
			if (no != cur)
				neg[key] = no;
			return;
		}
		if (!ti.src || ti.src->type != ExprType::VAR)
			return;
		const std::string &n = static_cast<VarExpr *>(ti.src)->name;
		VarInfo *vi = lookup(n);
		if (!vi)
			return;
		TypeP cur = varType(n, vi);
		TypeP y = narrowedBy(cur, ti, true), no = narrowedBy(cur, ti, false);
		if (y != cur || no != cur)
			narrowAt[n] = {b->line, b->col};
		if (y != cur)
			pos[n] = y;
		if (no != cur)
			neg[n] = no;
		return;
	}
	if (b->op == TokenType::AND && b->left && b->right) {
		std::map<std::string, TypeP> p1, n1, p2, n2;
		narrowFor(b->left, p1, n1);
		narrowFor(b->right, p2, n2);
		bool later = mayMutate(b->right); // `a.f !== None and g()`: g runs after the test, so a field narrowing of the left side is stale
		for (auto &kv : p1) if (!later || kv.first.find('.') == std::string::npos) pos[kv.first] = kv.second;
		addNarrows(pos, p2);
	} else if (b->op == TokenType::OR && b->left && b->right) {
		std::map<std::string, TypeP> p1, n1, p2, n2;
		narrowFor(b->left, p1, n1);
		narrowFor(b->right, p2, n2);
		bool later = mayMutate(b->right);
		for (auto &kv : n1) if (!later || kv.first.find('.') == std::string::npos) neg[kv.first] = kv.second;
		addNarrows(neg, n2);
	}
}
// after `x = v` / `let x: T | None = v` with a value that is surely not None (or surely None): x has that type until the next write or join
void StrictTc::narrowStore(const std::string &n, int line, int col, TypeP declared, TypeP vt) {
	if (!declared || declared->k != TK::Union || !declared->hasNone() || !vt || vt->k == TK::Invalid || vt->k == TK::Any)
		return;
	if (!strictAssignable(vt, declared))
		return;
	if (vt->k == TK::None || vt->hasNone())
		return; // only a surely non-None value narrows: after `x = None` the old messages (possibly-none) stay
	VarInfo *vi = lookup(n);
	if (!vi || vi->kind == VarInfo::Global || vi->isRefParam)
		return; // a global or a reference parameter can change behind the narrowing
	setNarrow(n, tWithoutNone(declared)); // not vt: a union of float before int stores an int as a float
	narrows.back().store[n] = {line, col};
}

void StrictTc::applyNarrow(const std::map<std::string, TypeP> &m) {
	for (auto &kv : m) {
		setNarrow(kv.first, kv.second);
		size_t dot = kv.first.find('.');
		if (dot != std::string::npos) { // a field path: a reference taken to its root anywhere in the function makes it unsafe (checked in finishNarrowing)
			auto at = narrowAt.find(kv.first);
			if (at != narrowAt.end() && !fn.name.empty())
				pendingNarrow.push_back({kv.first.substr(0, dot), at->second.first, at->second.second, false, false});
			continue;
		}
		VarInfo *vi = lookup(kv.first);
		auto at = narrowAt.find(kv.first);
		if (vi && at != narrowAt.end() && !fn.name.empty())
			pendingNarrow.push_back({kv.first, at->second.first, at->second.second, vi->kind == VarInfo::Global, vi->isRefParam});
	}
}

// ------------------------------------------------------------------ flow helpers
// does the body end with a plain `n = value` (value surely not None) with no other write to n after the statement before it?
bool StrictTc::endsWithValue(std::vector<Stmt *> &body, const std::string &n) {
	for (size_t k = body.size(); k-- > 0;) {
		Stmt *st = body[k];
		if (!st)
			continue;
		if (st->type == StmtType::ASSIGN) {
			auto *a = static_cast<AssignStmt *>(st);
			if (a->target && a->target->type == ExprType::VAR && static_cast<VarExpr *>(a->target)->name == n && (a->op == TokenType::ASSIGN || a->op == TokenType::COLON_EQ))
				return a->value && a->value->sty && a->value->sty->k != TK::Invalid && a->value->sty->k != TK::None && !a->value->sty->hasNone();
		}
		std::vector<Stmt *> one{st};
		std::set<std::string> w;
		assignedIn(one, w);
		if (w.count(n))
			return false;
	}
	return false;
}
// does every write to n in the body store a value that fits `nt`?
bool StrictTc::assignsWithin(std::vector<Stmt *> &body, const std::string &n, TypeP nt) {
	bool ok = true;
	sw::visitStmts(body, [&](Stmt *st) {
		if (st->type == StmtType::ASSIGN) {
			auto *a = static_cast<AssignStmt *>(st);
			if (a->target && a->target->type == ExprType::VAR && static_cast<VarExpr *>(a->target)->name == n && (a->op == TokenType::ASSIGN || a->op == TokenType::COLON_EQ))
				ok = ok && a->value && a->value->sty && a->value->sty->k != TK::Invalid && !a->value->sty->hasNone() && a->value->sty->k != TK::None && strictAssignable(a->value->sty, nt);
		} else if (st->type == StmtType::MULTI_ASSIGN) {
			for (auto *t : static_cast<MultiAssignStmt *>(st)->targets)
				if (t && t->type == ExprType::VAR && static_cast<VarExpr *>(t)->name == n)
					ok = false;
		} else if (st->type == StmtType::DELETE) {
			auto *d = static_cast<DeleteStmt *>(st);
			if (d->target && d->target->type == ExprType::VAR && static_cast<VarExpr *>(d->target)->name == n)
				ok = false;
		} else if (st->type == StmtType::FOR_EACH) {
			for (auto &lv : static_cast<ForEachStmt *>(st)->loopVars)
				if (lv == n)
					ok = false;
		}
	}, [&](Expr *) {});
	return ok;
}
bool StrictTc::terminates(const std::vector<Stmt *> &body) {
	for (Stmt *s : body) {
		if (!s)
			continue;
		switch (s->type) {
		case StmtType::RETURN:
		case StmtType::THROW:
		case StmtType::BREAK:
		case StmtType::CONTINUE:
		case StmtType::SKIP: // (it ends the round, like `continue`)
			return true;
		case StmtType::IF: {
			auto *i = static_cast<IfStmt *>(s);
			if (i->condition && i->condition->type == ExprType::BOOL && static_cast<BoolExpr *>(i->condition)->value && terminates(i->body))
				return true; // a pruned generic test (genericNarrow): only this branch is left
			if (i->elseBody.empty())
				break;
			bool all = terminates(i->body) && terminates(i->elseBody);
			for (auto &e : i->elifs)
				all = all && terminates(e.second);
			if (all)
				return true;
			break;
		}
		case StmtType::EXPR: {
			auto *e = static_cast<ExprStmt *>(s)->expr;
			if (e && e->type == ExprType::CALL && !static_cast<CallExpr *>(e)->callee && static_cast<CallExpr *>(e)->name == "exit")
				return true;
			break;
		}
		default:
			break;
		}
	}
	return false;
}
void StrictTc::assignedIn(const std::vector<Stmt *> &body, std::set<std::string> &names) {
	StrictTc::eachStmtPublic(body, [&](Stmt *s) {
		auto note = [&](Expr *t) {
			while (t && (t->type == ExprType::INDEX || t->type == ExprType::GET))
				t = t->type == ExprType::INDEX ? static_cast<IndexExpr *>(t)->base : static_cast<GetExpr *>(t)->object;
			if (t && t->type == ExprType::VAR)
				names.insert(static_cast<VarExpr *>(t)->name);
		};
		if (s->type == StmtType::ASSIGN)
			note(static_cast<AssignStmt *>(s)->target);
		else if (s->type == StmtType::MULTI_ASSIGN)
			for (auto *t : static_cast<MultiAssignStmt *>(s)->targets)
				note(t);
		else if (s->type == StmtType::DELETE)
			note(static_cast<DeleteStmt *>(s)->target);
	});
}
void StrictTc::eachStmtPublic(const std::vector<Stmt *> &body, const std::function<void(Stmt *)> &fn) {
	for (Stmt *s : body) {
		if (!s)
			continue;
		fn(s);
		switch (s->type) {
		case StmtType::IF: {
			auto *i = static_cast<IfStmt *>(s);
			eachStmtPublic(i->body, fn);
			for (auto &e : i->elifs)
				eachStmtPublic(e.second, fn);
			eachStmtPublic(i->elseBody, fn);
			break;
		}
		case StmtType::WHILE: eachStmtPublic(static_cast<WhileStmt *>(s)->body, fn); break;
		case StmtType::DO_WHILE: eachStmtPublic(static_cast<DoWhileStmt *>(s)->body, fn); break;
		case StmtType::FOR: {
			auto *f = static_cast<ForStmt *>(s);
			eachStmtPublic(f->inits, fn);
			eachStmtPublic(f->steps, fn);
			eachStmtPublic(f->body, fn);
			break;
		}
		case StmtType::FOR_EACH: eachStmtPublic(static_cast<ForEachStmt *>(s)->body, fn); break;
		case StmtType::SWITCH: {
			auto *sw = static_cast<SwitchStmt *>(s);
			for (auto &c : sw->cases)
				eachStmtPublic(c.body, fn);
			eachStmtPublic(sw->defaultBody, fn);
			break;
		}
		case StmtType::TRY: {
			auto *t = static_cast<TryStmt *>(s);
			eachStmtPublic(t->tryBlock, fn);
			for (auto &c : t->catches)
				eachStmtPublic(c.body, fn);
			eachStmtPublic(t->elseBlock, fn);
			eachStmtPublic(t->finallyBlock, fn);
			break;
		}
		default:
			break;
		}
	}
}

// ------------------------------------------------------------------ statements
void StrictTc::block(std::vector<Stmt *> &body, bool newScope) {
	if (newScope)
		push();
	for (size_t k = 0; k < body.size(); k++) {
		Stmt *s = body[k];
		stmt(s);
		if (genInst && k + 1 < body.size() && s && s->type == StmtType::IF) { // `if p is str: { return ... }` where T is str: what follows cannot run in this instance, so it is not checked, as a dead branch is not
			auto *i = static_cast<IfStmt *>(s);
			if (i->condition && i->condition->type == ExprType::BOOL && static_cast<BoolExpr *>(i->condition)->value && i->elifs.empty() && i->elseBody.empty() && terminates(i->body)) body.resize(k + 1);
		}
	}
	if (newScope)
		pop();
}

void StrictTc::checkCondition(Expr *c) {
	if (!c)
		return;
	TypeP t = unbound(expr(c)); // every static type has a truthiness (as in the VM)
	if (refuseVar(t, "a condition", c)) // generics 1: T is any type, its truth is not a property of the generic
		return;
	if (t && t->k == TK::Class && findMethods(t->name, "__to_bool__"))
		killPaths(); // the truth of an object runs its __to_bool__
}

void StrictTc::checkLet(LetStmt *l) {
	std::string nm = l->name;
	bool field = nm.rfind("self.", 0) == 0 || nm.rfind("obj.", 0) == 0;
	if (field)
		killField(nm.substr(nm.find('.') + 1)); // `let self.f = v` writes a field
	TypeP declared = nullptr;
	if (l->spec)
		declared = resolveSpec(l->spec.get(), ValueType::NOTYPE, false, l->line, l->col, "'" + nm + "'");
	TypeP vt = nullptr;
	if (!field && declared && declared->k == TK::Func && l->value && l->value->type == ExprType::LAMBDA) {
		// `let fact: function[(int) -> int] = lambda ...` may call `fact` in its own body: the name exists (with the written type) while the body is checked
		VarInfo pre;
		pre.kind = fn.name.empty() && scopes.size() == 1 ? VarInfo::Global : VarInfo::Local;
		pre.type = declared;
		pre.isConst = l->isConst;
		declare(nm, pre);
	}
	if (l->value)
		vt = expr(l->value, declared);
	TypeP t;
	if (field) {
		std::string fname = nm.substr(nm.find('.') + 1);
		const FieldInfo *fi = fn.cls ? findField(fn.cls->name, fname) : nullptr;
		t = declared ? declared : (fi && fi->type ? fi->type : (vt ? vt : tInvalid()));
		if (declared && vt)
			checkAgainst(l->value, declared, "initialise field '" + fname + "'");
		else if (!declared && fi && fi->type && vt && fi->type != vt)
			checkAgainst(l->value, fi->type, "initialise field '" + fname + "'");
		l->sty = t;
		l->strict = !dynamicFile;
		return;
	}
	if (declared) {
		t = declared;
		if (l->value)
			checkAgainst(l->value, declared, "initialise '" + nm + "'");
	} else if (vt && l->asNarrow) {
		t = asTest ? narrowedBy(vt, *asTest, true) : vt; // `if v is int as n:` n has the narrowed type (a union stays a union)
		if (asTest && !asTest->neg && asTest->lib) { // `if o is OpenNN.Adam as a:` with o an OpenNN.Optimizer (or a union with it)
			bool down = t->k == TK::Class && (t->name == "object" || strictAssignable(asTest->lib, t));
			if (t->k == TK::Union) for (TypeP a : t->args) down |= a->k == TK::Class && strictAssignable(asTest->lib, a);
			if (down) t = asTest->lib;
		} else if (asTest && !asTest->neg && !asTest->cls.empty() && vt->k == TK::Class && vt->name == "object" && !findClass("object"))
			t = tClass(asTest->cls); // `if o is Shape as s:` on an `object()`: the only way to its members
		else if (asTest && !asTest->neg && !asTest->cls.empty() && ownClass(asTest->cls)) { // `if s is Circle as c:` with s a Shape (or Shape | None): c is a Circle
			auto down = [&](TypeP a) { return a->k == TK::Class && a->name != asTest->cls && findClass(a->name) && descends(asTest->cls, a->name); };
			if (down(t))
				t = tClass(asTest->cls);
			else if (t->k == TK::Union) {
				bool any = false;
				for (TypeP a : t->args) if (down(a)) any = true;
				if (any) t = tClass(asTest->cls);
			}
		}
	} else if (vt) {
		t = vt;
		if (t->k == TK::None) {
			err("cannot-infer-type", "'" + nm + "' would have the type None: write the type, for example `let " + nm + ": int | None = None`", l->line, l->col, nm, "None only");
			t = tInvalid();
		} else if (t->k == TK::Union) {
			// `:=` locks the variable to the run-time type of its first value (TypeError on a later value of another type),
			// so a union would behave differently from its static type: the type must be written
			err("cannot-infer-type", "the type of '" + nm + "' cannot be inferred: the value is " + t->str() + (t->flex ? ", depending on run-time values" : ""), l->line, l->col, nm, t->str())
				.helps.push_back(t->flex ? "write the type: `let " + nm + ": float = ...` (an int result is widened), or `let " + nm + ": int = ...` when it is always an int" : "write the type: `let " + nm + ": " + t->str() + " = ...` (`:=` would lock the variable to the type of the first value)");
			t = tInvalid();
		} else if (t->k == TK::Any) {
			t = tInvalid();
		}
	} else
		t = tInvalid();
	l->sty = t;
	l->strict = !dynamicFile;
	long long cv = 0;
	const bool sizes = !field && l->isConst && l->value && foldInt(l->value, cv); // a local `let const N = 4` can size a stack_array too
	if (!field) {
		bool local = !(fn.name.empty() && scopes.size() == 1);
		if (local && (isStackArray(t) || isBitset(t))) {
			long long bytes = nativeBytes(t);
			if (bytes > 65536)
				err("native-too-big", t->str() + " is " + std::to_string(bytes) + " bytes: a local variable may hold at most 65536 (a global or a field up to 16 MiB; or use list[T])", l->line, l->col, nm, "too big for the stack");
		}
	}
	VarInfo vi;
	vi.kind = fn.name.empty() && scopes.size() == 1 ? VarInfo::Global : VarInfo::Local;
	vi.hasInt = sizes;
	vi.intVal = cv;
	vi.type = t;
	vi.isConst = l->isConst;
	if (l->value && l->value->type == ExprType::METHOD_CALL) { // `let r = rw.read()`: a read guard is a const view
		auto *mc = static_cast<MethodCallExpr *>(l->value);
		TypeP ot = mc->object ? mc->object->sty : nullptr;
		if (mc->method == "read" && ot && ot->k == TK::Class && ot->name == "rwlock")
			vi.isConst = vi.readGuard = true;
	}
	if (l->value && l->value->type == ExprType::VAR && !l->isConst && t) { // `let m = c` of a const collection that holds lists, strings or objects: the copy shares the const inner values
		VarInfo *src = lookup(static_cast<VarExpr *>(l->value)->name);
		TypeP st = src ? src->type : nullptr;
		TypeP el = st && st->k == TK::List && st->args.size() == 1 ? st->args[0] : st && st->k == TK::Dict && st->args.size() == 2 ? st->args[1] : nullptr;
		if (src && src->isConst && el && ((el->k == TK::List && !isStackArray(el)) || el->k == TK::Str || el->k == TK::Class)) // (the rows of a matrix are values, copied with it)
			vi.constInner = true;
	}
	if (!l->isConst && t->k == TK::Class && l->value && constSource(l->value))
		vi.holdsConst = true;
	declare(nm, vi);
	if (declared && vt && !l->asNarrow)
		narrowStore(nm, l->line, l->col, declared, vt);
	if (dumping && !quiet)
		dumpLocals[curFn].push_back({l->line, "let " + nm + ": " + t->str()});
}

void StrictTc::checkMultiLet(MultiLetStmt *m) {
	m->strict = !dynamicFile;
	m->stys.assign(m->names.size(), tInvalid());
	if (m->unpack && !m->values.empty() && m->values[0]) {
		TypeP src = expr(m->values[0]);
		std::vector<TypeP> el;
		if (src->k == TK::Tuple && src->flex) {
			for (size_t k = 0; k < m->names.size(); k++)
				el.push_back(src->args[0]);
		} else if (src->k == TK::Tuple) {
			if (src->args.size() != m->names.size())
				err("bad-subscript", "cannot unpack " + src->str() + " into " + std::to_string(m->names.size()) + " names", m->line, m->col, "", "")
					.helps.push_back("the tuple has " + std::to_string(src->args.size()) + " elements");
			for (size_t k = 0; k < m->names.size(); k++)
				el.push_back(k < src->args.size() ? src->args[k] : tInvalid());
		} else if (src->k == TK::List || src->k == TK::Set || src->k == TK::Vector) {
			for (size_t k = 0; k < m->names.size(); k++)
				el.push_back(src->args[0]);
		} else if (src->k == TK::Str || src->k == TK::Range) {
			for (size_t k = 0; k < m->names.size(); k++)
				el.push_back(strictIterElem(src));
		} else {
			if (src->k != TK::Invalid)
				err("bad-subscript", "cannot unpack a value of type " + src->str() + " into " + std::to_string(m->names.size()) + " names", m->line, m->col, "", src->str());
			el.assign(m->names.size(), tInvalid());
		}
		for (size_t k = 0; k < m->names.size(); k++) {
			TypeP t = el[k];
			if (k < m->specs.size() && m->specs[k]) {
				TypeP d = resolveSpec(m->specs[k].get(), ValueType::NOTYPE, false, m->line, m->col, "'" + m->names[k] + "'");
				if (t->k != TK::Invalid && !strictAssignable(t, d))
					mismatch("unpack into '" + m->names[k] + "'", t, d, m->values[0]);
				t = d;
			}
			m->stys[k] = t;
			VarInfo vi;
			vi.kind = fn.name.empty() && scopes.size() == 1 ? VarInfo::Global : VarInfo::Local;
			vi.type = t;
			vi.isConst = m->isConsts[k];
			vi.holdsConst = !m->isConsts[k] && t->k == TK::Class && constSrcAny(m->values[0]); // an object unpacked from a const tuple or list stays const
			declare(m->names[k], vi);
			if (dumping && !quiet)
				dumpLocals[curFn].push_back({m->line, "let " + m->names[k] + ": " + t->str()});
		}
		return;
	}
	// `let a, b := 1, 2` / `let a: int, b: int = 1, 2` / `let u, v: int`
	for (size_t k = 0; k < m->names.size(); k++) {
		const std::string &n = m->names[k];
		bool field = n.rfind("self.", 0) == 0 || n.rfind("obj.", 0) == 0;
		TypeP declared = nullptr;
		if (k < m->specs.size() && m->specs[k])
			declared = resolveSpec(m->specs[k].get(), ValueType::NOTYPE, false, m->line, m->col, "'" + n + "'");
		Expr *v = k < m->values.size() ? m->values[k] : nullptr;
		TypeP vt = v ? expr(v, declared) : nullptr;
		TypeP t = declared ? declared : (vt ? vt : tInvalid());
		if (declared && v)
			checkAgainst(v, declared, "initialise '" + n + "'");
		if (!declared && (t->k == TK::None || t->k == TK::Union)) {
			err("cannot-infer-type", "the type of '" + n + "' cannot be inferred from " + t->str(), m->line, m->col, n, t->str());
			t = tInvalid();
		}
		m->stys[k] = t;
		if (field) {
			continue;
		}
		VarInfo vi;
		vi.kind = fn.name.empty() && scopes.size() == 1 ? VarInfo::Global : VarInfo::Local;
		vi.type = t;
		vi.isConst = k < m->isConsts.size() && m->isConsts[k];
		vi.holdsConst = !vi.isConst && t->k == TK::Class && v && constSource(v);
		declare(n, vi);
		if (dumping && !quiet)
			dumpLocals[curFn].push_back({m->line, "let " + n + ": " + t->str()});
	}
}

// the root variable of an assignment target (`a.b[i]` -> a)
static Expr *rootOf(Expr *t) {
	while (t && (t->type == ExprType::INDEX || t->type == ExprType::GET))
		t = t->type == ExprType::INDEX ? static_cast<IndexExpr *>(t)->base : static_cast<GetExpr *>(t)->object;
	return t;
}

bool StrictTc::isConstTarget(Expr *t, std::string *what, bool recv) {
	// a write through a `const` name, a const field or a const parameter
	Expr *r = rootOf(t);
	lastConstWasGuard = false;
	lastConstHeld = false;
	if (t && t->type == ExprType::VAR) {
		VarInfo *vi = lookup(static_cast<VarExpr *>(t)->name);
		if (vi && vi->isConst) {
			*what = static_cast<VarExpr *>(t)->name;
			lastConstWasGuard = vi->readGuard;
			return true;
		}
		if (vi && recv && vi->holdsConst) { // a method call through a variable that holds a const object
			*what = static_cast<VarExpr *>(t)->name;
			lastConstHeld = true;
			return true;
		}
		return false;
	}
	if (t && t->type == ExprType::GET) {
		auto *g = static_cast<GetExpr *>(t);
		TypeP ot = g->object->sty;
		std::string cn = ot && ot->k == TK::Class ? ot->name : ot && ot->k == TK::ClassObj ? ot->name : "";
		if (!cn.empty())
			if (const FieldInfo *f = findField(cn, g->name))
				if (f->isConst && !(fn.isCtor && fn.cls && f->owner == fn.cls->name && g->object->type == ExprType::VAR && static_cast<VarExpr *>(g->object)->name == "self")) {
					*what = cn + "." + g->name;
					return true;
				}
	}
	if (r && r->sty && r->sty->k == TK::Class && (r->type == ExprType::METHOD_CALL || r->type == ExprType::CALL) && (r != t || recv) && constSource(r)) { // `team.best().n = 1` where team is const and best() hands out what it holds
		*what = r->type == ExprType::CALL ? static_cast<CallExpr *>(r)->name + "()" : static_cast<MethodCallExpr *>(r)->method + "()";
		lastConstHeld = true;
		return true;
	}
	if (r && r != t && r->type == ExprType::VAR) {
		VarInfo *vi = lookup(static_cast<VarExpr *>(r)->name);
		if (vi && vi->constInner && !vi->isConst) { // a write into an element of an element (a method call on an element counts as one level less)
			int depth = 0;
			for (Expr *x = t; x && x != r; x = x->type == ExprType::INDEX ? static_cast<IndexExpr *>(x)->base : x->type == ExprType::GET ? static_cast<GetExpr *>(x)->object : r)
				depth++;
			if (depth >= (recv ? 1 : 2)) {
				*what = static_cast<VarExpr *>(r)->name + "[...]";
				return true;
			}
		}
		if (vi && vi->isConst && vi->kind != VarInfo::Class) {
			*what = static_cast<VarExpr *>(r)->name;
			lastConstWasGuard = vi->readGuard;
			return true;
		}
		bool viaField = t->type == ExprType::GET; // D218: also `best.items[0] = x` / `best.d[k] = x`: an element of a field of the object
		for (Expr *x = t; !viaField && x && x != r;) { if (x->type == ExprType::GET) viaField = true; x = x->type == ExprType::INDEX ? static_cast<IndexExpr *>(x)->base : x->type == ExprType::GET ? static_cast<GetExpr *>(x)->object : r; }
		if (vi && vi->holdsConst && viaField) { // `best.n = 1` where best may hold a const object
			*what = static_cast<VarExpr *>(r)->name;
			lastConstHeld = true;
			return true;
		}
	}
	return false;
}

// a call of a user function that returns one of its `const` parameters as it is
static bool returnsConstParam(const FuncInfo &f) {
	if (!f.decl)
		return false;
	bool any = false;
	sw::visitStmts(f.decl->body, [&](Stmt *s) {
		if (s->type != StmtType::RETURN)
			return;
		Expr *v = static_cast<ReturnStmt *>(s)->value;
		if (v && v->type == ExprType::VAR)
			for (auto &p : f.params)
				if (p.isConst && p.name == static_cast<VarExpr *>(v)->name)
					any = true;
	}, [&](Expr *) {});
	return any;
}

std::vector<VarInfo *> &StrictTc::markable0() {
	auto &g = scopes[0];
	const VarInfo *first = g.empty() ? nullptr : &g.begin()->second;
	if (g.size() != m0Size || first != m0First) {
		m0Cache.clear();
		for (auto &kv : g)
			if (kv.second.kind == VarInfo::Local || kv.second.kind == VarInfo::Param || kv.second.kind == VarInfo::Global) m0Cache.push_back(&kv.second);
		m0Size = g.size();
		m0First = first;
	}
	return m0Cache;
}
std::map<VarInfo *, bool> StrictTc::constMarks() {
	std::map<VarInfo *, bool> m;
	for (size_t i = 0; i < scopes.size(); i++) {
		if (i == 0) { for (VarInfo *v : markable0()) if (v->holdsConst) m[v] = true; continue; }
		for (auto &kv : scopes[i])
			if (kv.second.holdsConst) m[&kv.second] = true;
	}
	return m;
}
void StrictTc::setConstMarks(const std::map<VarInfo *, bool> &m) {
	for (size_t i = 0; i < scopes.size(); i++) {
		if (i == 0) { for (VarInfo *v : markable0()) v->holdsConst = m.count(v) > 0; continue; }
		for (auto &kv : scopes[i])
			kv.second.holdsConst = m.count(&kv.second) > 0;
	}
}
void StrictTc::cfBegin(ConstFlow &f) { f.base = constMarks(); }
void StrictTc::cfBranch(ConstFlow &f) { setConstMarks(f.base); }
void StrictTc::cfEndBranch(ConstFlow &f, bool leavesFunction) {
	if (leavesFunction) { f.anyExit = true; return; }
	f.hasFall = true;
	for (auto &kv : constMarks()) f.joined[kv.first] = true;
}
void StrictTc::cfEnd(ConstFlow &f, bool allCovered) {
	if (!allCovered) for (auto &kv : f.base) f.joined[kv.first] = true;
	setConstMarks(f.hasFall || !allCovered ? f.joined : f.base);
}
static bool leavesFunction(const std::vector<Stmt *> &b) { return !b.empty() && (b.back()->type == StmtType::RETURN || b.back()->type == StmtType::THROW); }
// a loop body: marks an assignment inside it sets reach the writes before it on the next iteration, so the body is checked again with them (diagnostics are one per position)
void StrictTc::loopConst(const std::function<void()> &body) {
	auto entry = constMarks();
	std::set<VarInfo *> ever, *outer = constEver;
	constEver = &ever;
	body();
	std::set<VarInfo *> live; // variables declared inside the body are gone
	for (size_t i = 0; i < scopes.size(); i++) { if (i == 0) { for (VarInfo *v : markable0()) live.insert(v); continue; } for (auto &kv : scopes[i]) live.insert(&kv.second); }
	for (auto it = ever.begin(); it != ever.end();) it = live.count(*it) ? std::next(it) : ever.erase(it);
	bool again = false;
	for (VarInfo *v : ever) if (!entry.count(v)) again = true;
	if (again) {
		auto start = entry;
		for (VarInfo *v : ever) start[v] = true;
		setConstMarks(start);
		body();
	}
	constEver = outer;
	if (outer) outer->insert(ever.begin(), ever.end());
	auto end = constMarks(); // the loop may run zero times or stop anywhere: what was const before or got set inside stays const
	for (auto &kv : entry) end[kv.first] = true;
	for (VarInfo *v : ever) end[v] = true;
	setConstMarks(end);
}

bool StrictTc::constSrcAny(Expr *e) {
	if (!e || !e->sty)
		return false;
	if (e->sty->k == TK::Class)
		return constSource(e);
	std::string cw;
	if (e->type == ExprType::VAR) {
		VarInfo *vi = lookup(static_cast<VarExpr *>(e)->name);
		return vi && vi->kind != VarInfo::Class && vi->kind != VarInfo::Function && vi->kind != VarInfo::Module && vi->kind != VarInfo::Import && vi->isConst && !vi->nameOnly && !vi->readGuard;
	}
	if (e->type == ExprType::INDEX || e->type == ExprType::GET) {
		Expr *r = rootOf(e);
		VarInfo *vi = r && r->type == ExprType::VAR ? lookup(static_cast<VarExpr *>(r)->name) : nullptr;
		return !(vi && vi->nameOnly) && isConstTarget(e, &cw);
	}
	if (e->type == ExprType::CALL && !static_cast<CallExpr *>(e)->callee) {
		VarInfo *vi = lookup(static_cast<CallExpr *>(e)->name);
		return vi && vi->kind == VarInfo::Function && vi->funcs.size() == 1 && returnsConstParam(*vi->funcs[0]);
	}
	if (e->type == ExprType::METHOD_CALL) { // `h.get()` on a const receiver where get returns state of self
		auto *m = static_cast<MethodCallExpr *>(e);
		TypeP ot = m->object ? m->object->sty : nullptr;
		return ot && ot->k == TK::Class && constSrcAny(m->object) && methodReturnsSelfState(ot->name, m->method);
	}
	return false;
}

bool StrictTc::constSource(Expr *e) {
	if (!e || !e->sty || e->sty->k != TK::Class)
		return false;
	std::string cw;
	if (e->type == ExprType::VAR) {
		VarInfo *vi = lookup(static_cast<VarExpr *>(e)->name);
		return vi && vi->kind != VarInfo::Class && vi->kind != VarInfo::Function && ((vi->isConst && !vi->nameOnly) || vi->holdsConst);
	}
	if (e->type == ExprType::TERNARY)
		return constSource(static_cast<TernaryExpr *>(e)->trueBranch) || constSource(static_cast<TernaryExpr *>(e)->falseBranch);
	if (e->type == ExprType::INDEX && static_cast<IndexExpr *>(e)->base->sty && static_cast<IndexExpr *>(e)->base->sty->k == TK::Tuple)
		return true; // a tuple is const, and so is an object read out of it
	if (e->type == ExprType::INDEX || e->type == ExprType::GET) {
		Expr *r = rootOf(e);
		VarInfo *vi = r && r->type == ExprType::VAR ? lookup(static_cast<VarExpr *>(r)->name) : nullptr;
		return (vi && vi->holdsConst && vi->kind != VarInfo::Class) || (!(vi && vi->nameOnly) && isConstTarget(e, &cw));
	}
	if (e->type == ExprType::CALL && !static_cast<CallExpr *>(e)->callee) {
		VarInfo *vi = lookup(static_cast<CallExpr *>(e)->name);
		return vi && vi->kind == VarInfo::Function && vi->funcs.size() == 1 && returnsConstParam(*vi->funcs[0]);
	}
	if (e->type == ExprType::METHOD_CALL) {
		auto *m = static_cast<MethodCallExpr *>(e);
		TypeP ot = m->object ? m->object->sty : nullptr;
		return ot && ot->k == TK::Class && constSrcAny(m->object) && methodReturnsSelfState(ot->name, m->method);
	}
	return false;
}

bool StrictTc::lvalue(Expr *e) { return e && (e->type == ExprType::VAR || e->type == ExprType::INDEX || e->type == ExprType::GET || (e->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(e)->mode == CopyMode::REF)); }

// a second copy of a place that can be read twice (`p`, `self.pos`, `xs[i]`); null for one with calls in it
static Expr *copyPlace(Expr *e) {
	Expr *r = nullptr;
	if (e->type == ExprType::VAR) r = new VarExpr(static_cast<VarExpr *>(e)->name);
	else if (e->type == ExprType::STRING) r = new StringExpr(static_cast<StringExpr *>(e)->val);
	else if (e->type == ExprType::NUMBER) r = new NumberExpr(*static_cast<NumberExpr *>(e));
	else if (e->type == ExprType::GET) {
		auto *g = static_cast<GetExpr *>(e);
		if (Expr *o = copyPlace(g->object)) r = new GetExpr(o, g->name);
	} else if (e->type == ExprType::INDEX) {
		auto *x = static_cast<IndexExpr *>(e);
		Expr *b = copyPlace(x->base), *i = b && x->index ? copyPlace(x->index) : nullptr;
		if (i) r = new IndexExpr(b, i);
	}
	if (r) r->line = e->line, r->col = e->col;
	return r;
}

void StrictTc::checkAssign(AssignStmt *a) {
	struct KillAfter {
		StrictTc *t;
		Expr *target;
		~KillAfter() { // a store into a field called f (through any object, aliases included) ends the narrowings of paths that end in f; an element store of an object runs user code
			if (target && target->type == ExprType::GET)
				t->killField(static_cast<GetExpr *>(target)->name);
			else if (target && target->type == ExprType::INDEX)
				t->killPaths();
		}
	} killAfter{this, a->target};
	assignTargetNode = a->target && a->target->type == ExprType::GET ? static_cast<GetExpr *>(a->target) : nullptr;
	TypeP target = a->target ? expr(a->target) : tInvalid();
	assignTargetNode = nullptr;
	if (a->target && a->target->type == ExprType::VAR)
		if (VarInfo *vi = lookup(static_cast<VarExpr *>(a->target)->name))
			if ((vi->kind == VarInfo::Local || vi->kind == VarInfo::Param || vi->kind == VarInfo::Global) && vi->type)
				target = vi->type; // the declared type, not the narrowed one
	if (isSpan(target) && a->target && a->target->type == ExprType::VAR)
		err("span-resize", "a span parameter cannot be assigned: it is a view of the caller's list (change its elements, not the view)", a->target->line, a->target->col, "", "span");
	std::string cw;
	if (a->target && isConstTarget(a->target, &cw)) {
		const bool held = lastConstHeld;
		Diagnostic &d = err("const-write", "cannot assign to '" + cw + "': it is const (ConstError at run time)" + (held ? " (the variable holds a const object)" : ""), a->target->line, a->target->col, "", "const");
		if (held)
			d.helps.push_back("'" + cw + "' was bound or assigned from a const value: the object stays const (rebinding the name is fine); work on a copy `$x`");
		else
			d.helps.push_back("drop `const` from the declaration, or keep the value as it is");
	}
	if (a->op == TokenType::ASSIGN || a->op == TokenType::COLON_EQ) {
		TypeP vt = expr(a->value, target);
		if (a->target && a->target->type == ExprType::INDEX && isStackArray(target) && isStackArray(static_cast<IndexExpr *>(a->target)->base->sty)) matrixCopy(a->value, target); // D191: a row stored into a matrix is a copy
		if (target->k != TK::Invalid && a->value && a->target && !quiet) { // generics 4: an int stored into a `T` field / element that is float in this instance
			bool viaT = false;
			for (Expr *x = a->target; x && !viaT;) {
				if (x->type == ExprType::GET) {
					auto *g = static_cast<GetExpr *>(x);
					TypeP ot = g->object->sty;
					if (ot && ot->k == TK::Class)
						if (const FieldInfo *f = findField(ot->name, g->name)) viaT = f->viaTvar;
					x = g->object;
				} else if (x->type == ExprType::INDEX) x = static_cast<IndexExpr *>(x)->base;
				else break;
			}
			if (viaT && widenErased(a->value, target)) vt = a->value->sty ? a->value->sty : vt;
		}
		if (a->target && a->target->type == ExprType::VAR && target->k != TK::Invalid) {
			checkAgainst(a->value, target, "assign to '" + static_cast<VarExpr *>(a->target)->name + "'");
			killNarrow(static_cast<VarExpr *>(a->target)->name);
			// assigning None / a value narrows a `T | None` variable
		} else if (target->k != TK::Invalid && a->target->type == ExprType::INDEX && static_cast<IndexExpr *>(a->target)->index && static_cast<IndexExpr *>(a->target)->index->type == ExprType::SLICE && target->k == TK::List && vt->k != TK::Invalid &&
				   vt->k == TK::Tuple && strictIterElem(vt) && strictAssignable(strictIterElem(vt), target->args[0])) {
			// `l[-2:] = (5,)`: a slice takes any collection of fitting elements
		} else if (target->k != TK::Invalid) {
			std::string nm = a->target->type == ExprType::GET ? "field '" + static_cast<GetExpr *>(a->target)->name + "'" : "the element";
			checkAgainst(a->value, target, "assign to " + nm);
		}
		if (a->target && a->target->type == ExprType::VAR && target->k == TK::Class)
			if (VarInfo *vi = lookup(static_cast<VarExpr *>(a->target)->name))
				if (!vi->isConst && vi->kind != VarInfo::Class && vi->kind != VarInfo::Function) { // D184: the variable now holds a const object, or (same block as its declaration) a plain one
					const bool src = constSource(a->value);
					vi->holdsConst = src; // D190: the mark follows the path (branches fork and join it, loops run the body again)
					if (src && constEver) constEver->insert(vi);
				}
		if (a->target && a->target->type == ExprType::VAR && target->k != TK::Invalid)
			if (VarInfo *vi = lookup(static_cast<VarExpr *>(a->target)->name))
				if (vi->kind == VarInfo::Local || vi->kind == VarInfo::Param || vi->kind == VarInfo::Global)
					narrowStore(static_cast<VarExpr *>(a->target)->name, a->line, a->col, target, vt);
		return;
	}
	// compound assignment `x += v`: the operator applied to the target's type and the value's type, result stored back
	TypeP vt = expr(a->value, target->k == TK::Fixed ? target : nullptr); // `x += 1` with x: uint8: the literal takes the type
	TokenType binop;
	switch (a->op) {
	case TokenType::PLUS_EQ: binop = TokenType::PLUS; break;
	case TokenType::MINUS_EQ: binop = TokenType::MINUS; break;
	case TokenType::STAR_EQ: binop = TokenType::STAR; break;
	case TokenType::DIV_EQ: binop = TokenType::SLASH; break;
	case TokenType::MOD_EQ: binop = TokenType::MOD; break;
	case TokenType::POW_EQ: binop = TokenType::POW; break;
	case TokenType::FLOOR_DIV_EQ: binop = TokenType::FLOOR_DIV; break;
	case TokenType::AND_EQ: binop = TokenType::AND; break;
	case TokenType::OR_EQ: binop = TokenType::OR; break;
	case TokenType::XOR_EQ: binop = TokenType::XOR; break;
	case TokenType::BITWISE_AND_EQ: binop = TokenType::BITWISE_AND; break;
	case TokenType::BITWISE_OR_EQ: binop = TokenType::BITWISE_OR; break;
	case TokenType::BITWISE_XOR_EQ: binop = TokenType::BITWISE_XOR; break;
	case TokenType::BITWISE_SHL_EQ: binop = TokenType::BITWISE_SHL; break;
	case TokenType::BITWISE_SHR_EQ: binop = TokenType::BITWISE_SHR; break;
	default: return;
	}
	if (target->k == TK::Invalid || vt->k == TK::Invalid)
		return;
	if (TypeP lib = target->k == TK::Class && target->name.find('.') != std::string::npos ? strictLibType(target->name) : nullptr; lib && lib->k == TK::Class)
		if (Expr *again = copyPlace(a->target)) { // an object of a library has no in-place operators: `v += w` is `v = v + w` (in the VM as well)
			auto *b = new BinExpr(again, a->value, binop);
			b->line = a->line, b->col = a->col;
			a->value = b;
			a->op = TokenType::ASSIGN;
			checkAssign(a);
			return;
		}
	if (a->op == TokenType::PLUS_EQ && a->target && a->target->type == ExprType::VAR && target->k == TK::Class) { // D184: `acc += b` of an object runs __plus_eq__ on the object itself
		std::string constWord;
		std::set<std::string> visiting;
		if (isConstTarget(a->target, &constWord, true) && methodMutatesSelf(target->name, "__plus_eq__", visiting))
			err("const-write", "'+=' changes its receiver, which is const (ConstError at run time)" + std::string(lastConstHeld ? " (the variable holds a const object)" : ""), a->line, a->col, "", "const")
				.helps.push_back("'" + constWord + "' is const: use `" + constWord + " = " + constWord + " + ...` (a new object) or work on a copy `$x`");
	}
	assignLine = a->line, assignCol = a->col; // no operator node to take the place of a message from
	TypeP res = binaryTypes(binop, target, vt, nullptr, true);
	assignLine = assignCol = 0;
	if (res->k == TK::Invalid)
		return;
	if (!strictAssignable(res, target)) {
		Diagnostic &d = err("type-mismatch", "cannot assign the result of '" + std::string(a->op == TokenType::PLUS_EQ ? "+=" : "op=") + "': found " + res->str() + ", expected " + target->str(), a->line, a->col, "", res->str());
		if (res->k == TK::Float && target->k == TK::Int)
			d.helps.push_back("an int variable cannot take a float result; declare the variable `float`");
		else if (target->k == TK::Int && res->k == TK::Union)
			d.helps.push_back("the result may be an int or a float depending on run-time values; use a `float` variable");
	}
	if (a->target && a->target->type == ExprType::VAR)
		killNarrow(static_cast<VarExpr *>(a->target)->name);
}

void StrictTc::checkMultiAssign(MultiAssignStmt *m) {
	struct KillAfter {
		StrictTc *t;
		MultiAssignStmt *m;
		~KillAfter() {
			for (auto *x : m->targets)
				if (x && x->type == ExprType::GET)
					t->killField(static_cast<GetExpr *>(x)->name);
				else if (x && x->type != ExprType::VAR)
					t->killPaths();
		}
	} killAfter{this, m};
	std::vector<TypeP> tts;
	for (auto *t : m->targets) {
		assignTargetNode = t && t->type == ExprType::GET ? static_cast<GetExpr *>(t) : nullptr;
		tts.push_back(t ? expr(t) : tInvalid());
		assignTargetNode = nullptr;
		if (t && t->type == ExprType::VAR)
			if (VarInfo *vi = lookup(static_cast<VarExpr *>(t)->name))
				if ((vi->kind == VarInfo::Local || vi->kind == VarInfo::Param || vi->kind == VarInfo::Global) && vi->type)
					tts.back() = vi->type; // the declared type, not the narrowed one
	}
	for (size_t k = 0; k < m->targets.size(); k++) {
		std::string cw;
		if (m->targets[k] && isConstTarget(m->targets[k], &cw))
			err("const-write", "cannot assign to '" + cw + "': it is const (ConstError at run time)", m->targets[k]->line, m->targets[k]->col, "", "const");
	}
	if (m->unpack && !m->values.empty() && m->values[0]) {
		TypeP src = expr(m->values[0]);
		for (size_t k = 0; k < m->targets.size(); k++) {
			TypeP et = tInvalid();
			if (src->k == TK::Tuple && src->flex)
				et = src->args[0];
			else if (src->k == TK::Tuple) {
				if (src->args.size() != m->targets.size() && k == 0)
					err("bad-subscript", "cannot unpack " + src->str() + " into " + std::to_string(m->targets.size()) + " targets", m->line, m->col, "", "");
				et = k < src->args.size() ? src->args[k] : tInvalid();
			} else if (TypeP e = strictIterElem(src))
				et = e;
			if (et->k != TK::Invalid && tts[k]->k != TK::Invalid && !strictAssignable(et, tts[k]))
				mismatch("assign the unpacked value", et, tts[k], m->values[0]);
		}
	} else {
		for (size_t k = 0; k < m->values.size() && k < m->targets.size(); k++) {
			expr(m->values[k], tts[k]);
			if (tts[k]->k != TK::Invalid && m->values[k])
				checkAgainst(m->values[k], tts[k], "assign");
		}
		std::vector<bool> src; // as in checkAssign; `a, b = b, a` reads both values first
		for (size_t k = 0; k < m->values.size() && k < m->targets.size(); k++) src.push_back(constSource(m->values[k]));
		for (size_t k = 0; k < src.size(); k++) {
			VarInfo *vi = m->targets[k] && m->targets[k]->type == ExprType::VAR && tts[k]->k == TK::Class ? lookup(static_cast<VarExpr *>(m->targets[k])->name) : nullptr;
			if (!vi || vi->isConst || vi->kind == VarInfo::Class || vi->kind == VarInfo::Function) continue;
			vi->holdsConst = src[k];
			if (src[k] && constEver) constEver->insert(vi);
		}
	}
	for (auto *t : m->targets)
		if (t && t->type == ExprType::VAR)
			killNarrow(static_cast<VarExpr *>(t)->name);
}

void StrictTc::checkForEach(ForEachStmt *f) {
	killPaths();
	std::vector<TypeP> vars(f->loopVars.size(), tInvalid());
	if (f->collections.size() > 1) {
		// `for a, b in c1, c2`: one collection per variable
		for (size_t k = 0; k < f->collections.size(); k++) {
			TypeP ct = expr(f->collections[k]);
			TypeP e = ct->k == TK::Invalid ? tInvalid() : strictIterElem(ct);
			if (!e) {
				{ Diagnostic &d = err("bad-subscript", "cannot loop over a value of type " + ct->str(), f->collections[k]->line, f->collections[k]->col, "", ct->str()); if (ct->k == TK::Json) d.helps.push_back("narrow it first: `if v is dict as d:`, `is list as l`, `is int as n`, ... (docs/json-type.md)"); }
				e = tInvalid();
			}
			if (k < vars.size())
				vars[k] = e;
		}
	} else if (f->collections.size() == 1) {
		Expr *col = f->collections[0];
		TypeP ct = expr(col);
		if (ct->k == TK::Class && ct->name != "file" && ct->name != "channel") {
			// __traverse__: the elements come from the collection it returns
			auto *ms = findMethods(ct->name, "__traverse__");
			if (ms && !ms->empty() && (*ms)[0]->ret) {
				TypeP rt = (*ms)[0]->ret;
				TypeP e = strictIterElem(rt);
				if (e)
					ct = rt;
			} else if (!findMethods(ct->name, "__advance__") || true) {
				if (!ms)
					err("bad-subscript", "class '" + ct->name + "' cannot be looped over: it has no __traverse__", col->line, col->col, "", ct->str());
			}
		}
		if (f->loopVars.size() == 1) {
			TypeP e = ct->k == TK::Invalid ? tInvalid() : strictIterElem(ct);
			if (!e) {
				if (ct->k == TK::Class) {
					auto *ms = findMethods(ct->name, "__traverse__");
					if (ms && !ms->empty() && (*ms)[0]->ret) {
						TypeP rt = (*ms)[0]->ret;
						e = strictIterElem(rt);
						if (!e && rt->k == TK::Class)
							e = tInvalid(); // an iterator object: its __advance__ decides; typed from its result
					}
				}
				if (!e) {
					err("bad-subscript", "cannot loop over a value of type " + ct->str(), col->line, col->col, "", ct->str());
					e = tInvalid();
				}
			}
			vars[0] = e;
		} else {
			// `for k, v in d`: key and value; `for a, b in pairs`: the parts of each tuple
			if (isOrdered(ct) && vars.size() == 2) { // D191: `for k, v in m` loops over `m.items()` (a snapshot, in key order; the VM and the native backend both see the call)
				auto *mc = new MethodCallExpr(f->collections[0], "items", {});
				mc->line = col->line;
				mc->col = col->col;
				f->collections[0] = mc;
				ct = expr(mc);
			} else if (isOrdered(ct)) {
				err("native-operation", "an ordered_map loops over its keys (`for k in m`) or its pairs (`for k, v in m`), not " + std::to_string(vars.size()) + " variables", col->line, col->col, "", ct->str());
			}
			if (isOrdered(ct)) {
				// (reported above)
			} else if (ct->k == TK::Dict) {
				if (vars.size() == 2) {
					vars[0] = ct->args[0];
					vars[1] = ct->args[1];
				} else
					err("bad-subscript", "a dict gives two loop variables, the key and the value, not " + std::to_string(vars.size()), col->line, col->col, "", ct->str());
			} else if (ct->k != TK::Invalid) {
				TypeP e = strictIterElem(ct);
				if (e && e->k == TK::Tuple && !e->flex && e->args.size() == vars.size())
					for (size_t k = 0; k < vars.size(); k++)
						vars[k] = e->args[k];
				else if (e && e->k != TK::Invalid && e->k != TK::Tuple && e->k != TK::List) {
					err("bad-subscript", "cannot unpack the elements of type " + e->str() + " into " + std::to_string(vars.size()) + " variables", col->line, col->col, "", e->str());
				} else if (e && e->k == TK::List)
					for (size_t k = 0; k < vars.size(); k++)
						vars[k] = e->args[0];
				else if (e && e->k == TK::Tuple)
					err("bad-subscript", "cannot unpack " + e->str() + " into " + std::to_string(vars.size()) + " variables", col->line, col->col, "", e->str());
				else if (!e)
					err("bad-subscript", "cannot loop over a value of type " + ct->str(), col->line, col->col, "", ct->str());
			}
		}
	}
	f->varStys = vars;
	bool constColl = false; // 27 Dec 2026: objects taken out of a const container stay const (the loop variable holds a const object)
	for (Expr *c : f->collections)
		constColl = constColl || constSrcAny(c);
	push();
	for (size_t k = 0; k < f->loopVars.size(); k++) {
		VarInfo vi;
		vi.type = vars[k];
		vi.isConst = k < f->isConst.size() && f->isConst[k];
		const bool own = f->collections.size() > 1 && k < f->collections.size(); // `for a, b in xs, ys`: each variable has its own collection
		vi.holdsConst = (own ? constSrcAny(f->collections[k]) : constColl) && !vi.isConst && vars[k]->k == TK::Class;
		declare(f->loopVars[k], vi);
		if (dumping && !quiet)
			dumpLocals[curFn].push_back({f->line, "for " + f->loopVars[k] + ": " + vars[k]->str()});
	}
	std::set<std::string> assigned;
	assignedIn(f->body, assigned);
	for (auto &n : assigned)
		killNarrow(n);
	fn.loopDepth++;
	loopConst([&] { block(f->body, false); });
	fn.loopDepth--;
	pop();
}

void StrictTc::checkTry(TryStmt *t) {
	ConstFlow cf;
	cfBegin(cf);
	std::set<VarInfo *> ever, *outerEver = constEver;
	constEver = &ever;
	block(t->tryBlock);
	constEver = outerEver;
	if (outerEver) outerEver->insert(ever.begin(), ever.end());
	cfEndBranch(cf, false);
	auto atCatch = cf.base; // a catch starts wherever in the try block the error came from
	for (VarInfo *v : ever) atCatch[v] = true;
	for (auto &c : t->catches) {
		setConstMarks(atCatch);
		push();
		TypeP bt = tClass("Error");
		std::vector<TypeP> alts;
		for (auto &tn : c.types) {
			if (!ownClass(tn)) {
				err("unknown-name", "'" + tn + "' is not an error class", c.line, c.col, tn, "unknown class");
				alts.push_back(tInvalid());
			} else
				alts.push_back(tClass(tn));
		}
		if (alts.size() == 1)
			bt = alts[0];
		else if (alts.size() > 1) {
			// the nearest common ancestor
			std::vector<std::string> first = mro(c.types[0]);
			for (auto &cand : first) {
				bool all = true;
				for (auto &tn : c.types)
					all = all && descends(tn, cand);
				if (all) {
					bt = tClass(cand);
					break;
				}
			}
		}
		c.sty = bt;
		if (!c.binding.empty()) {
			VarInfo vi;
			vi.type = bt;
			declare(c.binding, vi);
			if (dumping && !quiet)
				dumpLocals[curFn].push_back({c.line, "catch " + c.binding + ": " + bt->str()});
		}
		block(c.body, false);
		cfEndBranch(cf, leavesFunction(c.body));
		pop();
	}
	setConstMarks(cf.joined);
	block(t->elseBlock);
	for (auto &kv : constMarks()) cf.joined[kv.first] = true;
	cfEnd(cf, true);
	block(t->finallyBlock);
}

void StrictTc::checkSwitch(SwitchStmt *s) {
	{ // a body that does not end in `break`, `return` or `throw` runs the whole switch again: like a loop, what it assigns loses its narrowing
		std::set<std::string> assigned;
		auto again = [&](const std::vector<Stmt *> &b) {
			bool repeats = b.empty() || (b.back()->type != StmtType::BREAK && !leavesFunction(b));
			if (!repeats)
				eachStmtPublic(b, [&](Stmt *x) { repeats |= x->type == StmtType::CONTINUE; });
			if (repeats)
				assignedIn(b, assigned);
		};
		for (auto &c : s->cases)
			again(c.body);
		again(s->defaultBody);
		if (!assigned.empty())
			killPaths();
		for (auto &n : assigned)
			killNarrow(n);
	}
	TypeP tt = expr(s->target);
	ConstFlow cf;
	cfBegin(cf);
	for (auto &c : s->cases) {
		TypeP ct = expr(c.value, tt);
		if (tt->k != TK::Invalid && ct->k != TK::Invalid && ct != tt && !(tt->isNum() && ct->isNum()) && !(ct->k == TK::Range && tt->isNum()) && !strictAssignable(ct, tt) && !strictAssignable(tt, ct))
			err("type-mismatch", "this case is a " + ct->str() + " but the switch value is a " + tt->str(), c.value->line, c.value->col, "", ct->str())
				.helps.push_back("a case that can never match: the VM compares by value and type");
		cfBranch(cf);
		block(c.body);
		cfEndBranch(cf, leavesFunction(c.body));
	}
	cfBranch(cf);
	block(s->defaultBody);
	cfEndBranch(cf, leavesFunction(s->defaultBody));
	cfEnd(cf, !s->defaultBody.empty());
}

void StrictTc::doReturn(ReturnStmt *r) {
	if (!r->value) {
		if (fn.ret && fn.ret->k != TK::None && fn.ret->k != TK::Invalid && !fn.isCtor)
			err("missing-return-value", "'" + fn.name + "' must return a " + fn.ret->str() + " here", r->line, r->col, "return", "no value")
				.helps.push_back("write `return value`, or declare the function `-> None`");
		return;
	}
	TypeP vt = expr(r->value, fn.ret);
	if (fn.retCollect)
		fn.retCollect->push_back(vt);
	if (fn.isCtor)
		return; // a constructor's `return` value is ignored by the VM; keep it quiet
	if (!fn.ret)
		return;
	if (fn.ret->k == TK::None) {
		if (vt->k != TK::Invalid && vt->k != TK::None)
			err("missing-return-value", "'" + fn.name + "' is declared `-> None` but returns a " + vt->str(), r->value->line, r->value->col, "", vt->str())
				.helps.push_back("the VM raises TypeError when a `-> None` function returns a value; change the declared type or drop the value");
		return;
	}
	checkAgainst(r->value, fn.ret, "return from '" + fn.name + "'");
}

void StrictTc::stmt(Stmt *s) {
	if (!s)
		return;
	switch (s->type) {
	case StmtType::LET: checkLet(static_cast<LetStmt *>(s)); break;
	case StmtType::MULTI_LET: checkMultiLet(static_cast<MultiLetStmt *>(s)); break;
	case StmtType::ASSIGN: checkAssign(static_cast<AssignStmt *>(s)); break;
	case StmtType::MULTI_ASSIGN: checkMultiAssign(static_cast<MultiAssignStmt *>(s)); break;
	case StmtType::IMPORT: checkImport(static_cast<ImportStmt *>(s)); break;
	case StmtType::FUNC: {
		// a nested function sees only globals (no closures); it is checked as a function of its own
		auto *f = static_cast<FuncStmt *>(s);
		if (fn.name.empty())
			break; // top-level functions are checked by program()
		FnCtx saved = fn;
		auto caps = captureVars(f->captures, f->params, f->body, f->line, f->col); // looked up before the scopes are set aside
		auto savedScopes = std::move(scopes);
		auto savedNarrows = std::move(narrows);
		scopes.assign(1, savedScopes[0]);
		narrows.assign(1, Narrow());
		pendingCaptures = std::move(caps);
		auto globalBefore = savedScopes[0].find(f->name); // a nested name is visible only in its own function (the VM raises NameError elsewhere)
		std::optional<VarInfo> prevGlobal;
		if (globalBefore != savedScopes[0].end()) prevGlobal = globalBefore->second;
		auto fi = makeInfo(*this, f, "", AccessLevel::PUBLIC);
		scopes[0][f->name] = VarInfo{VarInfo::Function, fi->type, true, "", {fi}};
		checkFunc(f, nullptr);
		savedScopes[0] = std::move(scopes[0]);
		if (prevGlobal) savedScopes[0][f->name] = *prevGlobal;
		else savedScopes[0].erase(f->name);
		scopes = std::move(savedScopes);
		narrows = std::move(savedNarrows);
		fn = std::move(saved);
		VarInfo vi;
		vi.kind = VarInfo::Function;
		vi.type = fi->type;
		vi.funcs = {fi};
		vi.isConst = true;
		declare(f->name, vi);
		break;
	}
	case StmtType::CLASS:
		break; // top-level only; handled by program()
	case StmtType::IF: {
		auto *i = static_cast<IfStmt *>(s);
		std::map<std::string, TypeP> beforeNarrow; // names a branch assigns that are narrowed now
		std::map<std::string, std::pair<int, int>> beforeStore; // ... and, for those narrowed by a store, where
		{
			std::set<std::string> w;
			assignedIn(i->body, w);
			assignedIn(i->elseBody, w);
			for (auto &e : i->elifs)
				assignedIn(e.second, w);
			for (auto &n : w)
				if (VarInfo *vi = lookup(n))
					if (vi->type && (vi->kind == VarInfo::Local || vi->kind == VarInfo::Param))
						for (size_t k = narrows.size(); k-- > 0;) {
							auto f = narrows[k].v.find(n);
							if (f == narrows[k].v.end())
								continue;
							beforeNarrow[n] = f->second;
							if (narrows[k].store.count(n))
								beforeStore[n] = narrows[k].store[n];
							break;
						}
		}
		checkCondition(i->condition);
		if (genInst) pruneDeadBranches(i);
		std::map<std::string, TypeP> pos, neg;
		narrowFor(i->condition, pos, neg);
		std::vector<Narrow> pathsBefore = narrows; // the field narrowings that hold when the condition is false (the body ran only on the true side)
		ConstFlow cf;
		cfBegin(cf);
		narrowedBlock(i->body, i->condition, pos);
		cfEndBranch(cf, leavesFunction(i->body));
		std::map<std::string, TypeP> chainNeg = neg;
		bool allTerminate = terminates(i->body);
		std::vector<size_t> deadElif; // generics 3: an `elif x is Circle` that cannot be taken in this instance
		size_t finalElif = i->elifs.size(); // ... or one that always is: it becomes the `else`
		for (size_t ei = 0; ei < i->elifs.size() && finalElif == i->elifs.size(); ei++) {
			auto &e = i->elifs[ei];
			push();
			applyNarrow(chainNeg);
			checkCondition(e.first);
			int dec = genInst ? decideTest(e.first) : -1;
			if (dec == 0) {
				deadElif.push_back(ei);
				pop();
				continue;
			}
			if (dec == 1) finalElif = ei;
			std::map<std::string, TypeP> p2, n2;
			narrowFor(e.first, p2, n2);
			cfBranch(cf);
			narrowedBlock(e.second, e.first, p2);
			cfEndBranch(cf, leavesFunction(e.second));
			for (auto &kv : n2)
				chainNeg[kv.first] = kv.second;
			pop();
			allTerminate = allTerminate && terminates(e.second);
		}
		bool elseChecked = false;
		if (finalElif < i->elifs.size()) {
			i->elseBody = i->elifs[finalElif].second;
			i->elifs.erase(i->elifs.begin() + finalElif, i->elifs.end());
			elseChecked = true;
		}
		for (size_t k = deadElif.size(); k-- > 0;) i->elifs.erase(i->elifs.begin() + deadElif[k]);
		if (!i->elseBody.empty() && !elseChecked) {
			push();
			applyNarrow(chainNeg);
			cfBranch(cf);
			block(i->elseBody, false);
			cfEndBranch(cf, leavesFunction(i->elseBody));
			pop();
			allTerminate = allTerminate && terminates(i->elseBody);
		}
		cfEnd(cf, !i->elseBody.empty());
		// `if x is None: return` : the rest of the block sees x as not None
		if (i->elseBody.empty() && i->elifs.empty() && terminates(i->body)) {
			// the body never falls through: what it changed (a store to a field, a call) did not happen on the path that continues
			if (pathsBefore.size() == narrows.size())
				for (size_t k = 0; k < narrows.size(); k++) {
					for (auto it = narrows[k].v.begin(); it != narrows[k].v.end();)
						it = it->first.find('.') != std::string::npos ? narrows[k].v.erase(it) : std::next(it);
					for (auto &kv : pathsBefore[k].v)
						if (kv.first.find('.') != std::string::npos)
							narrows[k].v[kv.first] = kv.second;
				}
			applyNarrow(neg);
		}
		else if (i->elseBody.empty() && i->elifs.empty()) { // `if x === None: { x = value }`: both ways out hold a value
			std::map<std::string, TypeP> joined;
			StrictTest st;
			if (strictTestParse(i->condition, st) && !st.neg && st.src && st.src->type == ExprType::VAR && st.pick(tNone()) && !st.pick(tInt())) {
				const std::string &n = static_cast<VarExpr *>(st.src)->name;
				VarInfo *vi = lookup(n);
				if (vi && vi->type && vi->type->k == TK::Union && vi->type->hasNone() && endsWithValue(i->body, n))
					joined[n] = tWithoutNone(vi->type);
			}
			applyNarrow(joined);
		}
		// a narrowing from before the `if` survives branches that only store values of that type
		for (auto &kv : beforeNarrow) {
			bool within = assignsWithin(i->body, kv.first, kv.second) && assignsWithin(i->elseBody, kv.first, kv.second);
			for (auto &e : i->elifs)
				within = within && assignsWithin(e.second, kv.first, kv.second);
			if (within && beforeStore.count(kv.first)) {
				setNarrow(kv.first, kv.second);
				narrows.back().store[kv.first] = beforeStore[kv.first];
			} else if (within)
				applyNarrow({{kv.first, kv.second}});
		}
		(void)allTerminate;
		break;
	}
	case StmtType::WHILE: {
		auto *w = static_cast<WhileStmt *>(s);
		killPaths();
		std::set<std::string> assigned;
		assignedIn(w->body, assigned);
		for (auto &n : assigned)
			killNarrow(n);
		checkCondition(w->condition);
		std::map<std::string, TypeP> pos, neg;
		narrowFor(w->condition, pos, neg);
		fn.loopDepth++;
		loopConst([&] { narrowedBlock(w->body, w->condition, pos); });
		fn.loopDepth--;
		break;
	}
	case StmtType::DO_WHILE: {
		auto *w = static_cast<DoWhileStmt *>(s);
		killPaths();
		std::set<std::string> assigned;
		assignedIn(w->body, assigned);
		for (auto &n : assigned)
			killNarrow(n);
		fn.loopDepth++;
		loopConst([&] { block(w->body); });
		fn.loopDepth--;
		checkCondition(w->condition);
		break;
	}
	case StmtType::FOR: {
		auto *f = static_cast<ForStmt *>(s);
		killPaths();
		push();
		for (Stmt *i : f->inits)
			stmt(i);
		std::set<std::string> assigned;
		assignedIn(f->body, assigned);
		assignedIn(f->steps, assigned);
		for (auto &n : assigned)
			killNarrow(n);
		checkCondition(f->condition);
		fn.loopDepth++;
		loopConst([&] {
			block(f->body);
			for (Stmt *st : f->steps)
				stmt(st);
		});
		fn.loopDepth--;
		pop();
		break;
	}
	case StmtType::FOR_EACH: checkForEach(static_cast<ForEachStmt *>(s)); break;
	case StmtType::SWITCH: checkSwitch(static_cast<SwitchStmt *>(s)); break;
	case StmtType::EXPR: expr(static_cast<ExprStmt *>(s)->expr); break;
	case StmtType::ASSERT: {
		auto *a = static_cast<AssertStmt *>(s);
		checkCondition(a->condition);
		if (a->message)
			expr(a->message);
		break;
	}
	case StmtType::TRY: checkTry(static_cast<TryStmt *>(s)); break;
	case StmtType::THROW: {
		auto *t = static_cast<ThrowStmt *>(s);
		if (!t->errorType.empty()) {
			if (!ownClass(t->errorType) || !descends(t->errorType, "Error"))
				err("bad-throw", "'" + t->errorType + "' is not an error class", t->line, t->col, t->errorType, "not an Error")
					.helps.push_back("only Error and its subclasses can be thrown");
			if (t->message) {
				TypeP mt = expr(t->message);
				(void)mt;
			}
		} else if (t->message) {
			TypeP mt = expr(t->message);
			if (mt->k != TK::Invalid && !(mt->k == TK::Class && descends(mt->name, "Error")))
				err("bad-throw", "cannot throw a value of type " + mt->str() + ": only errors can be thrown", t->message->line, t->message->col, "", mt->str())
					.helps.push_back("throw an instance of Error or of a class that inherits it: `throw ValueError, \"message\"`");
		}
		break;
	}
	case StmtType::RETURN: doReturn(static_cast<ReturnStmt *>(s)); break;
	case StmtType::SKIP: {
		auto *k = static_cast<SkipStmt *>(s);
		if (k->count)
			expr(k->count);
		break;
	}
	case StmtType::DELETE: {
		killPaths();
		auto *d = static_cast<DeleteStmt *>(s);
		if (d->target)
			expr(d->target);
		std::string cw;
		if (d->target && d->target->type != ExprType::VAR && isConstTarget(d->target, &cw))
			err("const-write", "cannot delete from '" + cw + "': it is const (ConstError at run time)", s->line, s->col, "", "const");
		if (d->target && d->target->type == ExprType::VAR)
			killNarrow(static_cast<VarExpr *>(d->target)->name);
		break;
	}
	default:
		break;
	}
}

// ------------------------------------------------------------------ functions
std::vector<std::pair<std::string, VarInfo>> StrictTc::captureVars(const std::vector<CaptureSpec> &caps, const std::vector<ParamSpec> &params, std::vector<Stmt *> &body, int line, int col) {
	std::vector<std::pair<std::string, VarInfo>> out;
	std::set<std::string> seen;
	for (auto &p : params)
		seen.insert(p.name);
	auto add = [&](const std::string &n, CopyMode mode, bool must, int l, int c, bool ro = false) {
		if (seen.count(n)) {
			if (must)
				err("capture-name", "'" + n + "' is both a parameter and a capture", l, c, n, "");
			return;
		}
		VarInfo *vi = lookup(n);
		bool value = vi && (vi->kind == VarInfo::Local || vi->kind == VarInfo::Param || vi->kind == VarInfo::Global);
		if (!value) {
			if (must)
				err("capture-unknown", "cannot capture '" + n + "': no variable of that name is visible here", l, c, n, "no such variable");
			return;
		}
		seen.insert(n);
		VarInfo cv;
		cv.kind = VarInfo::Local;
		std::set<std::string> written;
		if (vi->hasInt) assignedIn(body, written);
		cv.hasInt = vi->hasInt && !written.count(n);
		cv.intVal = vi->intVal;
		// a reference sees the variable, not today's value: the narrowed type holds only while nothing can assign the variable again
		const bool fixed = vi->isConst || (ro && vi->kind != VarInfo::Global && !vi->isRefParam && !fn.assigned.count(n));
		cv.type = mode == CopyMode::REF && !fixed ? vi->type : varType(n, vi);
		cv.isConst = ro || (mode == CopyMode::REF && vi->isConst); // a reference to a const stays const, `@const a` is read-only; a copy is a new, writable variable
		cv.nameOnly = ro && ((!vi->isConst && !vi->holdsConst) || vi->nameOnly);
		std::function<bool(TypeP)> holdsObj = [&](TypeP t) { return t && (t->k == TK::Class || std::any_of(t->args.begin(), t->args.end(), holdsObj)); };
		if (mode == CopyMode::SHALLOW && !cv.isConst && ((vi->isConst && !vi->nameOnly) || vi->holdsConst) && !body.empty() && holdsObj(cv.type)) { // the variable is new, the object is the same one: it stays const
			auto &cc = gConstCaps[body[0]];
			if (std::none_of(cc.begin(), cc.end(), [&](const ConstCap &x) { return x.name == n; })) cc.push_back({n, cv.type, !vi->isConst});
		}
		out.push_back({n, cv});
	};
	for (auto &c : caps)
		if (!c.wildcard)
			add(c.name, c.mode, true, c.line ? c.line : line, c.col ? c.col : col, c.isConst);
	for (auto &c : caps)
		if (c.wildcard) {
			std::set<std::string> names;
			sw::visitStmts(body, [](Stmt *) {}, [&](Expr *x) {
				if (x->type == ExprType::VAR)
					names.insert(static_cast<VarExpr *>(x)->name);
			});
			for (auto &n : names)
				add(n, c.mode, false, line, col);
		}
	return out;
}

static std::set<std::string> gExternStructs; // names declared by `extern struct` in the program being checked
static bool externStructKnown(const std::string &n) { return gExternStructs.count(n) > 0; }

void StrictTc::checkFunc(FuncStmt *f, ClassData *cls) {
	if (!f->typeParams.empty() && !cls)
		err("generic-unsupported", "the nested function '" + f->name + "' has type parameters of its own: generics are allowed on a top-level function, a class and a method", f->nameLine ? f->nameLine : f->line, f->nameLine ? f->nameCol : f->col, f->name, "type parameters here")
			.helps.push_back("move the function to the top level, or put the type parameter on the enclosing generic");
	fn = FnCtx();
	assignedIn(f->body, fn.assigned);
	fn.name = f->name;
	fn.cls = cls;
	fn.isCtor = cls && f->name == "__construct__";
	fn.ret = f->retSty ? f->retSty : tInvalid();
	std::string saveFn = curFn;
	curFn = (cls ? cls->name + "." : "") + f->name;
	push();
	std::string header = "function " + curFn + "(";
	for (size_t i = 0; i < f->params.size(); i++) {
		auto &p = f->params[i];
		VarInfo vi;
		vi.kind = VarInfo::Param;
		TypeP pt = p.sty ? p.sty : tInvalid();
		vi.type = p.isVariadic ? tVarTuple(pt) : p.isKwargs ? tDict(tStr(), pt) : pt;
		vi.isConst = p.isConst;
		vi.isRefParam = p.mode == CopyMode::REF;
		declare(p.name, vi);
		header += (i ? ", " : "") + p.name + ": " + vi.type->str();
	}
	header += ") -> " + fn.ret->str();
	if (dumping && !quiet) {
		if (!dumpHeaders.count(curFn))
			dumpOrder.push_back(curFn);
		dumpHeaders[curFn] = header;
	}
	for (auto &cv : pendingCaptures)
		declare(cv.first, cv.second);
	pendingCaptures.clear();
	if (cls) {
		VarInfo self;
		self.type = tClass(cls->name);
		declare("self", self);
		VarInfo ob;
		ob.type = tClassObj(cls->name);
		declare("obj", ob);
	}
	for (auto &p : f->params)
		if (p.defaultValue) {
			TypeP dt = expr(p.defaultValue, p.sty);
			if (p.sty && p.sty->k != TK::Invalid)
				checkAgainst(p.defaultValue, p.sty, "use as the default of '" + p.name + "'");
			(void)dt;
		}
	if (!f->ffiKey.empty()) { // a function an `extern` block declared: the body is the generated call; the declaration is what gets checked
		ffi::Sig sig;
		ffi::parseKey(f->ffiKey, sig);
		int fl = f->nameLine ? f->nameLine : f->line, fc = f->nameLine ? f->nameCol : f->col;
#if defined(__EMSCRIPTEN__) || defined(YLANG_WASM)
		err("ffi-unavailable-platform", "`extern` is not available on a WASM target: there is no dynamic library loader", fl, fc, f->name, "declared here")
			.helps.push_back("import the function from JavaScript or WASI instead, or run the program with ymm on a desktop platform");
#endif
		for (auto &pr : sig.problems) {
			auto &d = err(pr.code.c_str(), "extern " + f->name + "(): " + pr.msg, fl, fc, f->name, "declared here");
			if (!pr.help.empty()) d.helps.push_back(pr.help);
		}
		for (auto &p : sig.params)
			if (p.second.k == ffi::K::Struct && !externStructKnown(p.second.name))
				err("ffi-type", "extern " + f->name + "(): '" + p.second.name + "' is not a type C can take: declare it with `extern struct " + p.second.name + ": { ... }`", fl, fc, f->name, "declared here");
		if (sig.ret.k == ffi::K::Struct && !externStructKnown(sig.ret.name))
			err("ffi-type", "extern " + f->name + "(): '" + sig.ret.name + "' is not a type C can return: declare it with `extern struct " + sig.ret.name + ": { ... }`", fl, fc, f->name, "declared here");
		pop();
		curFn = saveFn;
		return;
	}
	auto savedPending = std::move(pendingNarrow);
	auto savedAs = std::move(asRefAll);
	pendingNarrow.clear();
	asRefAll.clear();
	block(f->body, false);
	finishNarrowing(f);
	pendingNarrow = std::move(savedPending);
	asRefAll = std::move(savedAs);
	if (!fn.isCtor && fn.ret->k != TK::None && fn.ret->k != TK::Invalid && f->name != "__destruct__" && f->defaultRetArgs.empty() && !blockLeaves(f->body))
		err("missing-return-value", "'" + f->name + "' is declared `-> " + fn.ret->str() + "` but can reach its end without returning a value", f->nameLine ? f->nameLine : f->line, f->nameLine ? f->nameCol : f->col, f->name, "may fall off the end")
			.helps.push_back("add a `return` on every path, or declare the function `-> None`");
	pop();
	curFn = saveFn;
}

// ------------------------------------------------------------------ the program
static bool gHookDescends(const std::string &, const std::string &) { return false; }
static StrictTc *gCurrent = nullptr;

void StrictTc::collect(const std::vector<Stmt *> &prog) {
	gExternStructs.clear();
	{
		std::map<std::string, ffi::SInfo> infos;
		for (Stmt *s : prog)
			if (s && s->type == StmtType::CLASS && !static_cast<ClassStmt *>(s)->ffiKey.empty()) {
				auto *c = static_cast<ClassStmt *>(s);
				gExternStructs.insert(c->name);
				ffi::SInfo si;
				ffi::parseStructKey(c->ffiKey, si);
				ffi::layoutStruct(si, [&](const std::string &n) -> const ffi::SInfo * { auto it = infos.find(n); return it == infos.end() ? nullptr : &it->second; });
				for (auto &pr : si.problems) {
					auto &d = err(pr.code.c_str(), pr.msg, c->line, c->col, c->name, "declared here");
					if (!pr.help.empty()) d.helps.push_back(pr.help);
				}
				infos[c->name] = si;
			}
	}
	// classes first (names), then function infos, then class bodies
	std::set<std::string> seenClasses; // `decl` is set later, in buildClass
	for (Stmt *s : prog)
		if (s && s->type == StmtType::CLASS) {
			auto *c = static_cast<ClassStmt *>(s);
			for (auto &be : builtinErrorTypes())
				if (c->name == be.name) { // the VM stops with NameError "Cannot redefine class" when it runs the definition
					err("duplicate-overload", "'" + c->name + "' is a built-in error class and cannot be defined again", c->line, c->col, c->name, "built-in name").helps.push_back("choose another name, for example `My" + c->name + "`");
					break;
				}
			if (!seenClasses.insert(c->name).second) {
				if (!c->genericOrigin.empty()) continue; // the same imported generic twice (`import "m.ymm"` and `import G from "m.ymm"` in one file): one definition
				err("duplicate-overload", "the class '" + c->name + "' is defined twice", c->line, c->col, c->name, "second definition");
				continue;
			}
			auto cd = std::make_shared<ClassData>();
			cd->name = c->name;
			classes[c->name] = cd;
		}
	for (Stmt *s : prog)
		if (s && s->type == StmtType::IMPORT)
			checkImport(static_cast<ImportStmt *>(s));
	for (Stmt *s : prog)
		if (s && s->type == StmtType::CLASS)
			buildClass(static_cast<ClassStmt *>(s), nullptr);
	for (Stmt *s : prog)
		if (s && s->type == StmtType::FUNC) {
			auto *f = static_cast<FuncStmt *>(s);
			auto fi = makeInfo(*this, f, "", AccessLevel::PUBLIC);
			fi->index = (int)funcs[f->name].size();
			funcs[f->name].push_back(fi);
		}
	// an override keeps the result type of the method it overrides (no covariance: `-> None` by `-> int` and `-> int` by `-> float` are errors)
	for (Stmt *s : prog) {
		if (!s || s->type != StmtType::CLASS)
			continue;
		auto it = classes.find(static_cast<ClassStmt *>(s)->name);
		if (it == classes.end() || it->second->decl != static_cast<ClassStmt *>(s))
			continue;
		std::vector<std::string> chain = mro(it->first);
		for (auto &fk : it->second->fields) // one object has one field of a name: the parent's code reads what the subclass stores
			for (size_t ci = 1; ci < chain.size() && fk.second.type; ci++) {
				ClassData *pc = findClass(chain[ci]);
				auto pf = pc ? pc->fields.find(fk.first) : std::map<std::string, FieldInfo>::iterator();
				if (!pc || pf == pc->fields.end() || !pf->second.type)
					continue;
				if (pf->second.type != fk.second.type && pf->second.type->k != TK::Invalid && fk.second.type->k != TK::Invalid)
					err("type-mismatch", "the field '" + fk.first + "' of '" + it->first + "' is " + fk.second.type->str() + ", in its parent '" + chain[ci] + "' it is " + pf->second.type->str(), fk.second.line ? fk.second.line : s->line, 1, fk.first, fk.second.type->str())
						.helps.push_back("both names are the same field of the object: use the parent's type, or another name");
				break;
			}
		for (auto &mk : it->second->methods) {
			if (mk.first == "__construct__" || mk.first == "__destruct__")
				continue;
			for (auto &m : mk.second) {
				if (!m->ret || m->ret->k == TK::Invalid || !m->decl)
					continue;
				for (size_t ci = 1; ci < chain.size(); ci++) {
					ClassData *pc = findClass(chain[ci]);
					if (!pc)
						continue;
					auto pm = pc->methods.find(mk.first);
					if (pm == pc->methods.end())
						continue;
					bool flagged = false;
					for (auto &q : pm->second) {
						if (!q->ret || q->ret->k == TK::Invalid || q->params.size() != m->params.size() || q->ret->str() == m->ret->str())
							continue;
						bool same = true;
						for (size_t k = 0; k < q->params.size(); k++)
							same = same && q->params[k].type == m->params[k].type;
						if (!same)
							continue;
						err("override-result", "'" + mk.first + "' of '" + it->first + "' returns " + m->ret->str() + ", but the method it overrides in '" + chain[ci] + "' returns " + q->ret->str(), m->decl->nameLine ? m->decl->nameLine : m->decl->line, m->decl->nameLine ? m->decl->nameCol : m->decl->col, mk.first, "result differs")
							.helps.push_back("an override keeps the result type of the method it overrides; declare the same `-> " + q->ret->str() + "` in both");
						flagged = true;
						break;
					}
					if (flagged)
						break;
				}
			}
		}
	}
	// overloads: two with the same parameter types are a duplicate
	for (auto &kv : funcs)
		for (size_t i = 0; i < kv.second.size(); i++)
			for (size_t j = i + 1; j < kv.second.size(); j++) {
				auto &a = *kv.second[i], &b = *kv.second[j];
				if (a.params.size() != b.params.size())
					continue;
				bool same = true;
				for (size_t k = 0; k < a.params.size(); k++)
					same = same && a.params[k].type == b.params[k].type;
				if (same)
					err("duplicate-overload", "'" + kv.first + "' is defined twice with the same parameter types", b.decl->nameLine ? b.decl->nameLine : b.decl->line, b.decl->nameLine ? b.decl->nameCol : b.decl->col, kv.first, "duplicate")
						.helps.push_back("the second definition can never be chosen");
			}
}

// the int / str the members of an enum are at run time: the kind of the first member in the enum or its nearest parent that has any
static TypeP enumUnderlying(const std::string &n) {
	if (!gCurrent)
		return nullptr;
	for (auto &c : gCurrent->mro(n))
		if (ClassData *x = gCurrent->findClass(c))
			if (!x->enumMembers.empty())
				return x->enumMembers[0].second;
	return nullptr;
}

void StrictTc::program(const std::vector<Stmt *> &prog) {
	StrictTc *prev = gCurrent;
	gCurrent = this;
	gStrictEnumUnder = enumUnderlying;
	gStrictDescends = [](const std::string &a, const std::string &b) { return gCurrent && gCurrent->descends(a, b); };
	gStrictClassIter = [](const std::string &n) -> TypeP {
		if (!gCurrent)
			return nullptr;
		auto *ms = gCurrent->findMethods(n, "__traverse__");
		if (!ms || ms->empty() || !(*ms)[0]->ret)
			return nullptr;
		TypeP rt = (*ms)[0]->ret;
		static thread_local int depth = 0; // `__traverse__` returning `self` (the object is its own iterator) must not recurse for ever
		if (rt->k != TK::Class || depth < 4) {
			depth++;
			TypeP e = strictIterElem(rt);
			depth--;
			if (e)
				return e;
		}
		if (rt->k == TK::Class) { // an iterator object: `__advance__(step)` gives each element
			auto *adv = gCurrent->findMethods(rt->name, "__advance__");
			if (adv && !adv->empty() && (*adv)[0]->ret && (*adv)[0]->ret->k != TK::None)
				return (*adv)[0]->ret;
		}
		return nullptr;
	};
	(void)gHookDescends;
	// the built-in error classes
	for (auto &e : builtinErrorTypes()) {
		auto cd = std::make_shared<ClassData>();
		cd->name = e.name;
		cd->isBuiltinError = true;
		if (*e.parent)
			cd->parents.push_back(e.parent);
		cd->resolved = true;
		FieldInfo m;
		m.name = "message";
		m.type = tStr();
		m.owner = "Error";
		cd->fields["message"] = m;
		if (std::string(e.name) == "AggregateError") { // `e.errors`: the errors of the failed tasks, in spawn order
			FieldInfo f;
			f.name = "errors";
			f.type = tList(tClass("Error"));
			f.owner = "AggregateError";
			cd->fields["errors"] = f;
		}
		if (std::string(e.name) == "Error") {
			for (const char *n : {"line", "col", "code"}) {
				FieldInfo f;
				f.name = n;
				f.type = tInt();
				f.owner = "Error";
				cd->fields[n] = f;
			}
		}
		classes[e.name] = cd;
	}
	scopes.clear();
	narrows.clear();
	constInts.clear();
	for (Stmt *st : prog) // `let const N = 4` at the top level: the names a stack_array / bitset size may use (docs/native-types.md)
		if (st && st->type == StmtType::LET) {
			auto *l = static_cast<LetStmt *>(st);
			long long v;
			if (l->isConst && l->value && foldInt(l->value, v))
				constInts[l->name] = v;
		}
	push();
	collect(prog);
	// global functions, classes and built-ins are looked up by name
	for (auto &kv : funcs) {
		VarInfo vi;
		vi.kind = VarInfo::Function;
		vi.funcs = kv.second;
		vi.type = kv.second[0]->type;
		scopes[0][kv.first] = vi;
	}
	for (auto &kv : classes) {
		VarInfo vi;
		vi.kind = VarInfo::Class;
		vi.cls = kv.first;
		vi.type = tClassObj(kv.first);
		vi.isConst = true;
		scopes[0][kv.first] = vi;
	}
	// imported strict-module names declared by collect() are in scopes[0] already (declare writes to the back scope)
	// global variables, in source order
	for (Stmt *s : prog)
		if (s && (s->type == StmtType::LET || s->type == StmtType::MULTI_LET)) {
			fn = FnCtx();
			curFn = "<globals>";
			stmt(s);
		}
	curFn = "";
	{ // the VM runs the top level in order: a function or class used (or inherited) before its `define` is a NameError
		std::map<std::string, size_t> defAt;
		std::set<std::string> earlierVars;
		for (size_t i = 0; i < prog.size(); i++) {
			Stmt *t = prog[i];
			if (t && t->type == StmtType::FUNC) defAt.emplace(static_cast<FuncStmt *>(t)->name, i);
			else if (t && t->type == StmtType::CLASS) defAt.emplace(static_cast<ClassStmt *>(t)->name, i);
		}
		auto later = [&](const std::string &n, size_t i) { auto it = defAt.find(n); return it != defAt.end() && it->second > i && !earlierVars.count(n); };
		for (size_t i = 0; i < prog.size(); i++) {
			Stmt *t = prog[i];
			if (!t) continue;
			if (t->type == StmtType::CLASS) {
				auto *c = static_cast<ClassStmt *>(t);
				for (auto &p : c->parents)
					if (later(p, i))
						err("unknown-name", "'" + p + "' is used before its definition: the class '" + c->name + "' inherits it, but it is defined later in the file", c->line, c->col, p, "defined below");
			} else if (t->type == StmtType::IMPORT) {
				for (auto &sy : static_cast<ImportStmt *>(t)->symbols) earlierVars.insert(sy);
			} else if (t->type != StmtType::FUNC) {
				sw::visitStmt(t, [&](Stmt *x) {
					if (x->type == StmtType::LET) earlierVars.insert(static_cast<LetStmt *>(x)->name);
				}, [&](Expr *x) {
					std::string n = x->type == ExprType::VAR ? static_cast<VarExpr *>(x)->name : x->type == ExprType::CALL ? static_cast<CallExpr *>(x)->name : "";
					if (!n.empty() && later(n, i))
						err("unknown-name", "'" + n + "' is used before its definition: the top level runs in order, so it is not defined here yet", x->line, x->col, n, "defined below");
				});
			}
		}
	}
	for (auto &kv : classes)
		if (kv.second->decl && !kv.second->module)
			scanCtorFields(kv.second.get());
	// bodies
	for (Stmt *s : prog) {
		if (!s)
			continue;
		if (s->type == StmtType::FUNC) {
			auto *f = static_cast<FuncStmt *>(s);
			inImported = !f->genericOrigin.empty() && gen::isImportedOrigin(f->genericOrigin);
			if (inImported) importedCur = f->genericOrigin;
			genInst = !f->genericOrigin.empty();
			const GenInst *gi = genInst ? gen::instOf(f->name) : nullptr;
			if (!(gi && gi->hasVar && gi->args[0]->name.compare(0, 3, "__U") == 0)) // a union parameter's copies: the body was checked as it is written, only the signature with the open type is needed
				checkFunc(f, nullptr);
			genInst = false;
			inImported = false;
		} else if (s->type == StmtType::CLASS) {
			auto *c = static_cast<ClassStmt *>(s);
			ClassData *cd = findClass(c->name);
			if (!cd || cd->decl != c)
				continue;
			inImported = !c->genericOrigin.empty() && gen::isImportedOrigin(c->genericOrigin);
			if (inImported) importedCur = c->genericOrigin;
			genInst = !c->genericOrigin.empty();
			for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody})
				for (Stmt *m : *body) {
					if (!m)
						continue;
					if (m->type == StmtType::FUNC) {
						genInst = !c->genericOrigin.empty() || !static_cast<FuncStmt *>(m)->genericOrigin.empty();
						checkFunc(static_cast<FuncStmt *>(m), cd);
					} else if (m->type == StmtType::LET || m->type == StmtType::MULTI_LET) {
						fn = FnCtx();
						fn.cls = cd;
						curFn = c->name + ".<fields>";
						push();
						stmt(m);
						pop();
						curFn = "";
					}
				}
			genInst = false;
			inImported = false;
		}
	}
	spanResizeCheck(prog);
	if (!importedMsg.empty()) {
		const GenericDecl *gd = gen::decl(importedWhat);
		err("generic-unsupported", "the generic '" + importedWhat + "' imported from \"" + (gd ? gd->importPath : std::string()) + "\" does not check in this file: " + importedMsg, gd ? gd->importLine : 1, gd ? gd->importCol : 1, importedWhat, "imported generic")
			.helps.push_back("an imported generic may use only built-in names, its type parameters and the generics of its own module: pass a helper function as an argument, or move the generic into this file");
	}
	if (!scopes.empty())
		for (auto &kv : scopes[0])
			if (kv.second.kind == VarInfo::Global)
				globalTypes[kv.first] = kv.second.type;
	scopes.clear();
	narrows.clear();
	gCurrent = prev;
	if (prev)
		gStrictDescends = [](const std::string &a, const std::string &b) { return gCurrent && gCurrent->descends(a, b); };
}

static void fixDiag(Diagnostic &d) {
	d.title = gen::fixText(d.title);
	d.label = gen::fixText(d.label);
	d.focus = gen::fixText(d.focus);
	for (auto &h : d.helps) h = gen::fixText(h);
	for (auto &n : d.notes) n = gen::fixText(n);
}
std::vector<Diagnostic> strictTypeCheck(const std::vector<Stmt *> &prog, const StrictOptions &opts) {
	gen::reset(prog);
	bool generic = gen::any();
	std::vector<Diagnostic> result;
	if (generic) { // a generic class cannot share its name; generic functions may overload (generics 3)
		std::map<std::string, int> seen;
		for (Stmt *s : prog) {
			std::string n = !s ? "" : s->type == StmtType::CLASS ? static_cast<ClassStmt *>(s)->name : s->type == StmtType::FUNC ? static_cast<FuncStmt *>(s)->name : "";
			if (n.empty() || !gen::decl(n)) continue;
			if (++seen[n] > 1 && (s->type == StmtType::CLASS || gen::decl(n)->isClass)) {
				Diagnostic d;
				d.kind = "generic-unsupported";
				d.title = "'" + n + "' is a generic class and is defined again: a generic class cannot be overloaded";
				d.line = s->line;
				d.col = s->col;
				d.label = "second definition";
				result.push_back(d);
			}
		}
	}
	if (generic) { // generics 3: overloads of which one is generic must be told apart by the VM too (arity or the kind of a parameter)
		auto refuse = [&](const FuncStmt *later, const FuncStmt *earlier, const std::string &what) {
			Diagnostic d;
			d.kind = "generic-unsupported";
			d.title = what + " '" + later->name + "' overlaps the definition on line " + std::to_string(earlier->line) + ": the VM erases type parameters, so overloads of a generic must differ in the number of parameters or in the kind of a parameter (list, dict, set, str, number, class)";
			d.line = later->nameLine ? later->nameLine : later->line;
			d.col = later->nameLine ? later->nameCol : later->col;
			d.label = "not told apart from line " + std::to_string(earlier->line);
			d.helps.push_back("give one of them another name, or a parameter whose kind differs; a call that fits both would be resolved differently by the checker and by the VM");
			result.push_back(d);
		};
		auto pairs = [&](const std::vector<FuncStmt *> &v, const std::string &what) {
			for (size_t j = 1; j < v.size(); j++)
				for (size_t i = 0; i < j; i++)
					if ((!v[i]->typeParams.empty() || !v[j]->typeParams.empty()) && gen::overloadsOverlap(v[i], v[j]) == 1) {
						refuse(v[j], v[i], what);
						break;
					}
		};
		std::map<std::string, std::vector<FuncStmt *>> byName;
		for (Stmt *s : prog)
			if (s && s->type == StmtType::FUNC) byName[static_cast<FuncStmt *>(s)->name].push_back(static_cast<FuncStmt *>(s));
		for (auto &kv : byName) pairs(kv.second, "the generic function");
		for (Stmt *s : prog)
			if (s && s->type == StmtType::CLASS) {
				auto *c = static_cast<ClassStmt *>(s);
				std::map<std::string, std::vector<FuncStmt *>> ms;
				for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody})
					for (Stmt *m : *body)
						if (m && m->type == StmtType::FUNC) ms[static_cast<FuncStmt *>(m)->name].push_back(static_cast<FuncStmt *>(m));
				for (auto &kv : ms) pairs(kv.second, "the generic method");
			}
	}
	for (int pass = 0;; pass++) {
		gModuleSources.clear();
		gModulesByFile.clear();
		gen::clearPendingSeen();
		StrictTc ck;
		ck.file = opts.file;
		ck.dumping = opts.dump;
		ck.knownBuiltins = opts.knownBuiltins;
		ck.moduleNames = opts.moduleNames;
		generic = gen::any(); // an import in the first pass can bring generics in
		ck.mono = opts.mono; // (also for a file without generics: a module it imports may make instances of its own)
		gInferredReturns = opts.inferredReturns;
		ck.dynamicFile = opts.inferredReturns != nullptr;
		ck.program(generic ? gen::augment(prog, false) : prog);
		gInferredReturns = nullptr;
		if (gen::any() && gen::pending()) { // instances were asked for that do not exist yet: make them and check again (this pass's messages may be wrong)
			if (pass > 60 || gen::count() > 400) {
				Diagnostic d;
				d.kind = "generic-unsupported";
				d.title = "too many instances of generic declarations: a generic function that calls itself with a larger type each time (`f[list[T]]` inside `f[T]`) never ends";
				d.line = d.col = 1;
				if (const GenericDecl *big = gen::biggest()) { d.line = big->decl->line; d.col = big->decl->col; d.label = "'" + big->name + "' keeps making new instances"; }
				result.push_back(d);
				break;
			}
			gen::materialize();
			continue;
		}
		if (opts.dumpOut)
			*opts.dumpOut = ck.renderDump();
		if (opts.cycleWarn && opts.warnings && ck.out.empty()) ck.cycleWarnings();
		for (auto &d : ck.out) result.push_back(d);
		if (opts.warnings)
			for (auto &d : ck.warns) opts.warnings->push_back(d);
		break;
	}
	if (opts.monoOut)
		*opts.monoOut = generic ? gen::augment(prog, true) : prog;
	if (generic)
		for (auto &d : result) fixDiag(d);
	std::stable_sort(result.begin(), result.end(), [](const Diagnostic &a, const Diagnostic &b) {
		return a.line != b.line ? a.line < b.line : a.col < b.col;
	});
	return result;
}

// D208: a native program has no cycle collector, so objects that point at each other through strong fields are freed only when the program ends. This finds the classes that can reach
// themselves through their own and inherited fields (inside list / set / dict / tuple / union / optional, any subclass of a field's class, `object` and function fields that can hold anything)
// and warns once per circle. A `weak` field and a field declared `acyclic` do not count.
void StrictTc::cycleWarnings() {
	struct Edge { std::string to, owner, field; int line; };
	std::vector<std::string> names;
	std::map<std::string, std::shared_ptr<ClassData>> user;
	for (auto &kv : classes)
		if (kv.second && kv.second->decl && !kv.second->isEnum && !kv.second->isBuiltinError) { user[kv.first] = kv.second; names.push_back(kv.first); }
	auto isSub = [&](const std::string &c, const std::string &base) { // c is base or inherits it
		std::function<bool(const std::string &)> up = [&](const std::string &x) {
			if (x == base) return true;
			auto it = user.find(x);
			if (it != user.end()) for (auto &p : it->second->parents) if (up(p)) return true;
			return false;
		};
		return up(c);
	};
	std::function<void(TypeP, std::set<std::string> &, bool &)> held = [&](TypeP t, std::set<std::string> &out, bool &any) {
		if (!t) return;
		switch (t->k) {
		case TK::Class: if (t->name == "object") any = true; else if (user.count(t->name)) out.insert(t->name); break;
		case TK::Any: case TK::Func: any = true; break; // (TK::Var, a type parameter of a generic declaration, is not looked through: only concrete types are)
		case TK::List: case TK::Set: case TK::Dict: case TK::Tuple: case TK::Union: case TK::Vector:
			for (TypeP a : t->args) held(a, out, any);
			break;
		default: break;
		}
	};
	std::map<std::string, std::vector<Edge>> edges;
	for (auto &n : names) { // the fields an instance of n has: its own and every ancestor's
		std::function<void(const std::string &)> collect = [&](const std::string &c) {
			auto it = user.find(c);
			if (it == user.end()) return;
			for (auto &fkv : it->second->fields) {
				const FieldInfo &f = fkv.second;
				if (f.isStatic || f.isWeak || f.acyclic) continue;
				std::set<std::string> hold;
				bool any = false;
				held(f.type, hold, any);
				for (auto &m : names) {
					bool hit = any;
					for (auto &h : hold) if (isSub(m, h)) hit = true;
					if (hit) edges[n].push_back({m, f.owner, f.name, f.line});
				}
			}
			for (auto &p : it->second->parents) collect(p);
		};
		collect(n);
	}
	// the classes each class can reach through one or more edges; a class that reaches itself is on a circle, and the circle is the set of classes that reach each other
	std::map<std::string, std::set<std::string>> reach;
	for (auto &n : names) {
		std::vector<std::string> work{n};
		while (!work.empty()) {
			std::string c = work.back();
			work.pop_back();
			for (auto &e : edges[c]) if (reach[n].insert(e.to).second) work.push_back(e.to);
		}
	}
	std::vector<std::string> order = names; // in the order of the file
	std::sort(order.begin(), order.end(), [&](const std::string &a, const std::string &b) { return user[a]->decl->line != user[b]->decl->line ? user[a]->decl->line < user[b]->decl->line : a < b; });
	std::set<std::string> reported;
	for (auto &start : order) {
		if (reported.count(start) || !reach[start].count(start)) continue;
		std::set<std::string> circle{start};
		for (auto &o : reach[start]) if (reach[o].count(start)) circle.insert(o);
		for (auto &m : circle) reported.insert(m);
		std::map<std::string, Edge> prev; // breadth first inside the circle: the shortest way round from start
		std::map<std::string, std::string> from;
		std::vector<std::string> q{start};
		bool found = false;
		for (size_t qi = 0; qi < q.size() && !found; qi++)
			for (auto &e : edges[q[qi]]) {
				if (!circle.count(e.to)) continue;
				if (e.to == start) { prev[start] = e; from[start] = q[qi]; found = true; break; }
				if (!from.count(e.to)) { from[e.to] = q[qi]; prev[e.to] = e; q.push_back(e.to); }
			}
		std::vector<Edge> path;
		for (std::string c = start;;) {
			path.push_back(prev[c]);
			c = from[c];
			if (c == start) break;
		}
		std::reverse(path.begin(), path.end());
		std::string chain;
		for (size_t i = 0; i < path.size(); i++) chain += (i ? " -> " : "") + path[i].owner + "." + path[i].field;
		chain += " -> " + path.back().to;
		// the field to make weak: one called parent / owner / prev ... among all the fields that stay inside the circle, else the one that closes the way round
		const Edge *best = nullptr;
		for (auto &m : circle)
			for (auto &e : edges[m]) {
				if (!circle.count(e.to)) continue;
				std::string lo = e.field;
				for (auto &ch : lo) ch = (char)tolower((unsigned char)ch);
				if (lo == "parent" || lo == "owner" || lo == "prev" || lo == "previous" || lo == "back" || lo == "up" || lo == "outer" || lo == "container" || lo == "host") { best = &e; break; }
			}
		if (!best) best = &path.back();
		std::string title = "objects of '" + start + "'";
		for (auto &m : circle) if (m != start) title += ", '" + m + "'";
		Diagnostic d;
		d.severity = Severity::Warning;
		d.kind = "reference-cycle";
		d.title = title + " can form a reference cycle (" + chain + "): a native program frees such a cycle only when it ends";
		d.line = user[start]->decl->line;
		d.col = user[start]->decl->col;
		d.label = "can reach itself";
		std::string weakH = "make the field that points back `weak`: `let weak self." + best->field + ": " + best->to + " | None = None` (field '" + best->owner + "." + best->field + "', line " + std::to_string(best->line) + ")";
		std::string acycH = "if no circle is ever built (a list node, a tree), say so on the field: `let acyclic self." + path[0].field + ": ...` (field '" + path[0].owner + "." + path[0].field + "')";
		if (path.size() == 1 && best == &path.back()) { d.helps.push_back(acycH); d.helps.push_back(weakH); } // a class that holds its own kind and no back-reference-looking field: usually a list or a tree
		else { d.helps.push_back(weakH); d.helps.push_back(acycH); }
		warns.push_back(d);
	}
}

std::string StrictTc::renderDump() {
	std::string r;
	for (auto &fname : dumpOrder) {
		r += dumpHeaders[fname] + "\n";
		auto &locals = dumpLocals[fname];
		for (auto &l : locals)
			r += "   " + std::to_string(l.first) + ": " + l.second + "\n";
		auto &ex = dumpExprs[fname];
		for (auto &e : ex)
			r += "   " + e + "\n";
	}
	return r;
}
