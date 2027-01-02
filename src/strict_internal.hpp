#pragma once
// Internal to the strict type checker (strict_types.cpp, strict_expr.cpp, strict_calls.cpp).
#include "ylang/strict_sigs.hpp"
#include "ylang/strict_check.hpp"
#include <functional>
#include <map>
#include <set>

struct ParamInfo {
	std::string name;
	TypeP type = nullptr;
	bool hasDefault = false, variadic = false, kwargs = false, isRef = false, isConst = false;
	Expr *defaultValue = nullptr;
};
const std::set<std::string> *strictDynPrivate(const std::string &path);
struct StrictModule;
struct GenericDecl;
struct GenInst;
struct FuncInfo {
	std::string name, owner; // owner: the class for a method, "" for a function
	std::vector<ParamInfo> params;
	TypeP ret = nullptr;
	const FuncStmt *decl = nullptr;
	LambdaExpr *lam = nullptr;
	AccessLevel access = AccessLevel::PUBLIC;
	bool isCached = false;
	TypeP type = nullptr; // function[(params) -> ret]
	std::shared_ptr<StrictModule> module; // imported from a strict module
	std::string modulePath;
	int index = 0;
};
struct FieldInfo {
	std::string name, owner;
	TypeP type = nullptr; // null until the constructor that infers it has been scanned
	AccessLevel access = AccessLevel::PUBLIC;
	bool isConst = false, isStatic = false;
	int line = 0;
	bool acyclic = false; // `let acyclic self.f: ...`: the programmer promises no circle is built through this field (the cycle warning skips it)
	bool isWeak = false; // `let weak self.f: C | None`: the field does not keep the object alive and reads None once it is gone
	bool viaTvar = false; // generics 4: declared with a type that came from a type parameter of an instance (the VM keeps the declared `T` erased)
};
struct ClassData {
	std::string name;
	std::vector<std::string> parents;
	std::map<std::string, FieldInfo> fields;
	std::map<std::string, std::vector<std::shared_ptr<FuncInfo>>> methods;
	bool isEnum = false, isBuiltinError = false;
	std::vector<std::pair<std::string, TypeP>> enumMembers; // in order
	ClassStmt *decl = nullptr;
	std::shared_ptr<StrictModule> module;
	bool resolved = false;
};
struct StrictModule {
	std::string path;
	std::vector<Stmt *> program; // kept alive (never freed: types and decls point into it)
	std::map<std::string, std::vector<std::shared_ptr<FuncInfo>>> funcs;
	std::map<std::string, TypeP> globals;
	std::map<std::string, std::shared_ptr<ClassData>> classes, hidden; // hidden: classes of the modules it imports, which it did not import by name
	bool strict = false;
	std::set<std::string> privateNames; // `#private:` names of a `#module` file: importers may not use them
};

struct VarInfo {
	enum Kind { Local, Param, Global, Function, Class, Import, Module, Builtin } kind = Local;
	TypeP type = nullptr;
	bool isConst = false;
	std::string cls{};						 // Kind Class: the class name
	std::vector<std::shared_ptr<FuncInfo>> funcs{}; // Kind Function
	std::string module{};					 // Kind Module / Import: module name
	bool isRefParam = false;
	bool readGuard = false;  // `let r = rw.read()`: a const view of the value in a RwLock (a write is the S-code read-guard-write)
	bool holdsConst = false; // D184: a non-const variable of a class type that may hold a const object (bound or assigned from a const source): a property write or mutating method through it is a ConstError
	bool nameOnly = false; // `<<@const a>>` of a variable that is not const: the name is read-only, the object is not a const one (what it is given to may write to it)
	bool hasInt = false; // `let const N = 4`: a value that can size a stack_array / bitset
	long long intVal = 0;
	bool constInner = false; // 8L: a copy of a const list / dict whose inner lists, strings and objects stay const (the VM raises ConstError on a write into one)
};

struct Narrow {
	std::map<std::string, TypeP> v;
	std::map<std::string, std::pair<int, int>> store; // narrowings made by a store (`x = value`): where, checked when the narrowed type is used
};

// S18: a type test that narrows (`v is int`, `typeof(v) === "integer"`, `v !== None`, `v is Circle`)
struct TestInfo {
	Expr *src = nullptr;
	bool neg = false;							// the branch that runs when the test is FALSE is the positive one for `x is not T`
	std::function<bool(TypeP)> pick; // does this union member pass the test
	std::function<bool(TypeP)> keepNo; // members that can still be there when the test fails (default: those that do not pass)
	std::string cls;						  // a class test (`x is Shape`): the class; `if o is Shape as s:` types s as Shape when o is an `object()`
	TypeP lib = nullptr;					  // the tested class is one of a library (`x is Raylib.Image`)
	TypeP tested = nullptr;				  // generics 6: `x is list[int]`: the whole tested type (the elements are checked at the test; an empty collection fails it)
};
struct NarrowRec { // a narrowing that was applied to a plain name: checked when the function is done
	std::string name;
	int line, col;
	bool global, refParam;
	bool byStore = false;
};

struct AsRef {
	std::string name, alias;
	int line, col;
};

struct FnCtx {
	TypeP ret = nullptr;
	std::string name;
	ClassData *cls = nullptr;
	bool isCtor = false;
	bool isLambda = false;
	bool sawReturnValue = false;
	std::vector<std::shared_ptr<FuncInfo>> *dummy = nullptr;
	int loopDepth = 0;
	std::set<std::string> assigned; // the names the body assigns (not the closures inside it)
	std::vector<TypeP> *retCollect = nullptr; // a spawn body without `-> T`: the types of its `return` values
};

bool isEmptyLiteral(Expr *e); // `[]`, `{}`, `{,}`
bool hasOpKnown(const std::string &name); // generics 4: an operator method a `has` constraint may name
inline bool isHasMethod(const TypeSpec &c, const std::string &n) { // generics 6: `n` is a method with a signature in this constraint
	for (auto &m : c.hasMethods)
		if (m.name == n) return true;
	return false;
}
const char *opText(TokenType op); // the operator as written (generics 4 messages)
struct StrictTc {
	std::vector<Diagnostic> out;
	std::vector<Diagnostic> warns; // warnings of the typed pass (W0049): not errors, returned through StrictOptions::warnings
	std::string file;
	std::map<std::string, std::shared_ptr<ClassData>> classes;
	std::map<std::string, std::vector<std::shared_ptr<FuncInfo>>> funcs;
	std::map<std::string, std::shared_ptr<StrictModule>> modules; // imported strict modules by path
	bool dynImport = false; // S19: the file imports a file that is not strict (or is broken): names it brings in are unknown here, typed Invalid, and checked by the VM at run time
	bool vectorLib = false; // `import Vector` (or `import vector from Vector`): the constructor `vector(...)` exists
	std::map<std::string, std::string> importedFrom;			  // local name -> module name (built-in) for `import x from Math`
	std::vector<std::map<std::string, VarInfo>> scopes;
	std::vector<Narrow> narrows;
	FnCtx fn;
	GetExpr *assignTargetNode = nullptr; // the field being stored to: a missing field is S0009, a method S0010 (as in S1), not S0020
	bool dynamicFile = false; // the linter's pass over a file without the pragma: its types are read, its program must stay as it is
	int quiet = 0; // >0: pre-passes whose diagnostics are dropped
	int quietErrs = 0; // how many diagnostics were dropped while quiet (generics 6: a probe call that fails)
	bool dumping = false;
	bool mono = false;  // generics: rewrite the AST to the instances (native backend only)
	bool isSub = false; // checking an imported module
	bool genInst = false; // checking an instance of a generic (generics 3: a type test on a value that came from T is decided here)
	bool inImported = false; // checking an instance of a generic imported from a module (its diagnostics are folded into one message at the import)
	std::string importedMsg, importedWhat, importedCur;
	std::string curFn;
	std::map<std::string, TypeP> globalTypes; // top-level variables, kept after the scopes are gone (a module's exports)
	std::vector<std::string> knownBuiltins;
	std::function<std::vector<std::string>(const std::string &)> moduleNames;
	std::map<std::string, std::string> dumpHeaders;
	std::vector<std::string> dumpOrder;
	std::map<std::string, std::vector<std::pair<int, std::string>>> dumpLocals;
	std::map<std::string, std::vector<std::string>> dumpExprs;
	std::string renderDump();
	static void eachStmtPublic(const std::vector<Stmt *> &body, const std::function<void(Stmt *)> &fn);

	// ---- reporting
	void checkWeakField(const FieldInfo &fi, LetStmt *l);
	void cycleWarnings();
	Diagnostic &err(const char *kind, const std::string &title, int line, int col, const std::string &focus = "", const std::string &label = "");
	void mismatch(const std::string &what, TypeP got, TypeP want, Expr *at, const std::string &extraHelp = "");

	// ---- types
	TypeP resolveSpec(const TypeSpec *spec, ValueType base, bool havePlain, int line, int col, const std::string &what);
	TypeP fromParam(const ParamSpec &p, const std::string &owner);
	TypeP specOrNull(const std::shared_ptr<TypeSpec> &s, ValueType t, bool written, int line, int col, const std::string &what);

	// ---- classes
	ClassData *ownClass(const std::string &n);
	ClassData *findClass(const std::string &n);
	bool descends(const std::string &a, const std::string &b, int depth = 0);
	std::vector<std::string> mro(const std::string &c); // the class and its ancestors, nearest first (C3, as the VM)
	std::vector<std::string> mroC3(const std::string &c, int depth, bool *ok);
	const FieldInfo *findField(const std::string &cls, const std::string &name, std::string *where = nullptr);
	std::vector<std::shared_ptr<FuncInfo>> *findMethods(const std::string &cls, const std::string &name, std::string *where = nullptr);
	void buildClass(ClassStmt *c, const std::shared_ptr<StrictModule> &mod);
	void scanCtorFields(ClassData *cd);
	bool accessible(AccessLevel a, const std::string &owner);

	// ---- scopes
	void push();
	void pop();
	VarInfo *lookup(const std::string &n);
	std::map<std::string, std::shared_ptr<ClassData>> hiddenClasses; // generics 5: the classes of an imported module: found (before the importing file's own) only while an instance of an imported generic is checked
	std::map<std::string, VarInfo> hiddenFuncs; // generics 4: the functions of an imported module that its generics may call, visible only while an instance of an imported generic is checked
	// closures: the variables a capture list takes from the scope around (typed like the original); declared as locals of the function that captures
	std::vector<std::pair<std::string, VarInfo>> captureVars(const std::vector<CaptureSpec> &caps, const std::vector<ParamSpec> &params, std::vector<Stmt *> &body, int line, int col);
	std::vector<std::pair<std::string, VarInfo>> pendingCaptures;
	TypeP varType(const std::string &n, VarInfo *vi);
	void declare(const std::string &n, VarInfo vi);
	void setNarrow(const std::string &n, TypeP t);
	void killNarrow(const std::string &n);
	void killField(const std::string &name);	// a store to a field called `name` (through any object): narrowings of paths ending in it
	void killPaths();							// every narrowing of a field path (`b.inner`): a call, a store through any name, or a loop can change it
	std::string pathKey(Expr *e);			// `a.b.c` for a variable followed by field reads, else ""
	TypeP pathNarrowed(GetExpr *g, TypeP declared);
	bool callCanMutate(Expr *e);
	bool mayMutate(Expr *e);

	// ---- statements
	void program(const std::vector<Stmt *> &prog);
	void collect(const std::vector<Stmt *> &prog);
	void checkFunc(FuncStmt *f, ClassData *cls);
	void block(std::vector<Stmt *> &body, bool newScope = true);
	void stmt(Stmt *s);
	void checkLet(LetStmt *l);
	void checkMultiLet(MultiLetStmt *m);
	void checkAssign(AssignStmt *a);
	void checkMultiAssign(MultiAssignStmt *m);
	void checkImport(ImportStmt *i);
	void hideModuleClasses(const StrictModule &mod);
	void checkForEach(ForEachStmt *f);
	void checkTry(TryStmt *t);
	void checkSwitch(SwitchStmt *s);
	void doReturn(ReturnStmt *r);
	bool terminates(const std::vector<Stmt *> &body);
	void assignedIn(const std::vector<Stmt *> &body, std::set<std::string> &names);
	void narrowFor(Expr *cond, std::map<std::string, TypeP> &pos, std::map<std::string, TypeP> &neg);
	void narrowStore(const std::string &n, int line, int col, TypeP declared, TypeP vt);
	bool assignsWithin(std::vector<Stmt *> &body, const std::string &n, TypeP nt);
	bool endsWithValue(std::vector<Stmt *> &body, const std::string &n);
	void applyNarrow(const std::map<std::string, TypeP> &m);
	// ---- S18 narrowing (strict_narrow.cpp)
	std::vector<NarrowRec> pendingNarrow;
	std::vector<AsRef> pendingAsRef, asRefAll;
	std::map<std::string, std::pair<int, int>> narrowAt; // where the test that produced the narrowing of a name is
	TestInfo *asTest = nullptr;									 // set while the `as` binding of an if / while is checked
	TypeP testedLibClass(Expr *right);
	bool parseTest(Expr *c, TestInfo &t);
	int decideTest(Expr *cond);					 // generics 3: 1 / 0 when a type test is decided by concrete types, -1 unknown, -2 refused (reported)
	bool testableElems(TypeP t, std::string &why); // generics 6: an element type a test can check
	TypeP genericTestType(const TestInfo &ti); // the type a test narrows a `T` value to (null: not supported)
	void pruneDeadBranches(IfStmt *i);
	TypeP narrowedBy(TypeP t, const TestInfo &ti, bool positive);
	void narrowedBlock(std::vector<Stmt *> &body, Expr *cond, const std::map<std::string, TypeP> &pos);
	void finishNarrowing(FuncStmt *f);
	void aliasWalk(std::vector<Stmt *> &rest, const std::string &v, TypeP narrowed, int line, int col);
	void checkCondition(Expr *c);

	// ---- expressions
	TypeP expr(Expr *e, TypeP expected = nullptr);
	TypeP exprInner(Expr *e, TypeP expected);
	TypeP binary(BinExpr *b, TypeP expected);
	TypeP binaryTypes(TokenType op, TypeP L, TypeP R, BinExpr *node, bool inplace = false);
	int assignLine = 0, assignCol = 0; // while the operator of `x += v` is checked
	FuncInfo *overloadFor(const std::vector<std::shared_ptr<FuncInfo>> &ms, const std::string &name, TypeP arg, int line, int col, bool &atRunTime, Expr *operand = nullptr);
	void checkOverrides(const std::string &cls, const std::string &name, Resolved *res, std::vector<Expr *> *args, const std::vector<TypeP> &types, const std::vector<std::string> &names, int line, int col);
	int chooseOverload(const std::vector<std::shared_ptr<FuncInfo>> &cands, const std::vector<TypeP> &types, const std::vector<std::string> &names, bool &atRunTime, const std::vector<Expr *> *args = nullptr);
	TypeP libOperator(const char *name, TypeP obj, std::vector<Expr *> args, BinExpr *node);
	TypeP magicBinary(TokenType op, TypeP L, TypeP R, BinExpr *node, bool *handled, bool inplace);
	TypeP list(ListExpr *e, TypeP expected);
	TypeP unionMemberFor(Expr *lit, TypeP expected, TK kind); // D198: the member of a union that a collection literal fits
	// ---- native containers (src/strict_native.cpp)
	std::map<std::string, long long> constInts; // the same for the top level, before its variables are declared
	bool foldInt(Expr *e, long long &out);
	std::string subclassHelp(const std::string &cls, const std::string &member, Expr *object); // `if x is Sub as s` for a member only Sub has
	TypeP nativeSpec(const TypeSpec *s, int line, int col, const std::string &what);
	TypeP stackLiteral(ListExpr *e, TypeP expected);
	void matrixCopy(Expr *&x, TypeP want); // D191: a row put into a matrix is a copy (the VM would share the list)
	TypeP stackRepeat(BinExpr *b, TypeP expected);
	void stackIndexCheck(IndexExpr *e, TypeP base);
	TypeP stackMethod(MethodCallExpr *m, TypeP recv);
	TypeP bitsetMethod(MethodCallExpr *m, TypeP recv);
	TypeP orderedMethod(MethodCallExpr *m, TypeP recv);
	TypeP spanMethod(MethodCallExpr *m, TypeP recv);
	TypeP nativeCtor(CallExpr *c);
	TypeP nativeBinary(TokenType op, TypeP L, TypeP R, BinExpr *node);
	bool allowSpan = false; // while the parameter types of a function are resolved: the only place a span[T] may be written
	void spanResizeCheck(const std::vector<Stmt *> &prog); // the resize-free rule of span (docs/native-types.md)
	TypeP setLit(SetExpr *e, TypeP expected);
	TypeP dictLit(DictExpr *e, TypeP expected);
	TypeP tupleLit(TupleExpr *e, TypeP expected);
	TypeP comprehension(CompExpr *e, TypeP expected);
	TypeP index(IndexExpr *e);
	TypeP slice(IndexExpr *e, TypeP base);
	TypeP get(GetExpr *g);
	TypeP rowAsValue(const std::string &scope, const std::string &name, TypeP expected);
	TypeP getExpected = nullptr;
	TypeP lambda(LambdaExpr *l, TypeP expected);
	bool concCall(CallExpr *c, TypeP expected, TypeP *out); // spawn, Channel[T](...), Mutex[T](...), Atomic[T](...) (src/strict_conc.cpp)
	void concTransfer(Expr *a, const char *where, bool refMode = false); // an argument or sent value that crosses a task: S-codes of provable TransferErrors
	void concCaptures(LambdaExpr *l);
	TypeP concSelect(MethodCallExpr *m, TypeP r);
	bool concStatic(MethodCallExpr *m, TypeP *out); // Task.each / map / fold and Thread.start (src/strict_conc.cpp)
	TypeP concSpawn(Expr *callee, std::vector<Expr *> &rest, std::vector<CopyMode> &modes, Expr *node, const char *cls, const char *given);
	bool lastConstHeld = false;		 // set by isConstTarget: the const it found is a variable that holds a const object (D184)
	bool lastConstWasGuard = false; // set by isConstTarget: the const it found is a RwLock read guard
	std::map<std::string, std::vector<TypeP>> selElems; // select object -> the element type of each case (a `when ch.recv() as x` binding)
	TypeP call(CallExpr *c, TypeP expected);
	bool inferGeneric(const std::string &gname, const std::vector<std::string> &tparams, FuncInfo &fi, const std::vector<Expr *> &args, TypeP expected, int line, int col, std::vector<TypeP> &targs, bool report, const GenericDecl *gd = nullptr);
	bool widenErased(Expr *&val, TypeP target); // generics 4: an int (or a literal collection of ints) stored where an instance's `T` is float: the VM keeps the int, so convert here
	bool methodFits(TypeP targ, const std::string &name, TypeP sig, std::string &detail); // generics 6: does `x.name(params)` work on a value of `targ` and give a result that fits `sig`
	bool hasMissing(TypeP targ, const std::vector<std::string> &has, std::string &missing); // generics 4: the first operator method of `has` the type lacks (false: all there)
	TypeP hasOperation(TokenType op, TypeP L, TypeP R, BinExpr *at, bool report); // generics 4: `a + b` on type parameters with `has`; null when not such an operand pair
	bool checkBoundsOf(const std::string &gname, const std::vector<std::string> &tparams, const std::vector<std::shared_ptr<TypeSpec>> &bounds, const std::vector<TypeP> &targs, int line, int col);
	TypeP genericMethodCall(MethodCallExpr *m, const std::string &cls, const std::vector<std::shared_ptr<FuncInfo>> &cands, TypeP expected, const std::string &shown, int kind);
	TypeP genericCall(CallExpr *c, const GenericDecl &g, TypeP expected);
	std::string argTypes(std::vector<Expr *> &args);
	TypeP genericOverloadCall(CallExpr *c, const std::vector<const GenericDecl *> &gds, TypeP expected); // generics 3: several generic functions of one name, or a generic and a plain one
	TypeP genericValue(VarExpr *v, const GenericDecl &g);
	TypeP defaultArg(const GenericDecl &g, size_t i, const std::map<std::string, TypeP> &b, int line, int col); // generics 5: the default type argument of parameter i, written types of the earlier ones substituted
	bool completeTypeArgs(const GenericDecl &g, std::vector<TypeP> &targs, int line, int col); // fills the trailing arguments from their defaults (false: one is invalid)
	TypeP unbound(TypeP t) { TypeP b = varBound(t); return b ? b : t; } // a constrained type parameter seen as its constraint
	bool checkBounds(const GenericDecl &g, const std::vector<TypeP> &targs, int line, int col); // false (and an error) when a type argument breaks a constraint
	bool refuseVar(TypeP t, const std::string &what, Expr *at, const char *kind = "generic-operation"); // a type parameter used in a way version 1 does not allow
	std::vector<std::string> genericParents(ClassStmt *c); // the parent names with `inherits Base[int]` made into instance names
	TypeP callClassValue(CallExpr *c, TypeP classType);
	TypeP classHookResult(CallExpr *c);
	TypeP methodCall(MethodCallExpr *m, TypeP expected);
	TypeP builtinMethod(MethodCallExpr *m, TypeP recv, TypeP expected);
	bool literalFits(Expr *e, TypeP t);
	TypeP sigCallRows(const std::vector<const SigRow *> &rows, const std::vector<const SigRow *> &all, const std::string &scope, const std::string &name, const std::string &shown, std::vector<Expr *> &args, TypeP recv, Expr *node, bool *found, Resolved::Kind kind, const std::string &owner, bool declaredReceiverConst);
	bool bindNamedArgs(const std::vector<const SigRow *> &rows, const std::string &shown, std::vector<Expr *> &args, std::vector<const SigRow *> &chosen, Expr *node);
	TypeP sigCall(const std::string &scope, const std::string &name, const std::string &shown, std::vector<Expr *> &args, TypeP recv, Expr *node, bool *found, Resolved::Kind kind, const std::string &owner, bool declaredReceiverConst);
	TypeP funcValueCall(Expr *node, TypeP fty, std::vector<Expr *> &args, const std::string &what);
	TypeP constructorCall(CallExpr *c, ClassData *cd);
	TypeP superCall(MethodCallExpr *m);
	TypeP enumCall(MethodCallExpr *m, ClassData *cd);
	bool bindArgs(FuncInfo &fi, std::vector<Expr *> &args, std::vector<TypeP> &argTypes, std::string &problem, std::vector<int> *map);
	bool lvalue(Expr *e);
	bool isConstTarget(Expr *e, std::string *what, bool recv = false);
	// D190: holdsConst is tracked per path: a branch starts from the marks before the statement, the marks join (const if either path leaves it const) where the paths meet
	struct ConstFlow {
		std::map<VarInfo *, bool> base, joined;
		bool anyExit = false, hasFall = false;
	};
	std::map<VarInfo *, bool> constMarks();
	std::vector<VarInfo *> &markable0(); // the variables of the outermost scope that can hold a const mark (not its functions and classes: a big file has hundreds), cached
	std::vector<VarInfo *> m0Cache;
	const VarInfo *m0First = nullptr;
	size_t m0Size = (size_t)-1;
	void setConstMarks(const std::map<VarInfo *, bool> &m);
	void cfBegin(ConstFlow &f);
	void cfBranch(ConstFlow &f);					   // the next branch starts from the marks before the statement
	void cfEndBranch(ConstFlow &f, bool leavesFunction); // a branch ended (one that returns / throws does not reach the join)
	void cfEnd(ConstFlow &f, bool allCovered);			 // allCovered: every path went through a branch (an `else` / `default` exists)
	std::set<VarInfo *> *constEver = nullptr;			 // loops: variables an assignment inside the body made const
	void loopConst(const std::function<void()> &body);
	bool firstSelfMutation(const std::string &cls, const std::string &name, std::set<std::string> &visiting, MutInfo &out); // D190
	bool methodReturnsSelfState(const std::string &cls, const std::string &name); // D190: some `return` of the method is `self.f...`
	bool constSrcAny(Expr *e); // D190: like constSource, for lists, dicts and sets too
	bool constSource(Expr *e); // D184: the value of `e` is a const object of a class type (const name, element or field of one, a variable that holds one, a call returning a const parameter)
	bool methodMutatesSelf(const std::string &cls, const std::string &name, std::set<std::string> &visiting); // D172: a method that provably writes to `self` (a const receiver refuses it at run time)
	void recordSelfWrites(const Expr *at, const std::string &cls, const std::string &name);
	bool overrideMutatesSelf(const std::string &cls, const std::string &name); // of some subclass
	bool typeMatchesLiteralContext(Expr *e, TypeP want);
	Resolved *newRes(Resolved::Kind k, const std::string &name, const std::string &owner, const FuncStmt *decl = nullptr, int ov = 0, const std::string &sig = "");
	std::string describeFn(const FuncInfo &f);
	TypeP checkAgainst(Expr *e, TypeP want, const std::string &what);
	void record(Expr *e, TypeP t) { e->sty = t; }
	bool orderable(TypeP a, TypeP b, std::string *why);
	std::string typeNameFor(TypeP t) { return t->str(); }
	std::string builtinHelp(const std::string &key, const std::string &name);
	void dumpVar(const std::string &fnName, int line, const std::string &line_text);

	// ---- modules
	std::shared_ptr<StrictModule> loadModule(const std::string &path, ImportStmt *at);
	bool privateDynName(const std::string &name, const std::string &lib, int line, int col); // the same for a module that is not strict
	bool bareNamespaceClass(const GenericDecl *g, const std::string &name, int line, int col); // generics 5.1: `Stack` written after `import "m.ymm"` (only `m.Stack` names it)
	bool privateModuleName(const StrictModule &mod, const std::string &name, const std::string &lib, int line, int col); // reports a use of a `#private:` name
};

// strict_calls.cpp: the one overload of `cands` that fits a call
TypeP strictUserCall(StrictTc &ck, Expr *node, std::vector<Expr *> &args, std::vector<std::shared_ptr<FuncInfo>> &cands, const std::string &shown, Resolved::Kind kind, std::vector<CopyMode> *modes);
