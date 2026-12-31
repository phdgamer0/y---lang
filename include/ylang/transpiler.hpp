#pragma once
#ifndef YLANG_TRANSPILER_HPP
#define YLANG_TRANSPILER_HPP

#include "ast.hpp"
#include "objects.hpp"
#include <functional>
#include <set>
#include <unordered_set>
#include <string>
#include <vector>

enum class ConstType {
	INT,
	FLOAT,
	BOOL,
	STRING,
	VALUE
};

struct ConstSymbol {
	std::string cppName;
	ConstType type;
	bool isConstexpr;
};

// bit k set: the default of a later parameter receives the earlier parameter in slot k (`off` slots come first: self, obj) by reference
inline std::string refMaskStr(const std::vector<ParamSpec> &ps, int off) {
	unsigned m = 0;
	for (size_t j = 0; j < ps.size() && j + off < 32; j++)
		if (ps[j].mode == CopyMode::REF) m |= 1u << (j + off);
	return std::to_string(m);
}
struct UserFunctionInfo {
	std::string name;
	std::string cppName;
	std::string returnTypeStr;
	ValueType returnType;
	bool returnsRef;
	bool returnsConst;
	std::vector<ParamSpec> params;
	std::vector<std::string> paramTypeStrs;
	int variadicIdx = -1;
	int kwargsIdx = -1;
	std::vector<bool> roParam;   // per parameter: the body only reads it as `p[i]` (see roParamWalk): a call may pass the caller's list without the copy
	std::set<std::string> roCalls; // the built-ins such a body calls (the call site checks they are still the built-ins)
	std::vector<bool> refEscapes; // per `@` parameter: false = the body provably never lets the reference outlive the call (see EscWalk): callers pass the raw pointer
	std::vector<bool> paramWrites; // per parameter: the body stores to it, or passes it on to a parameter that is stored to (see demoteWrittenParams)
	bool ntThrow = false; // a `throw Type, msg` outside any try: the function is a template on NT; yf_f<true> returns with the error in __y_nt_slot instead of throwing (see NtTry)
};

// `let x: T` bookkeeping of one binding: the declared type text, the variable whose type a `let r = @x` inherited, `:=` lock
struct SpecInfo {
	std::string spec, owner;
	bool locked = false;
};

struct NativeVar {
	std::string cppType; // "" marks a name kept in current_env that shadows outer locals
	bool isRef;
	bool isConst;
	std::string cppName{}; // C++ identifier; each `let` gets its own (x_3), so a redeclaration can change type
	bool isLocked = false;	  // `let x := v` (a native int/float/bool stays that type)
	SpecInfo si{};			  // declared type of this binding (scoped like the binding itself)
	bool isParam = false;	  // a parameter: its value arrived with the const / lock flags of the argument (see __y_assign_param)
};

// one declaration (param or `let`) inside the function being transpiled
struct LocalDecl {
	enum Kind { ENV, NATIVE, VALUE, CONST } kind = ENV;
	std::string type = "?"; // "?" not known yet, "long long" / "double" / "bool", "Value" = dynamic
	bool locked = false, escapes = false, fixed = false, incDec = false, refParam = false, changed = false; // changed: a string method or `s[i] = c` changes it in place
	Expr *init = nullptr;
	std::vector<struct AssignStmt *> stores;
	std::vector<std::pair<std::string, int>> passed; // `f(x)`: x is the argument at that position of a call by name (not a method call)
};

struct CppTranspiler {
	Chunk *chunk;
	int scopeDepth = 0;
	int varCounter = 0;
	int loopIdCounter = 0;
	std::vector<std::pair<int, bool>> loopStack;
	// try statements with a finally block that are open around the statement being transpiled (innermost last):
	// return/break/continue run their finally code inline; `flag` says it already ran, so an error from it does not run it again
	struct TryCtx {
		const std::vector<Stmt *> *finallyBody;
		std::string flag;
		size_t loopDepth, switchDepth;
	};
	std::vector<TryCtx> tryStack;
	// Throws that a try in the same function catches without a C++ throw: inside a try body a statement that is just a call of an `ntThrow` function
	// (`f(x);`, `let v = f(x)`, `v += f(x)`, `return f(x)`) runs f<true>; a pending error jumps to the handler of the innermost try
	// (the handler code then sits after the try / catch, outside the C++ catch clause).
	struct NtTry { std::string label, pe, ep; int funcDepth; bool blocked; int sites; };
	std::vector<NtTry> ntTryStack;
	bool curFuncNt = false;   // the function being emitted is an ntThrow template
	int tryNest = 0;          // try statements (their blocks, catches, else, finally) open around the code being emitted in this function
	int noNt = 0;             // > 0 where statements are emitted inside a lambda (a goto cannot leave it)
	Expr *ntCand = nullptr;   // the call expression of the statement being emitted that may run as f<true>
	std::string ntNtText, ntPlainText; // that call as f<true>(args) / f(args), when transpileCall met it
	std::vector<size_t> switchLoops; // per open switch: how many loops were open around it (a `break` there leaves the switch)
	bool wrappingReturn = false;
	char lastRetKind = 'P'; // the return statement emitted last: 'T' throws, 'V' returns nothing, 'C' returns a const Value, 'P' `return EXPR;`
	void emitFinallyBlock(const std::vector<Stmt *> &body);
	std::string unwindTries(size_t keep, bool (*stop)(const TryCtx &, size_t, size_t), size_t a, size_t b);
	void wrapReturn(size_t start);
	std::string output;

	std::vector<std::unordered_map<std::string, ConstSymbol>> constScopes;
	bool currentFuncReturnsConst = false;
	bool currentFuncReturnsRef = false;
	std::string currentFuncNativeReturnType;
	std::multiset<std::string> refLoopVars; // the `@x` of the for loops around the statement being emitted
	bool currentFuncTextRet = false; // `-> str` whose C++ result is a Value: it may hand back a text somebody else holds
	Expr *currentFuncDefaultRet = nullptr; // `-> int(5)`: returned by a bare return or falling off the end

	std::unordered_map<std::string, UserFunctionInfo> userFunctions;
	std::unordered_set<std::string> reassignedFuncs; // top-level functions the program assigns to: their calls go through the variable
	int lambdaBodyDepth = 0; // > 0 while the body of a lambda / nested function is generated (it records __y_env_base)
	bool methodUsesSelf = false; // the method body being generated names `self` (FunctionObject::usesSelf: calling it on the class raises)
	bool inTopFunc = false, nestedEnvUsed = false, inSharedLam = false; // a top-level function body is being generated; its nested functions share one Env (_nenv)
	int topCode = 0;							// > 0 while a top-level statement (not a definition) is transpiled
	std::unordered_set<std::string> topDefined; // top-level functions whose definition has been passed: the VM does not hoist them
	std::unordered_map<std::string, UserFunctionInfo>::iterator findUserFn(const std::string &n) {
		auto it = userFunctions.find(n);
		if (it != userFunctions.end() && topCode > 0 && !topDefined.count(n)) return userFunctions.end(); // called before its definition: the VM's NameError
		return (it != userFunctions.end() && reassignedFuncs.count(n)) ? userFunctions.end() : it;
	}
	std::string userFunctionDecls;
	std::string userFunctionDefs;
	std::string userFunctionRegistrations;
	bool hasUserMain = false;

	std::vector<std::unordered_map<std::string, NativeVar>> nativeScopes;
	std::unordered_map<std::string, SpecInfo> topSpecs; // declared types of top-level bindings made outside every block
	// the declared type of the innermost binding of `name` (nullptr: untyped, or the binding is not typed)
	const SpecInfo *findSpec(const std::string &name) const {
		for (auto it = nativeScopes.rbegin(); it != nativeScopes.rend(); ++it) {
			auto f = it->find(name);
			if (f != it->end())
				return f->second.si.spec.empty() ? nullptr : &f->second.si;
		}
		auto t = topSpecs.find(name);
		return t == topSpecs.end() ? nullptr : &t->second;
	}
	std::string varRef(const std::string &name, const char *make = "__y_make_ref") const; // `@name`: the reference knows the declared type
	void setSpec(const std::string &name, const SpecInfo &si) {
		if (nativeScopes.empty()) topSpecs[name] = si; else nativeScopes.back()[name].si = si;
	}
	// a plain (untyped) binding of `name` in the innermost scope: hides every outer declared type
	void bindPlain(const std::string &name) {
		if (nativeScopes.empty()) topSpecs.erase(name); else nativeScopes.back()[name].si = SpecInfo{};
	}
	// a parameter: a declared collection / union / class type is checked again at every store into it, as in the VM
	template <class P> void bindParam(const P &p) {
		bindPlain(p.name);
		if (p.spec && (p.spec->base != ValueType::NOTYPE || !p.spec->isPlain()) && !p.isVariadic && !p.isKwargs)
			nativeScopes.back()[p.name].si = {p.spec->str(), "", false};
		else if (!p.spec && p.type == ValueType::FLOAT && p.mode != CopyMode::REF && !p.isVariadic && !p.isKwargs) { // `p = 3` stores 3.0, as for `let x: float`
			TypeSpec f;
			f.base = ValueType::FLOAT;
			nativeScopes.back()[p.name].si = {f.str(), "", false};
		}
	}

	CppTranspiler(Chunk *c) : chunk(c) {
		constScopes.push_back({});
	}

	const ConstSymbol *lookupConst(const std::string &name) const {
		for (auto it = constScopes.rbegin(); it != constScopes.rend(); ++it) {
			auto found = it->find(name);
			if (found != it->end())
				return found->second.cppName.empty() ? nullptr : &found->second; // "" = a non-const local shadows it
		}
		return nullptr;
	}
	void shadowConst(const std::string &name) {
		if (!constScopes.empty())
			constScopes.back()[name] = {"", ConstType::VALUE, false};
	}

	const NativeVar *lookupNativeVar(const std::string &name) const {
		for (auto it = nativeScopes.rbegin(); it != nativeScopes.rend(); ++it) {
			auto found = it->find(name);
			if (found != it->end())
				return found->second.cppType.empty() ? nullptr : &found->second;
		}
		return nullptr;
	}

	// type inference for function locals (see analyzeFunction)
	std::vector<LocalDecl> decls;
	std::unordered_map<const Stmt *, int> letDecl;
	std::unordered_map<const Expr *, int> varDecl;
	std::vector<int> paramDecl;
	void analyzeFunction(struct FuncStmt *func);
	void demoteWrittenParams(struct FuncStmt *func, struct UserFunctionInfo &info, size_t first);
	void computeRefEscapes(const std::vector<struct Stmt *> &program);
	void paramUses(struct FuncStmt *func, const struct UserFunctionInfo &info, std::vector<bool> &direct, std::vector<std::vector<std::pair<std::string, int>>> &passed);
	std::string exprType(Expr *e, bool checked);
	std::string emitNative(Expr *e, bool checked);
std::string emitNativeRaw(Expr *e, bool checked);
	// an int expression over native leaves whose + - * may overflow into a BigInt: native steps with the boxed code as the fallback (analysis.cpp)
	bool noOpt = false; // set while the fallback of such an expression is emitted
	int optBudget = 0;
	int optOpsTop(Expr *e, bool &ovf);
	int optOps(Expr *e, bool &ovf); // operator count of an optimistic int tree (leaf 0), -1 if e is not one
	bool optCompare(Expr *e);
	std::string optEmit(Expr *e, std::string &steps, int &n, std::string &decls);
	std::string optLambda(Expr *e, const char *rtype);
	bool ckInner = false; // emitNativeRaw: this node is an operand of a + - * in a checked int store (see there)
	std::string operand(Expr *e);
	// one rule for the evaluation order of the operands of a construct (see helpers.cpp)
	bool trivialOperand(Expr *e, bool strict);
	bool seqNeeded(const std::vector<Expr *> &es);
	bool actsWith(Expr *one, const std::vector<Expr *> &args);
	bool canRaise(Expr *e, bool &number);
	std::string hoistValues(const std::vector<Expr *> &es, std::vector<std::string> &codes);
	bool needsOrder(BinExpr *b);
	std::string flagArg(Expr *arg, const std::string &code);
	std::string constTextCode(Expr *e, const std::string &code);
	std::string textResult(Expr *e, const std::string &mark);

	// block EnvRestorers are emitted with a marker and dropped in finalize when the block declares nothing in current_env
	std::vector<int> envScopeStack;
	std::vector<char> envNeeded;
	std::string beginScope(const std::string &restorerVar);
	int funcDepth = 0; // > 0 inside a function or lambda body
	std::string globalDecls;
	void declConst(const std::string &type, const std::string &cppVar, const std::string &init);
	void endScope(bool hadRestorer);
	void markEnvDecl() {
		if (!envScopeStack.empty())
			envNeeded[envScopeStack.back()] = 1;
	}
	void shadowWithEnv(const std::string &name) {
		markEnvDecl();
		shadowConst(name);
		if (!nativeScopes.empty())
			nativeScopes.back()[name] = {"", false, false};
		else
			topSpecs.erase(name);
	}

	std::string getUniqueVar(const std::string &base) {
		return base + "_" + std::to_string(varCounter++);
	}

	bool posTracking = false; // the program reads an error's `.line` / `.col`: operators, calls and assignments stamp positions (see wantsPosExpr)
	void prePass(const std::vector<Stmt *> &program);
	std::string getCppType(ValueType type, CopyMode mode, bool isConst, bool isReturn, bool isRef);

	// AST Traversals
	std::string transpileExpr(Expr *e);
	std::string transpileExprRaw(Expr *e);
	std::string transpileCond(Expr *e);
	void transpileStmt(Stmt *s);
	void transpileStmtAt(Stmt *s);
	bool ntBusy = false;
	void transpileStmtRaw(Stmt *s);

	// constructs the C++ backend cannot express: "<what>" at line:col, reported by `ymm -t` before anything is built
	struct Unsupported { std::string what; int line, col; };
	std::vector<Unsupported> unsupported;
	std::string emitVMImport(ImportStmt *imp, bool local = false);
	const ImportStmt *fileImport = nullptr; // the first import of a .ymm file: the program loads it from its source when it runs
	std::function<bool(const std::string &)> isBuiltinModule; // set by ymm: is this an `import` the C++ output can do without?
	void unsupportedAt(const std::string &what, int line, int col) { unsupported.push_back({what, line, col}); }

	// Classes and objects (docs/transpiler-status.md, "Classes")
	std::string classOwner = "nullptr"; // C++ expression: the ClassObject* variable of the class being emitted
	int methodDepth = 0;					// funcDepth inside the method body; a lambda in it is deeper and has no class
	int opCounter = 0;
	bool programHasDelete = false; // a `delete` or `__destruct__` somewhere: every local lives in an Env (see __y_delete, __y_release_env)
	std::string currentFuncRetSpec, currentFuncNameForSpec; // `-> Point` of the function being transpiled
	ValueType currentFuncRetVT = ValueType::NOTYPE; // `-> list` / `-> bigint` ...: a result of another type is converted or refused (the VM's OP_RETURN)
	int retSpecDepth = -1;										  // funcDepth of that function (a lambda inside it returns for itself)
	std::string pendingLambdaEnv; // the C++ Env a nested function definition's body starts in ("": a fresh one)
	std::string pendingLambdaName; // the name a nested function definition gives its FunctionObject
	// enums of the main file defined at top level (the VM compiler's noteEnum): their public int members are compile-time constants for `switch`
	struct EnumT { std::map<std::string, long long> members; long long last = 0; bool hasLast = false, foldable = true; };
	std::map<std::string, EnumT> foldEnums;
	void noteEnumT(ClassStmt *c);
	bool switchKeyT(Expr *e, long long &out);
	bool stmtCall = false; // transpiling `o.m(...);` as a statement: its value is unused
	bool stmtIncDec = false; // transpiling `x++;` as a statement
	AccessLevel sectionAccess = AccessLevel::PUBLIC; // access of the class section the method being emitted sits in
	std::string newOp(const char *opcode, int nargs, const std::string &name, const std::string &imm, int line, int col, const std::string &spec = "");
	bool inMethod() const { return methodDepth > 0 && funcDepth == methodDepth; }
	void transpileClass(struct ClassStmt *c);
	std::string transpileMethod(const std::string &className, struct FuncStmt *f, int access, const std::vector<Stmt *> &fieldInits);
	void transpileFieldLet(struct LetStmt *let);

	// Final Assembly
	std::string finalize(const std::string &scriptName);
};

#endif
