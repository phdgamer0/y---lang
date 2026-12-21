// Generics version 1 (docs/generics.md): the registry of generic declarations and their instances, shared by the strict type checker passes.
// An instance is an ordinary declaration made by parsing the generic's tokens again with the type parameters bound (Parser::instantiate), named
// `Stack_int`; the checker types and checks it like any other class or function. A generic body is checked once as the instance whose type
// arguments are the opaque types `T` (TK::Var).
#ifndef YLANG_STRICT_GENERIC_HPP
#define YLANG_STRICT_GENERIC_HPP
#include "ylang/strict_sigs.hpp"
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

struct GenericDecl {
	Stmt *decl = nullptr;
	bool isClass = false;
	std::string name;		// the registry key: the name, or `name#2` for the second generic function of that name (generics 3: overloads)
	std::string userName; // the name the program wrote
	std::vector<std::string> tparams;
	std::vector<std::shared_ptr<TypeSpec>> bounds; // per type parameter: its constraint or null (generics 2)
	std::vector<std::shared_ptr<TypeSpec>> defaults; // per type parameter: its default type argument or null (generics 5: `class Map[K, V = int]`)
	size_t minArgs() const { size_t n = tparams.size(); while (n > 0 && n <= defaults.size() && defaults[n - 1]) n--; return n; } // the type arguments a use must write
	std::string nsAlias; // a class of a module imported in the namespace form (`import "m.ymm"`): only `m.Stack` names it, the bare `Stack` is an error in the importing file (generics 5.1)
	bool priv = false; // imported from a `#private:` name of the module: only the module's own instances may call it
	bool imported = false; // declared in an imported module: its instances are made in the importing file (generics 2)
	std::string importPath;
	int importLine = 0, importCol = 0;
};
struct GenInst {
	std::string name;	  // `Stack_int`
	std::string key;	  // `Stack[int]` (what the user reads)
	std::string generic; // `Stack`
	std::vector<TypeP> args;
	Stmt *decl = nullptr; // the ClassStmt / FuncStmt made for it
	bool hasVar = false;  // an argument contains a type parameter: a checking instance, never emitted
	bool isClass = false;
};
// an instance of a generic method (`map[str]` of `Stack_int`): an ordinary method added to its class, named `map_str`
struct MethodInst {
	std::string owner, method, name, key;
	std::vector<TypeP> args;
	FuncStmt *decl = nullptr;
};
namespace gen {
// generics across import: registers the generic declarations of an imported module (`import first, Stack from "m.ymm"`); instances are made in this file
void addImported(const std::vector<Stmt *> &moduleProg, const Stmt *importStmt, int line, int col, const std::string &path, const std::string &alias = "", const std::set<std::string> *hide = nullptr); // alias: `import "m.ymm"` (the namespace form): the generic functions are called `m.f(...)`
std::string bareAlias(const std::string &name); // a generic function of a namespace-imported module by the name its own module writes (`first` for `m.first`), "" when there is none
bool isImported(const std::string &generic);
bool isImportedOrigin(const std::string &origin); // the name an instance carries (`first`) is that of an imported generic, also one registered as `m.first` (the namespace form)
std::shared_ptr<void> save(); // the registry as it is (a module with generics of its own is checked in between)
void restore(const std::shared_ptr<void> &saved);
const MethodInst *requestMethod(const std::string &owner, const FuncStmt *generic, const std::vector<TypeP> &args); // null while it is pending
void reset(const std::vector<Stmt *> &prog); // finds the generic declarations of a program and makes their checking instances
int overloadsOverlap(const FuncStmt *a, const FuncStmt *b); // 0 told apart by arity or parameter kinds, 1 overlap (refused), 2 same kinds (a duplicate definition)
bool any();
const GenericDecl *decl(const std::string &name);						  // the first generic declaration of that name
std::vector<const GenericDecl *> overloads(const std::string &name); // every generic function of that name (generics 3), in program order
const GenInst *instOf(const std::string &instanceName);
// the instance of `generic` for these type arguments; null when it does not exist yet (it is made between two checker passes) or an argument is invalid
const GenInst *request(const std::string &generic, const std::vector<TypeP> &args);
bool materialize();	// makes the requested instances; true when there were any
bool pending();
size_t count();
const GenericDecl *biggest(); // the generic with the most instances (the one that grows without end)
// the program with every generic declaration replaced by its instances (a program without generics gives itself)
std::vector<Stmt *> augment(const std::vector<Stmt *> &prog, bool emission);
std::string display(const std::string &name);	  // `Stack_int` -> `Stack[int]`; any other name gives itself
std::string fixText(const std::string &text);	  // every instance name in a message shown as the user wrote it
bool hasVar(TypeP t);
TypeP subst(TypeP t, const std::map<std::string, TypeP> &b); // type parameters replaced; an instance of a generic class is requested again (Invalid when it is pending)
bool unify(TypeP pattern, TypeP actual, std::map<std::string, TypeP> &b);
bool pendingSeen(); // an instance was asked for during this pass that does not exist yet
void clearPendingSeen();
} // namespace gen

#endif
