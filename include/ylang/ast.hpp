#pragma once
#ifndef YLANG_AST_HPP
#define YLANG_AST_HPP
#include "types.hpp"
#include "lexer.hpp"
#include "errors.hpp"
#include <map>
#include <set>
#include <memory>
struct Value;
struct Stmt;
struct TypeSpec;
struct SType;	  // include/ylang/strict_types.hpp: the static type the strict checker gives an expression (null outside strict files)
struct Resolved; // what a call, method call or operator resolved to in a strict file
// plain-function name -> which parameter positions are declared `@x`; lets `f(n)` bind a reference for `f(@x)`
inline std::map<std::string, std::vector<bool>> gRefParams;
inline std::set<std::string> gTypeNames; // names read as (the first part of) a type: an import that only a type mentions is used
inline std::set<std::string> gUserDeclared; // D211: names of the functions and classes the parsed programs declare: a `%name = v` call of such a name is a call of user code, not of a built-in
struct Expr {
	ExprType type;
	int line = 0;
	int col = 0;
	const SType *sty = nullptr;	  // strict files: the static type of this expression
	const Resolved *res = nullptr; // strict files: the resolved call target / magic method
	Expr(ExprType t) : type(t) {}
	virtual ~Expr() = default;
};
struct NumberExpr : Expr {
	double val;
	bool isFloat;
	string raw;
	bool lit = false; // an operand written as a number (`x + 5`): the constant is marked so the VM can tell it from a variable (FW_LITERAL)
	uint8_t fw = 0; // a suffixed literal (`255u8`): the kind (FW_*); raw holds the digits without the suffix
	NumberExpr(double v, bool f, const string& r = "") : Expr(ExprType::NUMBER), val(v), isFloat(f), raw(r) {}
};
struct StringExpr : Expr {
	string val;
	StringExpr(const string &v) : Expr(ExprType::STRING), val(v) {}
};
struct BytesExpr : Expr { // b"...": a constant `bytes`
	string val;
	BytesExpr(const string &v) : Expr(ExprType::BYTES_LIT), val(v) {}
};
struct VarExpr : Expr {
	string name;
	Value *cachedGlobal = nullptr;
	vector<std::shared_ptr<TypeSpec>> typeArgs; // `Stack[int]` / `first[int]` (generics): the VM ignores them
	const SType *isTy = nullptr; // generics 6: the checker's type for isSpec (set when the test is checked)
	std::shared_ptr<TypeSpec> isSpec; // generics 6: the right side of `x is list[int]` (name is `list`): the whole tested type; the test checks the elements
	VarExpr(const string &n) : Expr(ExprType::VAR), name(n) {}
};
struct BinExpr : Expr {
	Expr *left, *right;
	TokenType op;
	bool unary = false; // `-x` is parsed as `0 - x`; this marks it so a class can answer with __negative__
	long long repN = 0; // strict: `[v] * N` of a list with N a constant in 1..1024 (the native backend may hold such a field as an array, a local up to 64)
	bool rowRepeat = false; // `[row] * N` for a matrix (a stack_array of stack_arrays, D191): the VM builds N separate copies of the row
	char argForm = 0; // a named call argument (op COLON with a string key): '%' for `%name = v` (the one form that always means a name), '=' for the bare `name = v`, ':' for `name: v`
	bool bar = false; // `|` / `&` / `^` (not the words): on two sets union / intersection / symmetric difference; a set on the left with a non-set right is a TypeError, otherwise `or` / `and` / `xor`
	BinExpr(Expr *l, Expr *r, TokenType o)
		 : Expr(ExprType::BINARY), left(l), right(r), op(o) {}
};
struct IncDecExpr : Expr {
	Expr *expr;
	bool isIncrement;
	bool isPrefix;
	IncDecExpr(Expr *e, bool isInc, bool isPref)
		 : Expr(ExprType::INC_DEC), expr(e), isIncrement(isInc), isPrefix(isPref) {}
};
// `*xs` / `**d` as a call argument: expands the elements / the key-value pairs into the call
struct SpreadExpr : Expr {
	Expr *expr;
	bool isDict;
	SpreadExpr(Expr *e, bool d) : Expr(ExprType::SPREAD), expr(e), isDict(d) {}
};
// print, println and their stderr twins eprint, eprintln: the built-ins that take any values and show them
inline bool isPrintFn(const std::string &n) { return n == "println" || n == "print" || n == "eprintln" || n == "eprint"; }
struct CallExpr : Expr {
	string name;
	vector<Expr *> args;
	vector<CopyMode> modes;
	Value *cachedFunc = nullptr;
	vector<std::shared_ptr<TypeSpec>> typeArgs; // `first[int](xs)`, `Stack[int]()`: explicit type arguments (the VM ignores them)
	Expr *callee = nullptr; // a call on an expression (fns[0](x), (lambda)(x), f(x)(y)); name is empty then
	std::shared_ptr<TypeSpec> nativeSpec; // `bitset[N]()` / `ordered_map[K, V]()` (D187): the written type; the call is of NativeBitSet / NativeOrderedMap for the VM
	string nativeTag; // D191, set by the strict checker. `typeof(x)` of a native container: its name ("stack_array", "span", "bitset", "ordered_map"), the VM answers it. `stack_array[T, N](list)`: the written type, for the error text
	CallExpr *spawnInner = nullptr; // `spawn f(x)`: the plain call the strict checker resolved (the native backend emits it inside the task)
	CallExpr(const string &n, const vector<Expr *> &a, vector<CopyMode> &m)
		 : Expr(ExprType::CALL), name(n), args(a), modes(m) {}
};
struct BoolExpr : Expr {
	bool value;
	BoolExpr(bool v) : Expr(ExprType::BOOL), value(v) {}
};
struct OwnershipExpr : Expr {
	CopyMode mode;
	Expr *expr;
	OwnershipExpr(CopyMode m, Expr *e)
		 : Expr(ExprType::OWNERSHIP), mode(m), expr(e) {}
};
struct TernaryExpr : Expr {
	Expr *condition;
	Expr *trueBranch;
	Expr *falseBranch;
	TernaryExpr(Expr *condition, Expr *trueBranch, Expr *falseBranch)
		 : Expr(ExprType::TERNARY),
			condition(condition),
			trueBranch(trueBranch),
			falseBranch(falseBranch) {}
};
// `return e` can hand out a field's own string: a field read, also as a branch of a ternary or an operand of and / or
inline bool mayBeField(const Expr *e) {
	if (e->type == ExprType::TERNARY)
		return mayBeField(static_cast<const TernaryExpr *>(e)->trueBranch) || mayBeField(static_cast<const TernaryExpr *>(e)->falseBranch);
	if (e->type == ExprType::BINARY) {
		auto *b = static_cast<const BinExpr *>(e);
		return (b->op == TokenType::OR || b->op == TokenType::AND) && (mayBeField(b->left) || mayBeField(b->right));
	}
	return e->type == ExprType::GET;
}
struct FStringExpr : Expr {
	vector<Expr *> parts;
	FStringExpr(vector<Expr *> p) : Expr(ExprType::FSTRING), parts(p) {}
};
// a further `for v in it` (var non-empty) or `if cond` (var empty) of a comprehension, after the first for/if
struct CompClause {
	string var;
	Expr *iterable = nullptr;
	Expr *cond = nullptr;
};
struct CompExpr : Expr {
	Expr *expression;
	Expr *valueExpr;
	string varName;
	Expr *iterable;
	Expr *filter;
	TokenType typeToken;
	vector<const SType *> varStys; // strict files: types of the loop variables (first clause, then `rest` in order)
	vector<CompClause> rest; // clauses after `for varName in iterable [if filter]`, in source order
	CompExpr(Expr *e, Expr *v, string n, Expr *i, Expr *f, TokenType t)
		 : Expr(ExprType::COMPREHENSION),
			expression(e),
			valueExpr(v),
			varName(n),
			iterable(i),
			filter(f),
			typeToken(t) {}
};
struct ListExpr : Expr {
	vector<Expr *> elements;
	ListExpr(vector<Expr *> e) : Expr(ExprType::LIST), elements(e) {}
};
struct IndexExpr : Expr {
	Expr *base;
	Expr *index;
	IndexExpr(Expr *b, Expr *i) : Expr(ExprType::INDEX), base(b), index(i) {}
};
struct MethodCallExpr : Expr {
	Expr *object;
	string method;
	vector<Expr *> args;
	vector<std::shared_ptr<TypeSpec>> typeArgs; // `s.map[str](f)`: explicit type arguments of a generic method (the VM ignores them)
	CallExpr *spawnInner = nullptr; // `Thread.start(f, x)`: the plain call the strict checker resolved (the native backend emits it inside the thread)
	MethodCallExpr(Expr *o, const string &m, const vector<Expr *> &a)
		 : Expr(ExprType::METHOD_CALL), object(o), method(m), args(a) {}
};
struct VectorExpr : Expr {
	vector<Expr *> elements;
	VectorExpr(const vector<Expr *> &e) : Expr(ExprType::VECTOR), elements(e) {}
};
struct Chunk;
// A declared type: `int(1)`, `list()[int(), string()]`, `int()|@const list()[@string()]`.
// alts non-empty: a union (base unused). args: list/set/vector element types (any of them),
// tuple positional types, dict key and value. defaults: what was inside the ().
struct TypeSpec {
	ValueType base = ValueType::NOTYPE; // NOTYPE: any value
	uint8_t fw = 0;										// base is FIXED: which kind (FW_*, fixed.hpp)
	bool isRef = false;   // param: binds by reference; element: must be a reference
	bool isConst = false; // param/variable: bound as const
	vector<Expr *> defaults;
	vector<std::shared_ptr<TypeSpec>> args;
	vector<std::shared_ptr<TypeSpec>> alts;
	string className; // base is INSTANCE: only instances of this class (or a subclass) fit; base is CLASS (`class[Shape]`): only that class or a subclass
	bool isJson = false; // `json` (2026-12-19): alts are None, bool, int, bigint, float, str, list, dict (all the VM checks); the strict checker knows the type
	bool fromTvar = false; // an instance's parameter written `T`: the bound type came from a type parameter (generics 3: the VM keeps an int in it, the checker converts at the call)
	bool nsQual = false; // a class written through its namespace (`m.Stack[int]`): the parser drops the `m.`, the checker needs to know it was there (a bare `Stack` is refused after `import "m.ymm"`)
	bool strictTvar = false; // `tvar` written in a #mode=strict file: the checker enforces T, so a field of type T is not locked to the type of its first value (`Box(None)` then `b.value = 5`)
	string tvar;			// a type parameter of the enclosing generic declaration (base is NOTYPE: the VM does not check it)
	std::shared_ptr<TypeSpec> tbound; // generics 2: the constraint of that type parameter (`[T: int | float]`), checker only
	struct HasMethod { string name; vector<std::shared_ptr<TypeSpec>> params; std::shared_ptr<TypeSpec> ret; }; // generics 6: `has size() -> int`
	vector<HasMethod> hasMethods; // generics 6: the methods (with signatures) a constraint requires; their names are also in `has`
	vector<std::shared_ptr<TypeSpec>> excluded; // generics 7: `[T: not int]`, `[T: Number and not float]`: the types a type argument may not be (a constraint spec only, checker only)
	string alias; // generics 7: the name of the `define type` this spec was written as (messages show it with its meaning)
	vector<string> has;	 // generics 4: `[T: has __plus__ and __less__]`: the operator methods a type argument must support (a constraint spec only, checker only)
	vector<std::shared_ptr<TypeSpec>> typeArgs; // base is INSTANCE: `Stack[int]` (the VM checks only the class)
	bool variadic = false; // `tuple[int, ...]`: any length, every element fits args[0]
	// strict native containers (D187, docs/native-types.md): `stack_array[T, N]` / `span[T]` / `bitset[N]` / `ordered_map[K, V]`. base is LIST (stack_array, span, bitset) or DICT (ordered_map), so the VM runs them as the plain
	// container; the checker reads nativeKind (and sizeExpr: the written N, folded by the checker). Not stored in .ymc/.yb, except that a matrix stays one (storeText).
	string nativeKind;
	Expr *sizeExpr = nullptr;
	// `function[(int, str) -> int]` (strict files): the signature of a function value. The VM ignores it (a plain `function`).
	bool hasSig = false;
	bool warnPlain = false; // a typed `let` of a fixed-width type whose value is not a literal: a plain int or float stored in it warns (ruling 14, 2026-12-14); not stored in .ymc/.yb
	vector<std::shared_ptr<TypeSpec>> fnParams;
	std::shared_ptr<TypeSpec> fnRet;
	bool isPlain() const { return alts.empty() && args.empty() && className.empty() && !hasSig && fw == 0 && tvar.empty() && typeArgs.empty(); } // fits the old single ValueType (+ @/const flags)
	bool hasRef() const;
	bool viaTvar() const { // generics 4: the type (anywhere inside it) came from a type parameter of an instance
		if (fromTvar) return true;
		for (auto &a : args) if (a && a->viaTvar()) return true;
		for (auto &a : alts) if (a && a->viaTvar()) return true;
		for (auto &a : typeArgs) if (a && a->viaTvar()) return true;
		return false;
	}
	string str() const; // canonical text, parsed back when loading .ymc/.yb
	bool isMatrix() const { return nativeKind == "stack_array" && !args.empty() && args[0]->nativeKind == "stack_array"; } // D191: a copy of the list copies its rows
	string storeText() const { return isMatrix() ? "stack_array[" + (args[0]->isMatrix() ? args[0]->storeText() : "stack_array[" + args[0]->args[0]->str() + "]") + "]" : str(); } // the text in .ymc/.yb: a matrix stays one (messages say list[list[T]])
};
std::shared_ptr<TypeSpec> parseTypeSpecText(const string &text);
const char *typeName(ValueType t);
struct ParamSpec {
	string name;
	CopyMode mode = CopyMode::SHALLOW;
	ValueType type;
	Expr *defaultValue = nullptr;
	Chunk *defaultChunk = nullptr;
	bool isConst;
	bool isVariadic = false;
	bool isKwargs = false;
	std::shared_ptr<TypeSpec> spec = nullptr; // only for annotations a single ValueType can't express
	int line = 0, col = 0; // where the name is written (strict mode points here)
	bool written = false;  // `: T` was written (spec/type alone cannot tell `x` from `x: NoType`)
	const SType *sty = nullptr; // strict files: the parameter's static type
	bool viaTvar = false; // generics 3: an instance parameter written `T` (see TypeSpec::fromTvar)
	bool readOnly = false; // the compiler proved that the body only reads a collection given to this parameter (src/readonly_param.hpp): the call skips the copy
};
// `function<<@a, $b, c, *>>(...)`: what a lambda or nested function takes from the scope that creates it, when it is created
struct CaptureSpec {
	string name; // empty for `*`
	CopyMode mode = CopyMode::SHALLOW; // REF `@`, DEEP `$`, plain: shallow copy
	bool wildcard = false; // `*`, `@*`, `$*`: every name the body uses from the enclosing and global scope
	bool isConst = false; // `@const a`: a reference the closure may read (it sees later changes) but never write
	int line = 0, col = 0;
};
struct LambdaExpr : Expr {
	vector<CaptureSpec> captures;
	bool hasCaptures = false; // a capture list was written (it may be empty: `<<>>`)
	bool captureTemplate = false; // set by the compiler: compile as the plain function value, the captures are bound by the caller
	vector<ParamSpec> params;
	ValueType returnType;
	vector<Expr *> defaultRetArgs;
	bool returnsConst;
	bool returnsRef = false;
	vector<Stmt *> body;
	bool isCached;
	std::shared_ptr<TypeSpec> returnSpec = nullptr;
	bool retWritten = false; // `-> T` was written
	bool spawnBody = false; // the body of `spawn<<...>>: {}` that returns a value: strict files infer its result type
	const SType *retSty = nullptr; // strict files: static result type
	LambdaExpr(const vector<ParamSpec> &p, ValueType rt, vector<Expr *> dra,
		bool rc, const vector<Stmt *> &b, bool cached, bool rr = false)
		 : Expr(ExprType::LAMBDA),
			params(p),
			returnType(rt),
			defaultRetArgs(dra),
			returnsConst(rc),
			returnsRef(rr),
			body(b),
			isCached(cached) {}
};
struct RangeExpr : Expr {
	Expr *start;
	Expr *end;
	Expr *step;
	bool startInclusive;
	bool endInclusive;
	RangeExpr(Expr *s, Expr *e, Expr *st, bool si, bool ei)
		 : Expr(ExprType::RANGE),
			start(s),
			end(e),
			step(st),
			startInclusive(si),
			endInclusive(ei) {}
};
struct SetExpr : Expr {
	vector<Expr *> elements;
	SetExpr(const vector<Expr *> &e) : Expr(ExprType::SET), elements(e) {}
};
struct TupleExpr : Expr {
	vector<Expr *> elements;
	TupleExpr(vector<Expr *> e) : Expr(ExprType::TUPLE), elements(e) {}
};
struct DictExpr : Expr {
	vector<std::pair<Expr *, Expr *>> items;
	DictExpr(const vector<std::pair<Expr *, Expr *>> &i)
		 : Expr(ExprType::DICT), items(i) {}
};
struct SliceExpr : Expr {
	Expr *start = nullptr;
	Expr *end = nullptr;
	Expr *step = nullptr;
	SliceExpr(Expr *s, Expr *e, Expr *p)
		 : Expr(ExprType::SLICE), start(s), end(e), step(p) {}
};
struct OmitExpr : Expr {
	OmitExpr(int /*l*/, int /*c*/) : Expr(ExprType::OMIT_MARKER_EXPR) {}
};
struct GetExpr : Expr {
	Expr *object;
	string name;
	GetExpr(Expr *object, string name)
		 : Expr(ExprType::GET), object(object), name(name) {}
};
struct Stmt {
	StmtType type;
	int line = 0;
	int col = 0;
	Stmt(StmtType t) : type(t) {}
	virtual ~Stmt() = default;
};
struct BreakStmt : Stmt {
	BreakStmt() : Stmt(StmtType::BREAK) {}
};
struct ContinueStmt : Stmt {
	ContinueStmt() : Stmt(StmtType::CONTINUE) {}
};
struct SkipStmt : Stmt {
	Expr *count;
	SkipStmt(Expr *c) : Stmt(StmtType::SKIP), count(c) {}
};
struct WhileStmt : Stmt {
	Expr *condition;
	vector<Stmt *> body;
	WhileStmt(Expr *c, vector<Stmt *> b)
		 : Stmt(StmtType::WHILE), condition(c), body(b) {}
};
struct DoWhileStmt : Stmt {
	vector<Stmt *> body;
	Expr *condition;
	DoWhileStmt(vector<Stmt *> b, Expr *c)
		 : Stmt(StmtType::DO_WHILE), body(b), condition(c) {}
};
struct ForStmt : Stmt {
	vector<Stmt *> inits;
	Expr *condition;
	vector<Stmt *> steps;
	vector<Stmt *> body;
	ForStmt(vector<Stmt *> i, Expr *c, vector<Stmt *> s, vector<Stmt *> b)
		 : Stmt(StmtType::FOR), inits(i), condition(c), steps(s), body(b) {}
};
struct ForEachStmt : Stmt {
	vector<string> loopVars;
	vector<bool> isRef, isConst; // `for @const v in l`: per loop variable; default is a copy
	vector<const SType *> varStys; // strict files: static type of each loop variable
	vector<Expr *> collections;
	vector<Stmt *> body;
	ForEachStmt(vector<string> vars, vector<Expr *> cols, vector<Stmt *> b)
		 : Stmt(StmtType::FOR_EACH), loopVars(vars), collections(cols), body(b) {}
};
struct LetStmt : Stmt {
	string name;
	Expr *value;
	bool isConst;
	bool isLocked;
	AccessLevel access;
	bool isAcyclic = false; // `let acyclic self.f: C | None`: no circle is ever built through this field (the native cycle warning skips it)
	bool isWeak = false; // `let weak self.f: C | None`: the field does not keep its object alive and reads None once the object is gone
	bool accessExplicit = false; // `let public/private/protected ...`: wins over the class section the let sits in
	std::shared_ptr<TypeSpec> spec = nullptr; // `let x: T = v`: every value x holds must match T
	int eqLine = 0, eqCol = 0; // position of the `=` of `let x = v` (0: none)
	bool asNarrow = false; // `if v is int as n:`: n is bound by the test (value: v, @v or $v); first statement of the block
	const SType *sty = nullptr; // strict files: the declared or inferred type of the variable
	bool strict = false; // set by the checker of a strict file (the linter types plain files too)
	LetStmt(const string &n, Expr *v, bool c, bool l, AccessLevel a)
		 : Stmt(StmtType::LET), name(n), value(v), isConst(c), isLocked(l), access(a) {}
};
struct AssignStmt : Stmt {
	Expr *target;
	TokenType op;
	Expr *value;
	bool lockType = false; // `a.x := v`: the field keeps the type of v
	AssignStmt(Expr *n, TokenType o, Expr *v)
		 : Stmt(StmtType::ASSIGN), target(n), op(o), value(v) {}
};
struct ReturnStmt : Stmt {
	Expr *value;
	ReturnStmt(Expr *v) : Stmt(StmtType::RETURN), value(v) {}
};
// the tokens of a generic declaration: an instance is made by parsing them again with the type parameters bound (src/parser.cpp)
// generics 7: `define type Table[V] = dict[str, list[V]]`: the tokens of the right side, parsed again at every use (src/parser.cpp)
struct AliasDef {
	vector<string> params;
	vector<Token> body; // one line, no END token
	string module;		  // the file it came from (empty: this one)
	bool priv = false;  // in a `#private:` part of a module
	int line = 0, col = 0;
};
struct GenericSrc {
	vector<Token> tokens;
	std::set<string> classNames, genericNames;
	std::map<string, AliasDef> aliasDefs;
	std::set<string> constraintOnly;
	std::map<string, std::shared_ptr<TypeSpec>> constraintDefs; // `#constraint Num = has __plus__` of the file: an instance parses `[T: Num]` again
};
struct FuncStmt : Stmt {
	vector<string> typeParams; // `define function first[T](...)`: non-empty = generic (the VM erases them)
	vector<std::shared_ptr<TypeSpec>> typeBounds; // per type parameter: its constraint (`[T: int | float]`) or null
	vector<std::shared_ptr<TypeSpec>> typeDefaults; // per type parameter: its default type argument (`[K, V = int]`) or null
	std::shared_ptr<GenericSrc> gsrc;
	string genericOrigin; // an instance made from a generic: the name the program wrote
	string genericFile;	 // and the import that brought the generic (empty: a generic of the same file)
	vector<CaptureSpec> captures;
	bool hasCaptures = false;
	string name;
	vector<ParamSpec> params;
	vector<Expr *> defaultRetArgs;
	vector<Stmt *> body;
	ValueType returnType = ValueType::NOTYPE;
	bool returnsConst;
	bool returnsRef = false;
	bool isCached;
	std::shared_ptr<TypeSpec> returnSpec = nullptr;
	bool retWritten = false; // `-> T` was written
	string ffiKey;			 // a function an extern block declared (FFI): its declaration, see include/ylang/ffi.hpp; the body is the generated call
	int nameLine = 0, nameCol = 0;
	const SType *retSty = nullptr; // strict files: static result type
	const SType *sty = nullptr;	  // strict files: the function type (function[(params) -> result])
	FuncStmt(const string &n, const vector<ParamSpec> &p, vector<Expr *> dra,
		const vector<Stmt *> &b, ValueType rt, bool rc, bool cached, bool rr = false)
		 : Stmt(StmtType::FUNC),
			name(n),
			params(p),
			defaultRetArgs(dra),
			body(b),
			returnType(rt),
			returnsConst(rc),
			returnsRef(rr),
			isCached(cached) {}
};
struct IfStmt : Stmt {
	Expr *condition;
	vector<Stmt *> body;
	vector<std::pair<Expr *, vector<Stmt *>>> elifs;
	vector<Stmt *> elseBody;
	IfStmt(Expr *cond, vector<Stmt *> b,
		vector<std::pair<Expr *, vector<Stmt *>>> eib, vector<Stmt *> eb = {})
		 : Stmt(StmtType::IF),
			condition(cond),
			body(b),
			elifs(eib),
			elseBody(eb) {}
};
struct ElifStmt : IfStmt {};
struct Case {
	Expr *value;
	vector<Stmt *> body;
};
struct SwitchStmt : Stmt {
	Expr *target;
	vector<Case> cases;
	vector<Stmt *> defaultBody;
	SwitchStmt(Expr *t, const vector<Case> &c, const vector<Stmt *> &d)
		 : Stmt(StmtType::SWITCH), target(t), cases(c), defaultBody(d) {}
};
struct ExprStmt : Stmt {
	Expr *expr;
	ExprStmt(Expr *e) : Stmt(StmtType::EXPR), expr(e) {}
};
struct AssertStmt : Stmt {
	Expr *condition;
	Expr *message;
	AssertStmt(Expr *condition, Expr *message = nullptr)
		 : Stmt(StmtType::ASSERT), condition(condition), message(message) {}
};
struct CatchBlock {
	vector<string> types;
	vector<Stmt *> body;
	string binding; // `catch ValueError as e`: the local that holds the caught error
	int line = 0, col = 0;
	const SType *sty = nullptr; // strict files: static type of the binding
};
struct TryStmt : Stmt {
	vector<Stmt *> tryBlock;
	vector<CatchBlock> catches;
	vector<Stmt *> elseBlock;
	vector<Stmt *> finallyBlock;
	TryStmt(const vector<Stmt *> &t, const vector<CatchBlock> &c,
		const vector<Stmt *> &e, const vector<Stmt *> &f)
		 : Stmt(StmtType::TRY),
			tryBlock(t),
			catches(c),
			elseBlock(e),
			finallyBlock(f) {}
};
struct ThrowStmt : Stmt {
	string errorType; // "" for `throw expr`: message is then the error instance itself
	Expr *message;
	ThrowStmt(string errorType, Expr *message)
		 : Stmt(StmtType::THROW), errorType(errorType), message(message) {}
};
struct ImportStmt : Stmt {
	string libName;
	vector<string> symbols;
	ImportStmt(string lib, vector<string> syms)
		 : Stmt(StmtType::IMPORT), libName(lib), symbols(syms) {}
};
struct MultiLetStmt : Stmt {
	vector<string> names;
	vector<Expr *> values;
	vector<bool> isConsts;
	bool isLocked;
	vector<AccessLevel> accesses;
	vector<std::shared_ptr<TypeSpec>> specs; // per name; nullptr = untyped
	bool unpack = false; // `let a, b = f()`: one value unpacked at run time (values is padded with nullptr)
	int eqLine = 0, eqCol = 0; // position of the `=` (0: none)
	vector<const SType *> stys; // strict files: the type of each name
	bool strict = false; // as LetStmt::strict
	MultiLetStmt(const vector<string> &n, const vector<Expr *> &v,
		const vector<bool> &c, bool l, vector<AccessLevel> a)
		 : Stmt(StmtType::MULTI_LET),
			names(n),
			values(v),
			isConsts(c),
			isLocked(l),
			accesses(a) {}
};
struct MultiAssignStmt : Stmt {
	vector<Expr *> targets;
	vector<Expr *> values;
	bool unpack = false; // `a, b = f()`: one value unpacked at run time
	MultiAssignStmt(const vector<Expr *> &t, const vector<Expr *> &v)
		 : Stmt(StmtType::MULTI_ASSIGN), targets(t), values(v) {}
};
struct ClassStmt : Stmt {
	string name;
	vector<string> typeParams; // `define class Stack[T]`
	vector<std::shared_ptr<TypeSpec>> typeBounds;
	vector<std::shared_ptr<TypeSpec>> typeDefaults; // `class Map[K, V = int]`
	std::shared_ptr<GenericSrc> gsrc;
	string genericOrigin;
	string genericFile;
	vector<std::pair<string, int>> erasedMethods; // generics 4: the generic methods an emitted instance does not carry (name, access 0 public / 1 private / 2 protected): reflection lists them like the VM
	vector<string> parents;
	vector<vector<std::shared_ptr<TypeSpec>>> parentArgs; // per parent: `inherits Base[int]` (empty when none)
	vector<Stmt *> publicBody;
	vector<Stmt *> privateBody;
	vector<Stmt *> protectedBody;
	string ffiKey; // a class an `extern struct` declared: the struct key (include/ylang/ffi.hpp)
	ClassStmt(string n, const vector<string> &p, const vector<Stmt *> &pub,
		const vector<Stmt *> &priv, const vector<Stmt *> &prot)
		 : Stmt(StmtType::CLASS),
			name(n),
			parents(p),
			publicBody(pub),
			privateBody(priv),
			protectedBody(prot) {}
};
struct DeleteStmt : Stmt {
	Expr *target;
	DeleteStmt(Expr *t) : Stmt(StmtType::DELETE), target(t) {}
};
// -------------------- PARSER --------------------

#endif // YLANG_AST_HPP
