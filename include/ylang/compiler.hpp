#pragma once
#ifndef YLANG_COMPILER_HPP
#define YLANG_COMPILER_HPP
#include "objects.hpp"
#include <set>
struct ByteCodeCompiler {
#define DEBUG_TRACE_EXECUTION

	// ByteCodeCompiler logic
	bool isCTLE = false;
	void giveUpOnEndlessLoop(Expr *cond);
	bool tryEvaluateCompileTimeLoop(Stmt *s);
	Chunk *chunk;
	vector<LoopContext> loopStack;
	// open try statements (innermost last): break/continue/return that leave one must pop its handlers and run its finally block first
	struct TryCtx {
		const vector<Stmt *> *finallyBody; // null: no finally
		int handlers;                      // OP_TRY_ENTER handlers of this statement active at the current point
		int loopDepth;                     // loopStack.size() when the try statement began
		int localsAtEntry;
	};
	vector<TryCtx> tryStack;
	int emitTryUnwind(int minLoopDepth, int line, int col, bool valueOnTop = false);
	void compileTry(TryStmt *t);
	struct ShieldCtx { // a finally block or a `catch CancelledError` body around the current point, in a program that spawns
		int slot;      // the hidden local that holds the state before it
		int tries;     // tryStack.size() and loopStack.size() where it begins
		int loopDepth;
	};
	vector<ShieldCtx> shields;
	bool shieldBegin(int line);
	void shieldEnd(int line, bool begun);
	void emitShieldEnd(int slot, int line);
#ifndef YLANG_HOST_TABLE // the compiler is not for libraries
	void pushTemp() { addLocal(""); }       // a value an enclosing expression keeps on the stack: keeps local slot numbers right
#endif
	void popTemps(int n) { while (n-- > 0 && !locals.empty()) locals.pop_back(); }
	void compileCompoundLogical(TokenType op, Expr *value, int line, int col); // `a &= v`; the current value of a is on the stack
	void compileSpreadArgs(const vector<Expr *> &args, int line, int col);
	void emitIncLocal(int slot, int line, int col);
	bool compileSpecDefault(const TypeSpec *spec, int line, int col);
	vector<Local> locals;
	int scopeDepth = 0;
	bool isReplMode = false;
	Interpreter *interp = nullptr;
	bool isCompileOnly = false;
	bool returnsRef = false;
	// set by the parser at the first `spawn` of the process: `return` / `break` / `continue` then mark the early exit (OP_BREAK .. OP_CONTINUE) so task handles cancel their tasks
	static inline bool programSpawns = false;
	bool usedSelf = false; // the body being compiled names `self` (a function that needs an instance)
	bool returnsConst = false;
	// Values of the globals seen so far. The compiler of a function body reads the table of the compiler that made it; the first change copies it.
	struct KnownGlobals {
		std::map<string, Value> vars;
		std::shared_ptr<struct Env> env; // vars as the globals of a compile-time call, made by the first one
	};
	std::shared_ptr<KnownGlobals> knownGlobals = std::make_shared<KnownGlobals>();
	std::set<string> unbuilt; // functions being compiled right now: known names without a value
	const Value *knownGlobal(const string &name) const; // nullptr: not known; NoType: not built yet
	KnownGlobals &ownGlobals();
	void setKnownGlobal(const string &name, const Value &v);
	// An enum class defined earlier at the top level of this file: the values of its public int members, so
	// `case Color.RED:` can be a jump-table key. foldable=false: some member is not a plain constant, so no member is trusted.
	struct EnumInfo {
		bool foldable = false;
		std::map<string, long long> members;
		bool hasLast = false; // `last`: the newest int member (an unnumbered member is last + 1)
		long long last = 0;
	};
	std::shared_ptr<std::map<string, EnumInfo>> knownEnums; // copy-on-write: a function's compiler keeps the table as it was when the function began (null: none)
	bool inFunction = false; // compiling a function body: a class defined here is not a top-level name
	// nested functions are local to the function that defines them (and to the functions nested in it): name -> the global key the
	// definition is stored under ("inner@outer#3"), a name no program can type. Set for each function body, empty at the top level.
	std::map<string, string> nestedAlias;
	void noteEnum(ClassStmt *c);
	bool switchKey(Expr *e, long long &out); // a case value the compiler knows as an int, for OP_SWITCH_TABLE
	// names the program assigns to (`greet = shout`): calls to a function of such a name are never folded at compile time
	std::set<string> noFold;
	// closures (`function<<@a, c, *>>(...)`): names a function body reads or writes that are not its own locals (filled while compiling a probe copy of the body)
	std::set<string> *freeNames = nullptr;
	std::set<string> globalLets; // top-level `let` names compiled so far: what `*` may capture from the global scope
	vector<CaptureSpec> resolveCaptures(const vector<CaptureSpec> &caps, const vector<ParamSpec> &params, const vector<Stmt *> &body, int line, int col);
	void emitClosureBind(const vector<CaptureSpec> &resolved, int line, int col); // the function value is on the stack: bind the captures to a copy of it
	vector<CaptureSpec> lastCaptures; // the resolved captures of the function emitFunction just emitted
	void scanAssignments(const vector<Stmt *> &stmts);
	std::map<string, std::shared_ptr<TypeSpec>> globalSpecs; // `let g: T` at the top level
	void emitTypeCheck(const std::shared_ptr<TypeSpec> &spec, const string &name, int line, int col);
	void emitVarRef(const string &name, int line, int col); // `@name`: the reference knows the variable's declared type
	std::shared_ptr<TypeSpec> specOf(const string &name); // declared type of a visible variable, or nullptr
	bool isStaticNumeric(Expr *e);
	AccessLevel sectionAccess = AccessLevel::PUBLIC; // the #public/#protected/#private section the method being compiled sits in

	// exact integer from the literal text; n->val is a double and loses precision above 2^53
	static Value numberLiteralValue(NumberExpr *n);
	void markLiteralOperand(Expr *e);
	void checkSignMix(BinExpr *b);
	ValueType tryExtractType(Expr *e);
	ByteCodeCompiler(Chunk *c);
	int resolveLocal(string name);
	void addLocal(string name);
	void beginScope();
	void endScope(int line, int col);
	void compile(Expr *e);
	const Expr *markedTask = nullptr; // the spawn that is being compiled inside its `__task_result(...)`
	bool markTaskResult(Expr *e);
	void compileBinary(BinExpr *b);
	bool rewriteNamedBuiltin(vector<Expr *> &args, vector<CopyMode> *modes, const string &scope, const string &name, int line, int col, string *failKind, string *failMsg); // D211: `%name = v` of a built-in function or module function -> the positional call
	void compileLogical(BinExpr *l);
	void emitByte(OpCode op, int line, int col);
	void emitConstant(Value v, int line, int col);
	int emitJump(OpCode instruction, int line, int col);
	void patchJump(int offset);
	void compileWithMode(Expr *expr, int line, int col);
	void compileStmt(Stmt *s);
	void emitIdentifier(OpCode op, const string &name, int line, int col);
	void emitWidePrefix(int index, int line, int col); // OP_WIDE + the high byte when a name constant index needs more than one byte
	void emitLoop(int loopStart, int line, int col);
	void emitFunction(FuncStmt *f, bool isMethod = false, const vector<Stmt *> &fieldInits = {});
	bool tryExtractConstant(Expr *e, Value &outVal);
	bool constMembershipLiteral(Expr *e, Value &out); // D149
};
// 1. Detect the Compiler
// clang refuses `goto *table[..]` that leaves the scope of a local with a destructor (the VM loop does that in places), so it uses the switch loop
#if defined(__GNUC__) && !defined(__clang__) && !defined(YLANG_NO_COMPUTED_GOTOS)
#define USE_COMPUTED_GOTOS
#endif
#ifdef VM_DEBUG_MODE
#define RUN_DEBUGGER()                                                                  \
	do {                                                                                 \
		Chunk *currentChunk = frame->function ? frame->function->chunk : &chunk;          \
		int currentOffset = (int)(ip - currentChunk->code.data());                        \
		std::cout << "LINE: " << std::left << std::setw(4) << line << " | ";              \
		std::cout << std::left << std::setw(18) << OpCodeToString((OpCode) * ip) << " | " \
					 << PrintStackForDebug(stack) << "\n";                                   \
		std::cout << "Stack Size: " << stack.size() << "\n";                              \
	} while (false)
#else
#define RUN_DEBUGGER() \
	do {                \
	} while (false)
#endif
// 2. Define the cross-platform OpCode label
#ifdef USE_COMPUTED_GOTOS
#define OP(name) TARGET_##name
#else
#define OP(name) case OpCode::name
#endif

// 3. Define the jump mechanism!
#ifdef USE_COMPUTED_GOTOS
// currentChunk changes only with the frame (calls, returns, catches); the GC runs at loop back-edges and calls
#ifdef YLANG_OPSTATS
// dynamic opcode-pair counter (build with -DYLANG_OPSTATS): printed to stderr at exit
void opStatHit(unsigned op);
#define OPSTAT_HIT() opStatHit(*ip)
#else
#define OPSTAT_HIT() ((void)0)
#endif
#define DISPATCH()                                                      \
	do {                                                                 \
		RUN_DEBUGGER();                                                   \
		OPSTAT_HIT();                                                     \
		instrStart = ip;                                                  \
		instruction = static_cast<OpCode>(*ip++);                         \
		goto *dispatch_table[static_cast<size_t>(instruction)];           \
	} while (false)
// for an early exit from a block that still holds a Value / string / vector: a computed goto would skip its destructor and leak it
#define DISPATCH_SCOPED() goto dispatch_scoped
#else
#define DISPATCH() goto loop_start
#define DISPATCH_SCOPED() goto loop_start
#endif
// Helper: Attempts to synchronously execute a native dunder method.
// Returns a pair: <bool found, Value result>
std::pair<bool, Value> tryCastDunder(Value v, const std::string &dunderName, int l, int c, std::shared_ptr<Env> globals, std::function<Value(MethodCallExpr *)> methodResolver, std::function<void(std::string, std::vector<std::string>, std::shared_ptr<Env>)> importResolver);

#endif // YLANG_COMPILER_HPP
