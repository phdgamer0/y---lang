#pragma once
#ifndef YLANG_STRICT_SIGS_HPP
#define YLANG_STRICT_SIGS_HPP
#include "strict_types.hpp"
#include <functional>
#include <map>

// Interned types and the built-in signature tables (stage S2). The tables are text rows parsed once; see src/strict_sigs.cpp.
TypeP tInvalid();
TypeP tInt();
TypeP tFloat();
TypeP tBool();
TypeP tStr();
TypeP tBigInt();
TypeP tFixed(const std::string &kindName); // int8 .. float64
TypeP tNone();
TypeP tRange();
TypeP tBytes();
TypeP tJson();
TypeP tSlice();
TypeP tPair(TypeP k, TypeP v);
bool strictJsonFits(TypeP t); // a value of this type is JSON-shaped (assignable to json)
TypeP tRangeOf(TypeP elem);
TypeP tAny(const std::string &name = ""); // signature patterns only: "" any value, T K V U W type variables, num, iter, seq, sized
TypeP tList(TypeP e);
// native containers (D187, docs/native-types.md): a list / dict type with a tag in `name`, so it is a different interned type from list[T] / dict[K, V]
TypeP tStack(TypeP e, long long n);	  // stack_array[T, N]
TypeP tSpan(TypeP e);					  // span[T]
TypeP tBitset(long long n);				  // bitset[N] (a list of bool underneath)
TypeP tOrdered(TypeP k, TypeP v);		  // ordered_map[K, V]
bool isStackArray(TypeP t);
bool isSpan(TypeP t);
bool isBitset(TypeP t);
bool isOrdered(TypeP t);
long long nativeBytes(TypeP t);			  // bytes of a stack_array (nested ones too) / bitset
long long nativeSize(TypeP t);			  // N of a stack_array / bitset
TypeP tSet(TypeP e);
TypeP tVector(TypeP e);
TypeP tDict(TypeP k, TypeP v);
TypeP tTuple(const std::vector<TypeP> &e);
TypeP tVarTuple(TypeP e);
TypeP tClass(const std::string &name);
TypeP tClassArgs(const std::string &name, const std::vector<TypeP> &args); // task / channel / mutex / atomic with their element type
TypeP tVar(const std::string &name); // a type parameter of a generic declaration
TypeP tVarBound(const std::string &name, const std::vector<TypeP> &allowed); // ... with a constraint (generics 2)
TypeP varBound(TypeP v); // the constraint as one type, or null
// `[T: has __plus__]` (generics 4); `methods` (generics 6, `has size() -> int`): name -> the signature as a function type; the name is also listed in `names`
TypeP tVarHas(const std::string &name, const std::vector<std::string> &has, const std::vector<std::pair<std::string, TypeP>> &methods = {});
std::vector<std::string> varHas(TypeP v); // the operator and method names a type parameter is declared to have
std::vector<std::pair<std::string, TypeP>> varHasMethods(TypeP v); // the methods with signatures (a function type each: parameters, result)
extern std::string (*gStrictClassDisplay)(const std::string &name); // an instance of a generic class is named `Stack_int`: shown as `Stack[int]`
TypeP tClassObj(const std::string &name);
TypeP tEnum(const std::string &name);	// a member of enum `name`
TypeP strictEnumUnder(TypeP t);			// the int / str an Enum type is at run time; any other type gives itself
TypeP tModule(const std::string &name);
TypeP tFunc(const std::vector<TypeP> &params, TypeP ret);
TypeP tUnion(const std::vector<TypeP> &alts, bool flex = false); // flattened, deduplicated; one alternative gives itself
TypeP tOptional(TypeP t);																	// t | None
TypeP tWithoutNone(TypeP t);
TypeP strictMapType(TypeP t, const std::function<TypeP(TypeP)> &to); // t with every part that `to` has an answer for (not null) replaced by it

// hooks the checker installs: is class `a` a subclass of (or equal to) class `b`
extern bool (*gStrictDescends)(const std::string &a, const std::string &b);
// hook: the element type a `for` over an object of class `name` gives (its __traverse__ result), or null
extern TypeP (*gStrictClassIter)(const std::string &name);
// hook: the underlying type (int or str) of the members of enum `name`
extern TypeP (*gStrictEnumUnder)(const std::string &name);

bool strictExcludedBy(TypeP m, TypeP excluded); // generics 7: `m` is the excluded type or a subclass of it
bool strictAssignable(TypeP from, TypeP to); // may a value of type `from` be stored where `to` is declared (int -> float and int -> bigint widen)
TypeP strictJoin(TypeP a, TypeP b);			// the one type of two list elements / ternary branches, or null
TypeP strictIterElem(TypeP container);		// the type of the elements a `for` over `container` gives, or null when it cannot be iterated
TypeP strictNumResult(const std::string &name, const std::vector<TypeP> &args, TypeP res); // the result of the `int | float` rows of abs, max, min and sum: float when no int can be among the values

struct SigRow {
	std::string scope; // "" global function, "@Math" module function, else the receiver pattern (`list[T]`, `str`, `seq[T]`)
	std::string name;
	bool mutating = false;
	std::vector<TypeP> params;
	std::vector<bool> optional; // the parameter may be left out (all optional ones come last)
	std::vector<bool> ref;		// `@T`: a reference out-parameter of a library function, the call passes `@x`
	bool variadic = false;		// the last parameter repeats
	TypeP ret = nullptr;			// may contain pattern variables, or an Any named "self" (the receiver type)
	std::string text;
	TypeP recv = nullptr;
	bool needsNumeric = false; // sum/average/...: the element type must be a number
	std::vector<std::string> names;	   // the public parameter name of each position ("" in a row written without names): `%name = value` binds by these (D211)
	bool lib = false; // a row of an external library: None for an optional parameter means "left out" (so does skipping it by name)
	std::vector<std::string> kwNames; // the parameters after `*values` (`println(*values: any, sep: str = " ")`) or after a bare `*` in a library row: given by name only, they stay named arguments of the call
	std::vector<TypeP> kwTypes;
	std::vector<std::string> defaults; // the default of a parameter as source text (`true`, `" "`, `None`, `0`), "" none: fills a parameter that a named call skips
};

// D211: binding the arguments of a call that has named ones to the parameters of one row
struct NamedBind {
	bool ok = false;
	std::string kind;				  // "unknown" "twice" "missing" "skip" "nonames" "variadic" "arity" when not ok
	std::string problem;			  // the sentence for the error (without the callee)
	std::string name;				  // the argument or parameter the problem is about
	std::vector<int> src;			  // per parameter position: the index of the given argument that fills it, or -1: the default in `fill`
	std::vector<std::string> fill;	  // the default text of the positions with src -1
};
// `given[i]` is the name of argument i ("" for a positional one; positional ones come first)
NamedBind strictBindNames(const SigRow *r, const std::vector<std::string> &given);
// the plan of a call that has named arguments (VM side, no types): the first row whose names fit; kind "" when it works
struct NamedPlan {
	bool ok = false;
	std::string kind, error; // kind as in NamedBind ("unknown", "twice", "missing", ...), error: the message with a did-you-mean
	std::vector<int> src;
	std::vector<std::string> fill;
};
// words the "unknown" problem of a call no signature takes: `name` becomes the given name that no signature has ("" when each is known to some signature)
std::string strictUnknownName(const std::vector<const SigRow *> &rows, const std::vector<std::string> &given, std::string &name);
NamedPlan strictPlanNames(const std::vector<const SigRow *> &rows, const std::vector<std::string> &given, const std::string &shown);
// a default as source text -> its parts for building a literal: kind 'b' bool, 'i' int, 'f' float, 's' string, 'n' None
char strictDefaultKind(const std::string &text, std::string *str);
// every public parameter name of a row set, for "did you mean" (union over the rows)
std::vector<std::string> strictParamNames(const std::vector<const SigRow *> &rows);

struct Bindings {
	std::map<std::string, TypeP> v;
	bool lib = false; // the row of an external library: a callback may take more than it is given (`Pt | None` for a `Pt`) and may return what is not used
};
bool strictUnify(TypeP pattern, TypeP actual, Bindings &b);
TypeP strictSubst(TypeP pattern, const Bindings &b, TypeP self);

// rows named `name` for a receiver kind ("list", "str", "dict", "set", "num", "tuple", "range"), module ("@Math") or global ("")
const std::vector<const SigRow *> &strictRows(const std::string &scopeKey, const std::string &name);
bool strictHasScope(const std::string &scopeKey);
// every name that has a row in a scope
std::vector<std::string> strictRowNames(const std::string &scopeKey);
// which receiver kind a static type uses for method rows ("list", "str", ...; "" none)
std::string strictScopeKey(TypeP t);
const std::map<std::string, TypeP> &strictModuleConstants(const std::string &module); // `Math.PI`
bool strictKnownModule(const std::string &module);
bool strictOpaqueClass(const std::string &name); // `file`: the handle FileStream.Open returns; also every class of a library with a signature file

// ---- libraries with a signature file (src/strict_libs.cpp, docs/libraries.md)
struct StrictLib {
	std::string module, file;					 // `KitTest`, the signature file it was read from
	std::map<std::string, std::string> classes; // bare class name -> "Module.Class" (the type name)
	std::map<std::string, std::string> enums;	 // bare enum name -> "Module.Enum" (a member is its int at run time)
	std::map<std::string, std::string> parent;	 // "Module.Class" -> "Module.Parent"
};
// the library `module` (found next to its liby-<name>.so by the VM's own search path), or null; `problem` says why not
const StrictLib *strictLibrary(const std::string &module, std::string *problem = nullptr);
std::string libraryFile(const std::string &module); // the liby-<module> file `import` would load, "" when there is none (interpreter.cpp)
void strictDropModule(const std::string &module); // forgets the signatures of a built-in module
const StrictLib *strictLibraryOfType(const std::string &qualifiedName); // the library that owns "KitTest.Buffer" / "KitTest.Shade", or null
TypeP strictLibType(const std::string &qualifiedName);						 // the static type of "KitTest.Buffer" (a class handle) / "KitTest.Shade" (int), or null
const std::vector<std::pair<std::string, long long>> *strictLibEnumMembers(const std::string &qualifiedEnum); // members in order, or null
// the hooks src/strict_libs.cpp registers rows and constants with
void strictAddLibRow(const std::string &sig, bool instanceMethod, const std::map<std::string, TypeP> &typeNames);
TypeP strictParseLibType(const std::string &text, const std::map<std::string, TypeP> &typeNames);
TypeP strictLibField(const std::string &cls, const std::string &name, bool *readonly); // a property of a library class (its parents' too), or null
void strictAddLibField(const std::string &cls, const std::string &name, TypeP t, bool readonly);
void strictAddLibConstants(const std::string &scope, const std::map<std::string, TypeP> &c);
void strictAddLibOpaque(const std::string &qualifiedClass, const std::string &parent);
void strictCopyParentRows(const std::string &cls, const std::string &parent);

#endif
