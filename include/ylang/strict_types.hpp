#pragma once
#ifndef YLANG_STRICT_TYPES_HPP
#define YLANG_STRICT_TYPES_HPP
#include "ast.hpp"
#include <functional>
#include <map>
#include <set>
#include "diagnostics.hpp"

// Stage S2 of `#mode=strict` (docs/strict-mode-log-s2.md): the static types of a strict file.
// Types are interned: two equal types are the same pointer, so `a == b` compares them.
enum class TK { Invalid, // an error was reported; compatible with everything, so one mistake gives one message
	Int, Float, Bool, Str, BigInt, None,
	List, Set, Dict, Tuple, Vector, Range,
	Class,  // name: the class (user class or built-in error class)
	Union,  // args: the alternatives (flattened, sorted, no duplicates); flex: `int | float` from `**` / `//` style operators
	Func,   // args: parameter types, ret: result type
	Any,    // only in built-in signatures: "any value"
	Module, // name: a built-in or imported module used as `Math.Sqrt`
	ClassObj, // name: the class itself used as a value (`Ticket.issued`, `Color.RED`)
	Enum,   // name: a member of that enum (`Color.RED`, `let c: Color`); converts to its int/str, nothing converts to it
	Bytes,  // `bytes`: a packed mutable array of uint8 (docs/bytes-type.md); element type byte, no arguments
	Slice,  // `slice` (2026-12-19): what `x[a:b:c]` hands an `__at__`; opaque (the VM gives it no members), usable as a parameter type
	Pair,   // `pair[K, V]` (2026-12-19): the opaque object `pair(keys, values)` returns; only `dict(...)`, `length`, `typeof` and printing take it
	Json,   // `json` (2026-12-19): None, bool, int, bigint, float, str, list[json] or dict[str, json]; no members: narrow it with `is dict as d` first
	Var,    // name: a type parameter inside a generic declaration (docs/generics.md): opaque, only stored, returned, passed on, printed and compared with ===
	Fixed   // name: int8 .. uint64, float32, float64 (prototype, docs/fixed-width-proto.md); no implicit conversion in or out
};

struct SType {
	TK k = TK::Invalid;
	std::vector<const SType *> args;
	const SType *ret = nullptr;
	std::string name;
	bool flex = false;
	std::string str() const; // `int`, `list[int]`, `dict[str, int]`, `int | None`, `function[(int) -> str]`
	bool isNum() const { return k == TK::Int || k == TK::Float || k == TK::BigInt; }
	bool isFixed() const { return k == TK::Fixed; }
	bool hasNone() const;
};
typedef const SType *TypeP;

// What a call or an operator was resolved to. S3 reads this from Expr::res.
// D189: expressions (`xs[i]`, `o.f`) whose value is a list, dict, set or object reached through a const source: the VM keeps the shared value const when it is stored in a collection, the native backend cannot, so it refuses to share it
inline std::set<const Expr *> gConstShared;
// D190: values that are const sources (a const name or one that may hold a const value, an element / field of one, a call returning a const parameter): where one is stored in a collection or returned, the native
// reference gets the const bit (a later write through the collection raises the VM's ConstError); calls of methods that provably write to `self` (the receiver is checked for the bit)
inline std::set<const Expr *> gConstSrc;
inline std::set<const Expr *> gConstVar; // a read of a const place: a `let const`, a const parameter or loop variable, an element or field of one, a const field (handed to an `@` parameter that is written, the VM raises)
inline std::set<const Expr *> gConstStrVar; // a const string variable or field that is read (stored in a collection, the element stays const on the VM)
// those of them that start at a variable which is not const itself but may hold a const object (`g = next` in one branch): the native handle in the variable carries the bit, nothing is known here
inline std::set<const Expr *> gConstMay;
struct MutInfo { std::string msg; int line = 0, col = 0; }; // the ConstError the VM raises where the method first writes to self
inline std::map<const Expr *, MutInfo> gMutCalls;
struct ConstCap { std::string name; TypeP type; bool may; };
inline std::map<const Stmt *, std::vector<ConstCap>> gConstCaps; // by the first statement of a closure's body: the names it captures by value whose object (or whose elements' objects) is const, or may be
inline std::set<const Expr *> gConstOverrideSure; // those whose receiver is const for certain (a const name or field, or what is reached through one), not only by what the handle holds
inline std::map<const Expr *, std::vector<std::pair<std::string, MutInfo>>> gConstOverrideCls; // the same calls: for each class whose method of that name writes to self, where the VM raises
inline std::set<const Expr *> gConstOverrides; // calls on a const receiver whose method does not write to self, but the override of a subclass does: ConstError on the VM when the object is of that subclass

struct Resolved {
	enum Kind {
		UserFunction,  // a top-level function (name, decl; overload = index among the overloads of that name)
		Method,		  // a method of a user class, found on the static class `owner` (decl)
		StaticMethod,  // a method called on the class name
		Constructor,	  // `C(...)`: owner = C; decl = its __construct__ (null when it has none)
		SuperCall,	  // `super().m(...)`: owner = the class holding m
		Builtin,		  // a built-in function (`length`, `println`): name; sig = the matched signature row
		BuiltinMethod, // a method of a built-in type: owner = the receiver's type name (`list`), name, sig
		ModuleFunction, // `Math.Sqrt`, `Random.RandInt`...: owner = module
		FunctionValue, // a call through a value of function type
		Magic,		  // an operator on a class operand: name = the dunder, owner = the class holding it, decl
		MagicReverse,  // `__r_plus__` etc. on the right operand
		EnumMember,	  // `Color.RED`: owner = Color, name = RED
		ImportedFunction, // from a strict module: owner = module path, decl in that module
		BoundMethod,	  // `t.get` as a value: a function that remembers the object (owner = the static class, decl = the method)
		UnboundMethod	  // `T.get` as a value: a function whose first parameter is the instance
	} kind = Builtin;
	std::string name, owner, sig;
	const FuncStmt *decl = nullptr;
	int overload = 0;
	bool atRunTime = false; // the VM may choose another overload for the object or union member it finds at run time (refused natively)
};

struct StrictOptions {
	std::string file; // path of the file being checked (to find imported modules)
	bool dump = false;
	std::string *dumpOut = nullptr; // when set: filled with the type dump
	std::vector<std::string> knownBuiltins; // the global names of the interpreter (built-in functions and classes)
	std::function<std::vector<std::string>(const std::string &)> moduleNames; // the names a built-in module has (so a misspelt `Math.sqrt` is told apart from a function without a strict signature); empty: unknown
	bool mono = false; // native backend: instantiate the generics and rewrite the AST to the instances (never for a program the VM runs)
	std::vector<Stmt *> *monoOut = nullptr; // with mono: the program to emit (the generic declarations replaced by their instances)
	bool cycleWarn = false; // a native build (`-t`, `--emit-cpp`): warn about classes whose objects can form a reference cycle (W0050); the VM has a collector and never asks
	std::vector<Diagnostic> *warnings = nullptr; // when set: the checker's warnings (severity Warning, W-codes) go here; they are never in the returned errors
	const std::map<const FuncStmt *, const SType *> *inferredReturns = nullptr; // the linter's second pass: the result type of functions written without `-> T`
};

// The type checker. Returns every error of the file, sorted by position. On success every Expr has `sty` set.
std::vector<Diagnostic> strictTypeCheck(const std::vector<Stmt *> &program, const StrictOptions &opts);

// The strict modules a checked file imported, as the checker parsed and typed them (the native backend emits them with the importer).
// `path` is the string written in the import. `ambiguous`: the same string named two different files.
struct StrictModuleSource {
	std::string full;
	std::vector<Stmt *> program; // every Expr has `sty`
	bool ambiguous = false;
	std::set<std::string> privateNames; // `#private:` names (`m.keys()` leaves them out)
	std::vector<std::string> keyNames; // the names `m.keys()` lists, in definition order, generics included (the emitted program has instances instead)
	bool keysOk = true;					 // false: the module has a top-level statement whose names keys() does not model
};
const StrictModuleSource *strictModuleSource(const std::string &path);
// a module file that is not strict and does not parse: the file name as the VM shows it (the string written in the import) and its source
struct StrictBadModule { std::string file, source; };
const StrictBadModule *strictBadModule(const std::string &path);
void vmParseModuleOrThrow(const std::string &file, const std::string &source); // throws the first LangError of the file, none if it parses

// S18: the type tests that narrow (`x is int`, `x !== None`, `typeof(x) === "integer"`): the tested expression and which members of a union pass.
// neg: the test is written negated (`is not`, `!==`), so the branch where the written condition holds is the one where the pick fails.
struct StrictTest {
	Expr *src = nullptr;
	bool neg = false;
	std::function<bool(const SType *)> pick;
};
bool strictTestParse(Expr *cond, StrictTest &t);
bool strictTestInside(const SType *a, const SType *b); // generics 6: every value of type a also passes an element test for b (list[int] inside list[int | str])
bool strictTestOverlap(const SType *a, const SType *b); // ... some value could be both

// The text printed by `ymm --dump-types file.ymm`: per function the parameters, the locals and the type of each expression.
std::string strictDumpTypes(const std::vector<Stmt *> &program);

// Signature coverage: "kind name" for each built-in method that has a strict signature (used by tests and the log).
std::vector<std::string> strictMethodSignatureNames();
// signature table rows missing for the method names given ("list append" ...): used by `ymm --dump-methods`
std::vector<std::string> strictUncoveredMethods(const std::vector<std::string> &kindNameLines);

#endif
