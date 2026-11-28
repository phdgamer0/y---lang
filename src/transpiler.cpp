#include <climits>
#include <set>
#include <map>
#include "ylang/transpiler.hpp"
#include "lexer.hpp"
#include "ylang/compiler.hpp"
#include <functional>
#include <iostream>

using namespace std;

// a C++ string literal with the same bytes as s
static std::string cppStr(const std::string &s) {
	std::string out = "\"";
	for (unsigned char c : s) {
		if (c == '"' || c == '\\')
			out += '\\', out += (char)c;
		else if (c == '\n')
			out += "\\n";
		else if (c == '\r')
			out += "\\r";
		else if (c == '\t')
			out += "\\t";
		else if (c == '?') // "??/" would be a trigraph under -std=c++17
			out += "\\?";
		else if (c < 0x20 || c >= 0x7f) {
			char buf[8];
			snprintf(buf, sizeof buf, "\\%03o", c);
			out += buf;
		} else
			out += (char)c;
	}
	if (s.find('\0') != std::string::npos) // a C literal would end at the NUL
		return "std::string(" + out + "\", " + std::to_string(s.size()) + ")";
	return out + "\"";
}

static std::string serializeValue(const Value &val) {
	switch (val.type) {
	case ValueType::INT:
		return "Value::Int(" + std::to_string(val.asInt()) + "LL)";
	case ValueType::FLOAT:
		return "Value::Float(" + std::to_string(val.fVal) + ")";
	case ValueType::BOOL:
		return "Value::Bool(" + std::string(val.isTruthy() ? "true" : "false") + ")";
	case ValueType::STRING:
		return "Value::String(" + cppStr(val.asString()) + ")";
	case ValueType::NONE:
		return "Value::None()";
	case ValueType::LIST: {
		auto *l = static_cast<ListObject *>(val.ref.get());
		std::string s = "Value::List({";
		for (size_t i = 0; i < l->elements.size(); i++) {
			s += serializeValue(l->elements[i]);
			if (i < l->elements.size() - 1)
				s += ", ";
		}
		return s + "})";
	}
	case ValueType::TUPLE: {
		auto *l = static_cast<TupleObject *>(val.ref.get());
		std::string s = "Value::Tuple({";
		for (size_t i = 0; i < l->elements.size(); i++) {
			s += serializeValue(l->elements[i]);
			if (i < l->elements.size() - 1)
				s += ", ";
		}
		return s + "})";
	}
	case ValueType::SET: {
		auto *l = static_cast<SetObject *>(val.ref.get());
		std::string s = "Value::Set(std::unordered_set<Value, ValueHash, ValueEqual>{";
		size_t i = 0;
		for (const auto &el : l->elements) {
			s += serializeValue(el);
			if (i < l->elements.size() - 1)
				s += ", ";
			i++;
		}
		return s + "})";
	}
	case ValueType::DICT: {
		auto *l = static_cast<DictObject *>(val.ref.get());
		std::string s = "Value::Dict(std::unordered_map<Value, Value, ValueHash, ValueEqual>{";
		size_t i = 0;
		for (const auto &pair : l->items) {
			s += "{" + serializeValue(pair.first) + ", " + serializeValue(pair.second) + "}";
			if (i < l->items.size() - 1)
				s += ", ";
			i++;
		}
		return s + "})";
	}
	case ValueType::VECTOR: {
		auto *l = static_cast<VectorObject *>(val.ref.get());
		std::string s = "Value::Vector(std::vector<Value>{";
		for (size_t i = 0; i < l->elements.size(); i++) {
			s += serializeValue(l->elements[i]);
			if (i < l->elements.size() - 1)
				s += ", ";
		}
		return s + "})";
	}
	case ValueType::FUNCTION:
	case ValueType::NATIVE_FUNCTION:
		return "Value::NoType() /* Dynamic Function not serializable to C++ inline yet */";
	default:
		return "Value::NoType() /* Unhandled transpiler const type */";
	}
}

// the C++ name of a parameter: never a keyword, a runtime name or another generated name (`self` / `obj` of a method stay)
static std::string cppParam(const ParamSpec &p) { return (p.name == "self" || p.name == "obj") ? p.name : "a_" + p.name; }

// `let x = y` stores a shallow copy, exactly when the VM's compiler emits OP_SHALLOW_COPY
static std::string letValue(Expr *value, const std::string &code) {
	switch (value->type) {
	case ExprType::OWNERSHIP:
	case ExprType::LIST:
	case ExprType::DICT:
	case ExprType::SET:
	case ExprType::TUPLE:
	case ExprType::VECTOR:
	case ExprType::LAMBDA:
	case ExprType::NUMBER:
	case ExprType::STRING:
	case ExprType::BOOL:
		return code;
	default:
		return "shallowCopy(__y_val(" + code + "))";
	}
}

// ---------------------------------------------------------------------------
// Local type inference.
// Every param and `let` in a function becomes a LocalDecl. A decl that nothing reaches by name
// (no @x, no lambda call through it, ...) is stored as a C++ local instead of in current_env:
//   NATIVE  every value it ever holds has one static type (long long / double / bool)
//   VALUE   anything else: a boxed Value, still without the hash lookups
// Untyped ints only get NATIVE when no store can overflow (the VM would switch to BigInt);
// `:=` ints may, since the VM rejects that type change anyway (checked ops throw the same ConstError).
// ---------------------------------------------------------------------------
// `let x: T`: variable name -> canonical text of its declared type (scope-insensitive: an untyped `let` of the name forgets it)
static std::set<std::string> g_globalNames; // names the program binds at top level (let, define, import symbols): they may shadow a built-in
static std::set<std::string> g_fnNames;         // every name the function being analyzed binds (param, let, loop variable, catch binding, nested function)
// `length(x)` calls the built-in (nothing of this program can have rebound the name): the call has an int result or throws
static bool lenBuiltin(CppTranspiler *t, const CallExpr *c) {
	if (c->callee || c->name != "length" || c->args.size() != 1 || !c->args[0])
		return false;
	if (!c->modes.empty() && c->modes[0] != CopyMode::SHALLOW)
		return false;
	if (c->args[0]->type == ExprType::BINARY && static_cast<BinExpr *>(c->args[0])->op == TokenType::COLON)
		return false;
	return !t->userFunctions.count("length") && !g_globalNames.count("length") && !g_fnNames.count("length") && !t->lookupNativeVar("length") && !t->lookupConst("length");
}
static std::string g_curFuncName; // the function whose body is being emitted (for return type errors)
static std::string specRef(const std::string &text) {
	return "[]() -> const std::shared_ptr<TypeSpec>& { static const auto s = parseTypeSpecText(" + cppStr(text) + "); return s; }()";
}

// open switches, innermost last: {id, a `continue` inside left it}. A switch is a loop in the VM (the target is evaluated again after a case body, `break` leaves).
static std::vector<std::pair<int, bool>> g_openSwitches;
static int g_switchCounter = 0;

// does evaluating this expression run user code (a call)? Two such operands of one operator must run left first: C++ leaves the order of
// function arguments and operands unspecified (GCC goes right to left).
static bool hasCall(Expr *e) {
	if (!e)
		return false;
	switch (e->type) {
	case ExprType::CALL:
	case ExprType::METHOD_CALL:
	case ExprType::INC_DEC: // `i-- - --i`: also a side effect
		return true;
	case ExprType::BINARY: {
		auto b = static_cast<BinExpr *>(e);
		return hasCall(b->left) || hasCall(b->right);
	}
	case ExprType::INDEX:
		return hasCall(static_cast<IndexExpr *>(e)->base) || hasCall(static_cast<IndexExpr *>(e)->index);
	case ExprType::GET:
		return hasCall(static_cast<GetExpr *>(e)->object);
	case ExprType::TERNARY: {
		auto t = static_cast<TernaryExpr *>(e);
		return hasCall(t->condition) || hasCall(t->trueBranch) || hasCall(t->falseBranch);
	}
	default:
		return false;
	}
}
static bool needsOrder(BinExpr *b) {
	if (!b->left || !b->right || !hasCall(b->left) || !hasCall(b->right))
		return false;
	switch (b->op) {
	case TokenType::AND: case TokenType::OR: case TokenType::XOR: case TokenType::NXOR: case TokenType::NAND: case TokenType::NOR:
	case TokenType::COLON:
		return false; // short circuit (already sequential) or built with braces
	default:
		return true;
	}
}

static bool isNativeType(const std::string &t) { return t == "long long" || t == "double" || t == "bool"; }

static std::string baseCppType(std::string t) {
	if (t.rfind("const ", 0) == 0)
		t = t.substr(6);
	if (!t.empty() && t.back() == '&')
		t.pop_back();
	return t;
}

static std::string joinType(const std::string &a, const std::string &b) {
	if (a == "?")
		return b;
	if (b == "?" || a == b)
		return a;
	return "Value";
}

static TokenType compoundOp(TokenType op) {
	switch (op) {
	case TokenType::PLUS_EQ: return TokenType::PLUS;
	case TokenType::MINUS_EQ: return TokenType::MINUS;
	case TokenType::STAR_EQ: return TokenType::STAR;
	case TokenType::DIV_EQ: return TokenType::SLASH;
	default: return TokenType::ASSIGN;
	}
}

// the C++ call for `cur op= val` on a value that may be an object (in-place dunders); "" for a plain `=`
static std::string compoundCall(TokenType op, const std::string &cur, const std::string &val) {
	struct Row { TokenType t; const char *iop; const char *plain; };
	static const Row table[] = {
		{TokenType::PLUS_EQ, "OP_IADD", "PLUS"}, {TokenType::MINUS_EQ, "OP_ISUB", "MINUS"}, {TokenType::STAR_EQ, "OP_IMUL", "STAR"},
		{TokenType::DIV_EQ, "OP_IDIV", "SLASH"}, {TokenType::FLOOR_DIV_EQ, "OP_IFLOOR_DIV", "FLOOR_DIV"}, {TokenType::MOD_EQ, "OP_IMOD", "MOD"},
		{TokenType::POW_EQ, "OP_IPOW", "POW"}, {TokenType::BITWISE_AND_EQ, "OP_BITWISE_AND", "BITWISE_AND"}, {TokenType::BITWISE_OR_EQ, "OP_BITWISE_OR", "BITWISE_OR"},
		{TokenType::BITWISE_XOR_EQ, "OP_BITWISE_XOR", "BITWISE_XOR"}, {TokenType::BITWISE_SHL_EQ, "OP_BITWISE_SHL", "BITWISE_SHL"}, {TokenType::BITWISE_SHR_EQ, "OP_BITWISE_SHR", "BITWISE_SHR"}};
	for (const auto &r : table)
		if (r.t == op)
			return std::string("__y_iop(OpCode::") + r.iop + ", TokenType::" + r.plain + ", " + cur + ", " + val + ")";
	// &= |= ^=: the right side is only evaluated when the left one's truthiness asks for it (as the VM compiles them)
	if (op == TokenType::XOR_EQ)
		return "__y_binop(TokenType::XOR, " + cur + ", " + val + ")";
	if (op == TokenType::AND_EQ || op == TokenType::OR_EQ)
		return "[&]() -> Value { Value _c = " + cur + "; if (" + std::string(op == TokenType::AND_EQ ? "" : "!") + "__y_is_truthy(_c)) return " + val + "; return _c; }()";
	return "";
}

static bool intLiteral(NumberExpr *n) {
	if (n->isFloat)
		return false;
	if (n->raw.empty())
		return true;
	try {
		std::stoll(n->raw);
		return true;
	} catch (...) {
		return false;
	}
}

// two top-level functions with one name are overloads: each has its own key and C++ name, calls go through the global
static std::unordered_map<Stmt *, std::string> g_funcKey;
static std::string funcKeyOf(FuncStmt *f) {
	auto it = g_funcKey.find(f);
	return it == g_funcKey.end() ? f->name : it->second;
}

// can evaluating the expression change anything (a call, ++/--)? Used to keep the VM's left-to-right argument order.
// a default value runs in a scope that holds the parameters before it (`prefix`: self and obj of a method)
template <class P>
static std::string dfltEnv(const std::vector<P> &ps, size_t i, const char *base, int prefix) {
	std::string names = prefix ? "\"self\", \"obj\"" : "";
	for (size_t k = 0; k < i; k++) names += (names.empty() ? "" : ", ") + std::string("\"") + ps[k].name + "\"";
	return std::string("__y_dflt_env(") + base + ", {" + names + "}, _pa)";
}
// `let r = @x` where x has a declared type: r keeps it (the VM's compiler does the same) and names x in type errors
static void inheritRefSpec(CppTranspiler *t, LetStmt *let) {
	if (let->spec || !let->value || let->value->type != ExprType::OWNERSHIP || static_cast<OwnershipExpr *>(let->value)->mode != CopyMode::REF) return;
	auto rv = dynamic_cast<VarExpr *>(static_cast<OwnershipExpr *>(let->value)->expr);
	if (!rv) return;
	const SpecInfo *src = t->findSpec(rv->name);
	if (!src) return;
	SpecInfo si{src->spec, src->owner.empty() ? rv->name : src->owner, false};
	t->setSpec(let->name, si);
}
static bool mayHaveEffects(Expr *e) {
	if (!e)
		return false;
	switch (e->type) {
	case ExprType::CALL:
	case ExprType::METHOD_CALL:
	case ExprType::INC_DEC:
		return true;
	case ExprType::BINARY: return mayHaveEffects(static_cast<BinExpr *>(e)->left) || mayHaveEffects(static_cast<BinExpr *>(e)->right);
	case ExprType::INDEX: return mayHaveEffects(static_cast<IndexExpr *>(e)->base) || mayHaveEffects(static_cast<IndexExpr *>(e)->index);
	case ExprType::GET: return mayHaveEffects(static_cast<GetExpr *>(e)->object);
	case ExprType::TERNARY: return mayHaveEffects(static_cast<TernaryExpr *>(e)->condition) || mayHaveEffects(static_cast<TernaryExpr *>(e)->trueBranch) || mayHaveEffects(static_cast<TernaryExpr *>(e)->falseBranch);
	default: return false;
	}
}

std::string CppTranspiler::exprType(Expr *e, bool checked) {
	if (!e)
		return "";
	switch (e->type) {
	case ExprType::NUMBER: {
		auto n = static_cast<NumberExpr *>(e);
		return n->isFloat ? "double" : intLiteral(n) ? "long long" : "";
	}
	case ExprType::BOOL:
		return "bool";
	case ExprType::VAR: {
		auto v = static_cast<VarExpr *>(e);
		auto it = varDecl.find(e);
		if (it != varDecl.end()) {
			const LocalDecl &d = decls[it->second];
			if (d.escapes)
				return "";
			return d.type == "Value" ? "" : d.type;
		}
		if (auto *nv = lookupNativeVar(v->name)) {
			std::string t = baseCppType(nv->cppType);
			return isNativeType(t) ? t : "";
		}
		if (auto *cs = lookupConst(v->name))
			return cs->type == ConstType::INT ? "long long" : cs->type == ConstType::FLOAT ? "double" : cs->type == ConstType::BOOL ? "bool" : "";
		return "";
	}
	case ExprType::CALL: {
		if (lenBuiltin(this, static_cast<CallExpr *>(e)))
			return "long long";
		auto it = findUserFn(static_cast<CallExpr *>(e)->name);
		if (it == userFunctions.end() || it->second.returnsRef)
			return "";
		return isNativeType(it->second.returnTypeStr) ? it->second.returnTypeStr : "";
	}
	case ExprType::INC_DEC: {
		auto id = static_cast<IncDecExpr *>(e);
		if (id->expr->type != ExprType::VAR)
			return "";
		std::string t = exprType(id->expr, checked);
		return (t == "long long" || t == "double" || t == "?") ? t : "";
	}
	case ExprType::TERNARY: {
		auto t = static_cast<TernaryExpr *>(e);
		std::string a = exprType(t->trueBranch, checked), b = exprType(t->falseBranch, checked);
		if (a.empty() || b.empty())
			return "";
		if (a == "?" || b == "?")
			return "?";
		return a == b ? a : "";
	}
	case ExprType::BINARY: {
		auto b = static_cast<BinExpr *>(e);
		std::string r = exprType(b->right, checked);
		if (!b->left) {
			if (b->op != TokenType::NOT || r.empty())
				return "";
			return r == "?" ? "?" : "bool";
		}
		std::string l = exprType(b->left, checked);
		if (l.empty() || r.empty())
			return "";
		bool num = (l == "long long" || l == "double" || l == "?") && (r == "long long" || r == "double" || r == "?");
		bool ints = l == "long long" && r == "long long";
		bool unknown = l == "?" || r == "?";
		switch (b->op) {
		case TokenType::PLUS:
		case TokenType::MINUS:
		case TokenType::STAR:
			if (!num)
				return "";
			if (unknown)
				return "?";
			if (ints)
				return checked ? "long long" : ""; // may overflow into a BigInt
			return "double";
		case TokenType::SLASH:
			return !num ? "" : unknown ? "?" : "double";
		case TokenType::FLOOR_DIV:
			return !num ? "" : unknown ? "?" : ints || checked ? "long long" : ""; // float // float may be a BigInt
		case TokenType::MOD:
			return !num ? "" : unknown ? "?" : ints ? "long long" : "double";
		case TokenType::BITWISE_AND:
		case TokenType::BITWISE_OR:
		case TokenType::BITWISE_XOR:
		case TokenType::BITWISE_SHR:
			if (unknown && num)
				return "?";
			return ints ? "long long" : "";
		case TokenType::LT:
		case TokenType::LTE:
		case TokenType::GT:
		case TokenType::GTE:
			return !num ? "" : unknown ? "?" : "bool";
		case TokenType::EQ:
		case TokenType::NEQ:
			if (unknown)
				return "?";
			return (num || (l == "bool" && r == "bool")) ? "bool" : "";
		case TokenType::AND:
		case TokenType::OR:
			return unknown ? "?" : (l == "bool" && r == "bool") ? "bool" : ""; // `a and b` / `a or b` give an operand (the VM), only bool/bool stays bool
		default:
			return "";
		}
	}
	default:
		return "";
	}
}

static std::string asDouble(const std::string &code, const std::string &type) {
	return type == "double" ? code : "(double)(" + code + ")";
}

// checked int arithmetic: a store into `let x: int` names the variable in its overflow error (the Env path's text)
static std::string g_ckName;
static bool g_usesPos = false; // see wantsPosExpr
static std::string ckCall(const char *op, const std::string &L, const std::string &R) {
	if (g_ckName.empty())
		return std::string("__y_ck_") + op + "(" + L + ", " + R + ")";
	return std::string("__y_ckn_") + op + "(" + L + ", " + R + ", " + cppStr(g_ckName) + ")";
}

// C++ for an expression whose exprType is native
std::string CppTranspiler::emitNativeRaw(Expr *e, bool checked) {
	switch (e->type) {
	case ExprType::NUMBER: {
		auto n = static_cast<NumberExpr *>(e);
		if (!n->isFloat)
			return (n->raw.empty() ? std::to_string((long long)n->val) : n->raw) + "LL";
		std::string raw = n->raw.empty() ? std::to_string(n->val) : n->raw;
		return raw.find_first_of(".eE") == std::string::npos ? raw + ".0" : raw;
	}
	case ExprType::BOOL:
		return static_cast<BoolExpr *>(e)->value ? "true" : "false";
	case ExprType::BINARY: {
		auto b = static_cast<BinExpr *>(e);
		if (!b->left)
			return "(!__y_is_truthy(" + emitNative(b->right, checked) + "))";
		if (needsOrder(b)) {
			std::string t = exprType(e, checked);
			std::string conv = t == "long long" ? "__y_to_int" : t == "double" ? "__y_to_float" : "__y_to_bool";
			return conv + "(" + transpileExpr(e) + ")";
		}
		std::string lt = exprType(b->left, checked), rt = exprType(b->right, checked);
		std::string L = emitNative(b->left, checked), R = emitNative(b->right, checked);
		bool ints = lt == "long long" && rt == "long long";
		bool mixed = (lt == "long long" && rt == "double") || (lt == "double" && rt == "long long"); // compared exactly beyond 2**53
		switch (b->op) {
		case TokenType::PLUS:
			return ints ? ckCall("add", L, R) : "(" + asDouble(L, lt) + " + " + asDouble(R, rt) + ")";
		case TokenType::MINUS:
			return ints ? ckCall("sub", L, R) : "(" + asDouble(L, lt) + " - " + asDouble(R, rt) + ")";
		case TokenType::STAR:
			return ints ? ckCall("mul", L, R) : "(" + asDouble(L, lt) + " * " + asDouble(R, rt) + ")";
		case TokenType::SLASH:
			return "__y_fdiv(" + asDouble(L, lt) + ", " + asDouble(R, rt) + ")";
		case TokenType::FLOOR_DIV:
			return ints ? "__y_ifloordiv(" + L + ", " + R + ")" : "__y_ffloordiv(" + asDouble(L, lt) + ", " + asDouble(R, rt) + ")";
		case TokenType::MOD:
			return ints ? "__y_imod(" + L + ", " + R + ")" : "__y_fmod(" + asDouble(L, lt) + ", " + asDouble(R, rt) + ")";
		case TokenType::BITWISE_AND: return "(" + L + " & " + R + ")";
		case TokenType::BITWISE_OR: return "(" + L + " | " + R + ")";
		case TokenType::BITWISE_XOR: return "(" + L + " ^ " + R + ")";
		case TokenType::BITWISE_SHR: return "__y_shr(" + L + ", " + R + ")";
		case TokenType::LT: return mixed ? "__y_lt(" + L + ", " + R + ")" : "(" + L + " < " + R + ")";
		case TokenType::LTE: return mixed ? "__y_lte(" + L + ", " + R + ")" : "(" + L + " <= " + R + ")";
		case TokenType::GT: return mixed ? "__y_gt(" + L + ", " + R + ")" : "(" + L + " > " + R + ")";
		case TokenType::GTE: return mixed ? "__y_gte(" + L + ", " + R + ")" : "(" + L + " >= " + R + ")";
		case TokenType::EQ: return "(__y_is_truthy(" + L + ") == __y_is_truthy(" + R + "))"; // truthiness, like OP_EQ
		case TokenType::NEQ: return "(__y_is_truthy(" + L + ") != __y_is_truthy(" + R + "))"; // truthiness, like OP_NEQ
		case TokenType::AND: return "(__y_is_truthy(" + L + ") && __y_is_truthy(" + R + "))";
		case TokenType::OR: return "(__y_is_truthy(" + L + ") || __y_is_truthy(" + R + "))";
		default: break;
		}
		return transpileExpr(e);
	}
	case ExprType::TERNARY: { // both branches in the native type of the whole expression
		auto t = static_cast<TernaryExpr *>(e);
		std::string rtp = exprType(e, checked);
		auto branch = [&](Expr *x) {
			std::string code = emitNative(x, checked);
			return rtp == "double" ? asDouble(code, exprType(x, checked)) : code;
		};
		return "(" + transpileCond(t->condition) + " ? " + branch(t->trueBranch) + " : " + branch(t->falseBranch) + ")";
	}
	default:
		return transpileExpr(e); // VAR / CALL / INC_DEC already produce the native value
	}
}

// operand of a dynamic helper: bool/double natives are boxed so overload resolution cannot truncate them
std::string CppTranspiler::operand(Expr *e) {
	std::string code = transpileExpr(e);
	std::string t = exprType(e, false);
	return (t == "bool" || t == "double") ? "__y_val(" + code + ")" : code;
}

// a const local, or a file-scope variable for a global const so functions can read it too
void CppTranspiler::declConst(const std::string &type, const std::string &cppVar, const std::string &init) {
	if (funcDepth == 0) {
		globalDecls += "static " + type + " " + cppVar + ";\n";
		output += "    " + cppVar + " = " + init + ";\n";
	} else {
		output += "    const " + type + " " + cppVar + " = " + init + ";\n";
	}
}

std::string CppTranspiler::beginScope(const std::string &restorerVar) {
	constScopes.push_back({});
	nativeScopes.push_back({});
	if (restorerVar.empty())
		return "";
	int id = (int)envNeeded.size();
	envNeeded.push_back(0);
	envScopeStack.push_back(id);
	// a line that starts with \x01 is a block restorer: no string literal can hold that byte raw (cppStr escapes it), so user text never looks like the marker
	return "\x01" + std::to_string(id) + "\x01        EnvRestorer " + restorerVar + "(current_env);\n";
}

void CppTranspiler::endScope(bool hadRestorer) {
	constScopes.pop_back();
	nativeScopes.pop_back();
	if (hadRestorer)
		envScopeStack.pop_back();
}

// `for v in range(a[, b[, c]])`: one plain loop variable, positional arguments only
static NumberExpr g_loopInit(0, false, "0"); // the type a range loop variable starts with: a native int
static bool rangeLoopShape(const ForEachStmt *f) {
	if (f->loopVars.size() != 1 || f->collections.size() != 1 || (!f->isRef.empty() && f->isRef[0]) || (!f->isConst.empty() && f->isConst[0]))
		return false;
	Expr *c = f->collections[0];
	if (!c || c->type != ExprType::CALL)
		return false;
	auto call = static_cast<CallExpr *>(c);
	if (call->callee || call->name != "range" || call->args.empty() || call->args.size() > 3)
		return false;
	for (size_t i = 0; i < call->args.size(); i++) {
		if (!call->args[i] || (call->args[i]->type == ExprType::BINARY && static_cast<BinExpr *>(call->args[i])->op == TokenType::COLON))
			return false;
		if (i < call->modes.size() && call->modes[i] != CopyMode::SHALLOW)
			return false;
	}
	return true;
}

void CppTranspiler::analyzeFunction(FuncStmt *func) {
	decls.clear();
	letDecl.clear();
	varDecl.clear();
	paramDecl.clear();
	g_fnNames.clear();
	std::vector<std::unordered_map<std::string, int>> sc(1);
	auto resolve = [&](const std::string &name) -> int {
		for (auto it = sc.rbegin(); it != sc.rend(); ++it) {
			auto f = it->find(name);
			if (f != it->end())
				return f->second;
		}
		return -1;
	};
	auto escape = [&](const std::string &name) {
		int id = resolve(name);
		if (id >= 0)
			decls[id].escapes = true;
	};

	auto declared = [&](const std::string &name) { // is `name` bound by anything of this function (a local, parameter, nested function)?
		for (auto &m : sc)
			if (m.count(name))
				return true;
		return false;
	};
	const auto &info = userFunctions[funcKeyOf(func)];
	for (size_t i = 0; i < func->params.size(); i++) {
		const auto &p = func->params[i];
		LocalDecl d;
		d.fixed = true;
		d.refParam = p.mode == CopyMode::REF;
		std::string t = baseCppType(info.paramTypeStrs[i]);
		if (isNativeType(t) || t == "std::string") {
			d.kind = LocalDecl::NATIVE; // already a typed C++ param
			d.type = isNativeType(t) ? t : "Value";
		} else if (!p.isVariadic && !p.isKwargs && p.mode != CopyMode::REF && p.type == ValueType::NOTYPE && !p.isConst) {
			d.kind = programHasDelete ? LocalDecl::ENV : LocalDecl::VALUE;
			d.type = "Value";
		} else {
			d.kind = LocalDecl::ENV;
			d.type = "Value";
		}
		paramDecl.push_back((int)decls.size());
		g_fnNames.insert(p.name);
		sc.back()[p.name] = (int)decls.size();
		decls.push_back(d);
	}

	std::vector<std::pair<int, std::string>> specNatives; // typed lets that may stay native: decl, C++ type of the spec
	std::vector<int> valueLoopDecls;                      // `for x in xs` variables kept as C++ Values (they must not be assigned)
	std::vector<int> loopDecls;                           // `for i in range(..)` variables that may stay native: decl ids (the loop is letDecl[stmt])
	std::function<void(Expr *)> walkE;
	std::function<void(Stmt *)> walkS;
	auto walkBlock = [&](const std::vector<Stmt *> &b) {
		sc.push_back({});
		for (auto st : b)
			walkS(st);
		sc.pop_back();
	};
	walkE = [&](Expr *e) {
		if (!e)
			return;
		switch (e->type) {
		case ExprType::VAR: {
			int id = resolve(static_cast<VarExpr *>(e)->name);
			if (id >= 0)
				varDecl[e] = id;
			break;
		}
		case ExprType::BINARY: {
			auto b = static_cast<BinExpr *>(e);
			walkE(b->left);
			walkE(b->right);
			break;
		}
		case ExprType::INC_DEC: {
			auto id = static_cast<IncDecExpr *>(e);
			walkE(id->expr);
			if (id->expr->type == ExprType::VAR) {
				int d = resolve(static_cast<VarExpr *>(id->expr)->name);
				if (d >= 0)
					decls[d].incDec = true;
			}
			break;
		}
		case ExprType::CALL: {
			auto c = static_cast<CallExpr *>(e);
			if (c->callee)
				walkE(c->callee);
			escape(c->name); // a local called by name (a lambda) is looked up in current_env
			for (size_t i = 0; i < c->args.size(); i++) {
				walkE(c->args[i]);
				CopyMode m = i < c->modes.size() ? c->modes[i] : CopyMode::SHALLOW;
				auto callee = findUserFn(c->name); // a parameter declared `@x` binds a reference without an `@` at the call
				if (m == CopyMode::SHALLOW && callee != userFunctions.end() && i < callee->second.params.size() && callee->second.params[i].mode == CopyMode::REF)
					m = CopyMode::REF;
				if (m == CopyMode::REF && c->args[i] && c->args[i]->type == ExprType::VAR)
					escape(static_cast<VarExpr *>(c->args[i])->name);
			}
			break;
		}
		case ExprType::OWNERSHIP: {
			auto o = static_cast<OwnershipExpr *>(e);
			walkE(o->expr);
			if (o->mode == CopyMode::REF && o->expr && o->expr->type == ExprType::VAR)
				escape(static_cast<VarExpr *>(o->expr)->name);
			break;
		}
		case ExprType::TERNARY: {
			auto t = static_cast<TernaryExpr *>(e);
			walkE(t->condition);
			walkE(t->trueBranch);
			walkE(t->falseBranch);
			break;
		}
		case ExprType::FSTRING:
			for (auto p : static_cast<FStringExpr *>(e)->parts)
				walkE(p);
			break;
		case ExprType::COMPREHENSION: {
			auto c = static_cast<CompExpr *>(e);
			escape(c->varName);
			g_fnNames.insert(c->varName);
			walkE(c->expression);
			walkE(c->valueExpr);
			walkE(c->iterable);
			walkE(c->filter);
			break;
		}
		case ExprType::LIST:
			for (auto x : static_cast<ListExpr *>(e)->elements)
				walkE(x);
			break;
		case ExprType::SET:
			for (auto x : static_cast<SetExpr *>(e)->elements)
				walkE(x);
			break;
		case ExprType::TUPLE:
			for (auto x : static_cast<TupleExpr *>(e)->elements)
				walkE(x);
			break;
		case ExprType::VECTOR:
			for (auto x : static_cast<VectorExpr *>(e)->elements)
				walkE(x);
			break;
		case ExprType::DICT:
			for (auto &kv : static_cast<DictExpr *>(e)->items) {
				walkE(kv.first);
				walkE(kv.second);
			}
			break;
		case ExprType::INDEX: {
			auto i = static_cast<IndexExpr *>(e);
			walkE(i->base);
			walkE(i->index);
			break;
		}
		case ExprType::METHOD_CALL: {
			auto m = static_cast<MethodCallExpr *>(e);
			walkE(m->object);
			for (auto a : m->args)
				walkE(a);
			break;
		}
		case ExprType::RANGE: {
			auto r = static_cast<RangeExpr *>(e);
			walkE(r->start);
			walkE(r->end);
			walkE(r->step);
			break;
		}
		case ExprType::SLICE: {
			auto s = static_cast<SliceExpr *>(e);
			walkE(s->start);
			walkE(s->end);
			walkE(s->step);
			break;
		}
		case ExprType::GET:
			walkE(static_cast<GetExpr *>(e)->object);
			break;
		default: // LAMBDA: its body cannot see our locals, so it is not walked
			break;
		}
	};
	walkS = [&](Stmt *s) {
		if (!s)
			return;
		switch (s->type) {
		case StmtType::LET: {
			auto let = static_cast<LetStmt *>(s);
			walkE(let->value);
			LocalDecl d;
			d.init = let->value;
			d.locked = let->isLocked;
			if (let->spec && (!let->spec->isPlain() || (let->spec->base != ValueType::NOTYPE && let->spec->base != ValueType::INT && let->spec->base != ValueType::FLOAT && let->spec->base != ValueType::BOOL))) {
				d.fixed = true; // a declared object() / list()[...] / class type: a boxed Value that is checked when stored
				d.type = "Value";
				d.kind = programHasDelete ? LocalDecl::ENV : LocalDecl::VALUE;
			}
			if (let->isConst) {
				d.kind = LocalDecl::CONST;
				d.fixed = true;
				d.type = (let->value && (let->value->type == ExprType::NUMBER || let->value->type == ExprType::BOOL)) ? exprType(let->value, false) : "Value";
				if (d.type.empty())
					d.type = "Value";
			} else if (let->value && let->value->type == ExprType::CALL) {
				auto it = findUserFn(static_cast<CallExpr *>(let->value)->name);
				if (it != userFunctions.end() && it->second.returnsRef)
					d.escapes = true; // aliased with setAlias
			}
			if (let->spec && !let->isConst && let->spec->isPlain() && !let->spec->isRef && !let->spec->isConst && let->spec->defaults.empty() && let->value && !d.fixed) {
				// `let x: int = e`: a typed local; every store is statically one type (checked), else it stays in the Env
				ValueType b = let->spec->base;
				if (b == ValueType::INT || b == ValueType::FLOAT || b == ValueType::BOOL) {
					d.locked = true;
					specNatives.push_back({(int)decls.size(), b == ValueType::INT ? "long long" : b == ValueType::FLOAT ? "double" : "bool"});
				}
			}
			letDecl[s] = (int)decls.size();
			g_fnNames.insert(let->name);
			sc.back()[let->name] = (int)decls.size();
			decls.push_back(d);
			break;
		}
		case StmtType::MULTI_LET: {
			auto ml = static_cast<MultiLetStmt *>(s);
			for (auto v : ml->values)
				walkE(v);
			for (auto &n : ml->names) {
				g_fnNames.insert(n);
				sc.back()[n] = -1;
			}
			break;
		}
		case StmtType::ASSIGN: {
			auto a = static_cast<AssignStmt *>(s);
			walkE(a->value);
			walkE(a->target);
			if (a->target->type == ExprType::VAR) {
				int id = resolve(static_cast<VarExpr *>(a->target)->name);
				if (id >= 0)
					decls[id].stores.push_back(a);
			}
			break;
		}
		case StmtType::MULTI_ASSIGN: {
			auto ma = static_cast<MultiAssignStmt *>(s);
			for (auto v : ma->values)
				walkE(v);
			for (auto t : ma->targets) {
				walkE(t);
				if (t && t->type == ExprType::VAR)
					escape(static_cast<VarExpr *>(t)->name);
			}
			break;
		}
		case StmtType::DELETE: {
			auto d = static_cast<DeleteStmt *>(s);
			walkE(d->target);
			if (d->target && d->target->type == ExprType::VAR)
				escape(static_cast<VarExpr *>(d->target)->name);
			break;
		}
		case StmtType::IF: {
			auto i = static_cast<IfStmt *>(s);
			walkE(i->condition);
			walkBlock(i->body);
			for (auto &el : i->elifs) {
				walkE(el.first);
				walkBlock(el.second);
			}
			walkBlock(i->elseBody);
			break;
		}
		case StmtType::WHILE: {
			auto w = static_cast<WhileStmt *>(s);
			sc.push_back({});
			walkE(w->condition);
			walkBlock(w->body);
			sc.pop_back();
			break;
		}
		case StmtType::DO_WHILE: {
			auto w = static_cast<DoWhileStmt *>(s);
			sc.push_back({});
			walkBlock(w->body);
			walkE(w->condition);
			sc.pop_back();
			break;
		}
		case StmtType::FOR: {
			auto f = static_cast<ForStmt *>(s);
			sc.push_back({});
			for (auto st : f->inits)
				walkS(st);
			walkE(f->condition);
			for (auto st : f->steps)
				walkS(st);
			walkBlock(f->body);
			sc.pop_back();
			break;
		}
		case StmtType::FOR_EACH: {
			auto f = static_cast<ForEachStmt *>(s);
			if (rangeLoopShape(f) && !programHasDelete && !userFunctions.count("range") && !declared("range")) {
				// the range arguments are evaluated outside the loop variable's scope
				for (auto a : static_cast<CallExpr *>(f->collections[0])->args)
					walkE(a);
				sc.push_back({});
				LocalDecl d;
				d.init = &g_loopInit;
				letDecl[s] = (int)decls.size();
				loopDecls.push_back((int)decls.size());
				g_fnNames.insert(f->loopVars[0]);
				sc.back()[f->loopVars[0]] = (int)decls.size();
				decls.push_back(d);
				walkBlock(f->body);
				sc.pop_back();
				break;
			}
			if (f->loopVars.size() == 1 && f->collections.size() == 1 && !programHasDelete && !(!f->isRef.empty() && f->isRef[0]) && !(!f->isConst.empty() && f->isConst[0])) {
				// `for x in xs`: the variable is a boxed C++ local unless something reaches it by name or assigns it
				walkE(f->collections[0]);
				sc.push_back({});
				LocalDecl d;
				d.fixed = true;
				d.type = "Value";
				d.kind = LocalDecl::VALUE;
				letDecl[s] = (int)decls.size();
				valueLoopDecls.push_back((int)decls.size());
				g_fnNames.insert(f->loopVars[0]);
				sc.back()[f->loopVars[0]] = (int)decls.size();
				decls.push_back(d);
				walkBlock(f->body);
				sc.pop_back();
				break;
			}
			sc.push_back({});
			for (auto &v : f->loopVars) {
				g_fnNames.insert(v);
				sc.back()[v] = -1;
			}
			for (auto c : f->collections)
				walkE(c);
			walkBlock(f->body);
			sc.pop_back();
			break;
		}
		case StmtType::SWITCH: {
			auto sw = static_cast<SwitchStmt *>(s);
			walkE(sw->target);
			for (auto &c : sw->cases) {
				walkE(c.value);
				walkBlock(c.body);
			}
			walkBlock(sw->defaultBody);
			break;
		}
		case StmtType::TRY: {
			auto t = static_cast<TryStmt *>(s);
			walkBlock(t->tryBlock);
			for (auto &c : t->catches) {
				sc.push_back({});
				if (!c.binding.empty()) {
					g_fnNames.insert(c.binding);
					sc.back()[c.binding] = -1;
				}
				walkBlock(c.body);
				sc.pop_back();
			}
			walkBlock(t->elseBlock);
			walkBlock(t->finallyBlock);
			break;
		}
		case StmtType::RETURN: {
			auto r = static_cast<ReturnStmt *>(s);
			walkE(r->value);
			if (func->returnsRef && r->value && r->value->type == ExprType::VAR)
				escape(static_cast<VarExpr *>(r->value)->name);
			break;
		}
		case StmtType::EXPR:
			walkE(static_cast<ExprStmt *>(s)->expr);
			break;
		case StmtType::ASSERT: {
			auto a = static_cast<AssertStmt *>(s);
			walkE(a->condition);
			walkE(a->message);
			break;
		}
		case StmtType::THROW:
			walkE(static_cast<ThrowStmt *>(s)->message);
			break;
		case StmtType::SKIP:
			walkE(static_cast<SkipStmt *>(s)->count);
			break;
		case StmtType::FUNC:
			g_fnNames.insert(static_cast<FuncStmt *>(s)->name);
			sc.back()[static_cast<FuncStmt *>(s)->name] = -1;
			break;
		default:
			break;
		}
	};
	for (auto st : func->body)
		walkS(st);

	// optimistic fixpoint: types only move "?" -> native -> "Value"
	for (int id : valueLoopDecls)
		if (!decls[id].stores.empty() || decls[id].incDec)
			decls[id].escapes = true;
	for (auto &d : decls)
		if (d.escapes) {
			d.type = "Value";
			d.fixed = true;
		}
	for (bool again = true; again;) {
	again = false;
	for (auto &d : decls)
		if (!d.fixed && !d.escapes)
			d.type = "?";
	for (bool changed = true; changed;) {
		changed = false;
		for (auto &d : decls) {
			if (d.fixed)
				continue;
			std::string t = d.init ? exprType(d.init, false) : "Value";
			if (t.empty())
				t = "Value";
			for (AssignStmt *a : d.stores) {
				std::string st;
				if (a->op == TokenType::ASSIGN) {
					st = exprType(a->value, d.locked);
				} else if (compoundOp(a->op) != TokenType::ASSIGN) {
					BinExpr bin(a->target, a->value, compoundOp(a->op));
					st = exprType(&bin, d.locked);
					bin.left = bin.right = nullptr;
				}
				t = joinType(t, st.empty() ? "Value" : st);
			}
			// shortcut: x++ on an untyped int is treated as non-overflowing (2^63 steps), so it stays native
			if (d.incDec && t != "?" && t != "long long" && t != "double")
				t = "Value";
			for (auto &sn : specNatives) // `let f: float() = 1`: not exactly the declared type, so it lives in the Env: its type must not be believed by the expressions that read it
				if (&decls[sn.first] == &d && t != "?" && t != sn.second)
					t = "Value";
			// ... unless it starts next to the limit (a literal): then ++ must grow into a BigInt
			if (d.incDec && t == "long long" && d.init && d.init->type == ExprType::NUMBER && std::fabs(static_cast<NumberExpr *>(d.init)->val) >= 4e18)
				t = "Value";
			if (t != d.type) {
				d.type = t;
				changed = true;
			}
		}
	}
	// a range loop stays native only when every bound is a native int; otherwise its variable lives in the Env (and its type must not be believed)
	for (int id : loopDecls) {
		if (decls[id].fixed)
			continue;
		const ForEachStmt *fe = nullptr;
		for (auto &kv : letDecl)
			if (kv.second == id)
				fe = static_cast<const ForEachStmt *>(kv.first);
		bool ok = fe != nullptr;
		if (fe)
			for (auto a : static_cast<CallExpr *>(fe->collections[0])->args)
				if (exprType(a, false) != "long long")
					ok = false;
		if (!ok) {
			decls[id].fixed = true;
			decls[id].type = "Value";
			// bounds of unknown type: the variable is a boxed C++ local (see __YRangeLoop) unless the body assigns it or reaches it by name
			if (decls[id].stores.empty() && !decls[id].incDec && fe) decls[id].kind = LocalDecl::VALUE;
			else decls[id].escapes = true;
			again = true;
		}
	}
	}
	for (auto &d : decls) {
		if (d.escapes) {
			if (d.kind != LocalDecl::NATIVE && d.kind != LocalDecl::CONST)
				d.kind = LocalDecl::ENV;
			continue;
		}
		if (d.fixed)
			continue;
		if (isNativeType(d.type))
			d.kind = LocalDecl::NATIVE;
		else
			d.kind = (d.locked || programHasDelete) ? LocalDecl::ENV : LocalDecl::VALUE; // a locked Value keeps Env's type-lock check; `delete` must find every local
	}
	for (auto &sn : specNatives) // a typed let is native only when its inferred type is exactly the declared one
		if (decls[sn.first].kind == LocalDecl::NATIVE && decls[sn.first].type != sn.second)
			decls[sn.first].kind = LocalDecl::ENV;
	if (std::getenv("YMM_TP_STATS")) { // one line per local: kind and (for ENV) the reason, for counting over a corpus
		std::set<int> loopIds(loopDecls.begin(), loopDecls.end());
		for (size_t i = 0; i < decls.size(); i++) {
			const LocalDecl &d = decls[i];
			const char *k = d.kind == LocalDecl::NATIVE ? "NATIVE" : d.kind == LocalDecl::VALUE ? "VALUE" : d.kind == LocalDecl::CONST ? "CONST" : "ENV";
			std::string why = "-";
			if (d.kind == LocalDecl::ENV) {
				if (d.escapes) why = "escapes (called by name / @ref / comprehension var / ref return)";
				else if (programHasDelete) why = "program has delete or __destruct__";
				else if (d.locked && d.type != "Value") why = "typed or locked, type not provable";
				else if (d.locked) why = "locked Value";
				else if (d.fixed) why = "declared collection/class type or ref/variadic param";
				else why = "other";
			}
			std::cerr << "TPSTAT " << k << " " << why << (d.fixed && d.kind != LocalDecl::ENV ? " (param/declared)" : "") << (loopIds.count((int)i) ? " [range loop var]" : "") << "\n";
		}
	}
}

std::string CppTranspiler::getCppType(ValueType type, CopyMode mode, bool isConst, bool isReturn, bool isRef) {
	if (isReturn) {
		if (isRef)
			return "Value"; // a REFERENCE value: the caller binds its variable to the returned place
		if (type == ValueType::INT)
			return "long long";
		if (type == ValueType::FLOAT)
			return "double";
		if (type == ValueType::BOOL)
			return "bool";
		if (type == ValueType::STRING)
			return "std::string";
		if (type == ValueType::NONE)
			return "void";
		if (type == ValueType::NOTYPE)
			return "Value";
		return "Value";
	}

	if (mode == CopyMode::REF) {
		if (type == ValueType::INT)
			return isConst ? "const long long&" : "long long&";
		if (type == ValueType::FLOAT)
			return isConst ? "const double&" : "double&";
		if (type == ValueType::BOOL)
			return isConst ? "const bool&" : "bool&";
		if (type == ValueType::STRING)
			return isConst ? "const std::string&" : "std::string&";
		return isConst ? "const Value&" : "Value&";
	}

	if (type == ValueType::INT)
		return isConst ? "const long long" : "long long";
	if (type == ValueType::FLOAT)
		return isConst ? "const double" : "double";
	if (type == ValueType::BOOL)
		return isConst ? "const bool" : "bool";
	if (type == ValueType::STRING)
		return isConst ? "const std::string&" : "std::string";
	return isConst ? "const Value&" : "Value";
}

static bool containsReturn(const std::vector<Stmt *> &stmts) {
	for (Stmt *st : stmts) {
		if (!st)
			continue;
		if (st->type == StmtType::RETURN)
			return true;
		if (st->type == StmtType::IF) {
			auto ifStmt = static_cast<IfStmt *>(st);
			if (containsReturn(ifStmt->body))
				return true;
			for (const auto &elif : ifStmt->elifs) {
				if (containsReturn(elif.second))
					return true;
			}
			if (containsReturn(ifStmt->elseBody))
				return true;
		} else if (st->type == StmtType::WHILE) {
			auto wStmt = static_cast<WhileStmt *>(st);
			if (containsReturn(wStmt->body))
				return true;
		} else if (st->type == StmtType::DO_WHILE) {
			auto dwStmt = static_cast<DoWhileStmt *>(st);
			if (containsReturn(dwStmt->body))
				return true;
		} else if (st->type == StmtType::FOR) {
			auto fStmt = static_cast<ForStmt *>(st);
			if (containsReturn(fStmt->body))
				return true;
		} else if (st->type == StmtType::FOR_EACH) {
			auto feStmt = static_cast<ForEachStmt *>(st);
			if (containsReturn(feStmt->body))
				return true;
		} else if (st->type == StmtType::TRY) {
			auto tStmt = static_cast<TryStmt *>(st);
			if (containsReturn(tStmt->tryBlock))
				return true;
			for (const auto &c : tStmt->catches) {
				if (containsReturn(c.body))
					return true;
			}
			if (containsReturn(tStmt->elseBlock))
				return true;
			if (containsReturn(tStmt->finallyBlock))
				return true;
		} else if (st->type == StmtType::SWITCH) {
			auto swStmt = static_cast<SwitchStmt *>(st);
			for (const auto &c : swStmt->cases) {
				if (containsReturn(c.body))
					return true;
			}
			if (containsReturn(swStmt->defaultBody))
				return true;
		}
	}
	return false;
}

// does the program contain a `delete` statement or a `__destruct__` anywhere (function, class method, nested block)?
static bool containsDelete(const std::vector<Stmt *> &stmts) {
	for (Stmt *st : stmts) {
		if (!st)
			continue;
		switch (st->type) {
		case StmtType::DELETE:
			return true;
		case StmtType::IF: {
			auto i = static_cast<IfStmt *>(st);
			if (containsDelete(i->body) || containsDelete(i->elseBody))
				return true;
			for (auto &el : i->elifs)
				if (containsDelete(el.second))
					return true;
			break;
		}
		case StmtType::WHILE:
			if (containsDelete(static_cast<WhileStmt *>(st)->body))
				return true;
			break;
		case StmtType::DO_WHILE:
			if (containsDelete(static_cast<DoWhileStmt *>(st)->body))
				return true;
			break;
		case StmtType::FOR:
			if (containsDelete(static_cast<ForStmt *>(st)->body))
				return true;
			break;
		case StmtType::FOR_EACH:
			if (containsDelete(static_cast<ForEachStmt *>(st)->body))
				return true;
			break;
		case StmtType::FUNC:
			if (containsDelete(static_cast<FuncStmt *>(st)->body))
				return true;
			break;
		case StmtType::CLASS: {
			auto c = static_cast<ClassStmt *>(st);
			if (containsDelete(c->publicBody) || containsDelete(c->privateBody) || containsDelete(c->protectedBody))
				return true;
			for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody}) // a destructor: locals must die in order, from their Envs
				for (Stmt *m : *body)
					if (m && m->type == StmtType::FUNC && static_cast<FuncStmt *>(m)->name == "__destruct__")
						return true;
			break;
		}
		case StmtType::TRY: {
			auto t = static_cast<TryStmt *>(st);
			if (containsDelete(t->tryBlock) || containsDelete(t->elseBlock) || containsDelete(t->finallyBlock))
				return true;
			for (auto &c : t->catches)
				if (containsDelete(c.body))
					return true;
			break;
		}
		case StmtType::SWITCH: {
			auto sw = static_cast<SwitchStmt *>(st);
			if (containsDelete(sw->defaultBody))
				return true;
			for (auto &c : sw->cases)
				if (containsDelete(c.body))
					return true;
			break;
		}
		default:
			break;
		}
	}
	return false;
}

// every name a statement binds or assigns (let, assignment, parameter, loop variable), anywhere in the program
static void collectBoundNames(const std::vector<Stmt *> &stmts, std::set<std::string> &out) {
	for (Stmt *st : stmts) {
		if (!st)
			continue;
		switch (st->type) {
		case StmtType::LET:
			out.insert(static_cast<LetStmt *>(st)->name);
			break;
		case StmtType::MULTI_LET:
			for (auto &n : static_cast<MultiLetStmt *>(st)->names)
				out.insert(n);
			break;
		case StmtType::IMPORT: // a local import binds its names
			for (auto &n : static_cast<ImportStmt *>(st)->symbols)
				out.insert(n);
			break;
		case StmtType::ASSIGN: {
			auto a = static_cast<AssignStmt *>(st);
			if (a->target && a->target->type == ExprType::VAR)
				out.insert(static_cast<VarExpr *>(a->target)->name);
			break;
		}
		case StmtType::MULTI_ASSIGN:
			for (auto t : static_cast<MultiAssignStmt *>(st)->targets)
				if (t && t->type == ExprType::VAR)
					out.insert(static_cast<VarExpr *>(t)->name);
			break;
		case StmtType::IF: {
			auto i = static_cast<IfStmt *>(st);
			collectBoundNames(i->body, out);
			collectBoundNames(i->elseBody, out);
			for (auto &el : i->elifs)
				collectBoundNames(el.second, out);
			break;
		}
		case StmtType::WHILE:
			collectBoundNames(static_cast<WhileStmt *>(st)->body, out);
			break;
		case StmtType::DO_WHILE:
			collectBoundNames(static_cast<DoWhileStmt *>(st)->body, out);
			break;
		case StmtType::FOR:
			collectBoundNames(static_cast<ForStmt *>(st)->body, out);
			break;
		case StmtType::FOR_EACH:
			for (auto &n : static_cast<ForEachStmt *>(st)->loopVars)
				out.insert(n);
			collectBoundNames(static_cast<ForEachStmt *>(st)->body, out);
			break;
		case StmtType::FUNC: {
			auto f = static_cast<FuncStmt *>(st);
			for (auto &p : f->params)
				out.insert(p.name);
			collectBoundNames(f->body, out);
			break;
		}
		case StmtType::CLASS: {
			auto c = static_cast<ClassStmt *>(st);
			collectBoundNames(c->publicBody, out);
			collectBoundNames(c->privateBody, out);
			collectBoundNames(c->protectedBody, out);
			break;
		}
		case StmtType::TRY: {
			auto t = static_cast<TryStmt *>(st);
			collectBoundNames(t->tryBlock, out);
			collectBoundNames(t->elseBlock, out);
			collectBoundNames(t->finallyBlock, out);
			for (auto &c : t->catches)
				collectBoundNames(c.body, out);
			break;
		}
		case StmtType::SWITCH: {
			auto sw = static_cast<SwitchStmt *>(st);
			collectBoundNames(sw->defaultBody, out);
			for (auto &c : sw->cases)
				collectBoundNames(c.body, out);
			break;
		}
		default:
			break;
		}
	}
}

void CppTranspiler::prePass(const std::vector<Stmt *> &program) {
	programHasDelete = containsDelete(program);
	// every per-program static starts empty: `-t` may transpile twice in one process (g_funcKey is keyed by AST pointers a new program can reuse)
	g_globalNames.clear();
	g_fnNames.clear();
	g_funcKey.clear();
	g_curFuncName.clear();
	g_openSwitches.clear();
	g_switchCounter = 0;
	g_ckName.clear();
	g_usesPos = false;
	topSpecs.clear();
	for (Stmt *s : program) {
		if (!s)
			continue;
		if (s->type == StmtType::LET)
			g_globalNames.insert(static_cast<LetStmt *>(s)->name);
		else if (s->type == StmtType::MULTI_LET)
			for (auto &n : static_cast<MultiLetStmt *>(s)->names)
				g_globalNames.insert(n);
		else if (s->type == StmtType::CLASS)
			g_globalNames.insert(static_cast<ClassStmt *>(s)->name);
		else if (s->type == StmtType::IMPORT) {
			g_globalNames.insert(static_cast<ImportStmt *>(s)->libName);
			for (auto &n : static_cast<ImportStmt *>(s)->symbols)
				g_globalNames.insert(n);
		}
	}
	{ // a function whose name is also assigned, bound by a parameter or a `let` somewhere is called through the name (late binding), not directly
		std::set<std::string> bound;
		collectBoundNames(program, bound);
		for (Stmt *s : program)
			if (s && s->type == StmtType::FUNC && bound.count(static_cast<FuncStmt *>(s)->name) && static_cast<FuncStmt *>(s)->name != "main")
				reassignedFuncs.insert(static_cast<FuncStmt *>(s)->name);
	}
	for (Stmt *s : program) {
		if (!s || s->type != StmtType::FUNC)
			continue;
		auto func = static_cast<FuncStmt *>(s);
		UserFunctionInfo info;
		info.name = func->name;
		info.cppName = (func->name == "main") ? "y_user_main" : "yf_" + func->name; // a prefix: a user name may be a C++ keyword or clash with a library name
		std::string fkey = func->name;
		if (userFunctions.count(fkey) && func->name != "main") { // an overload
			int n = 2;
			while (userFunctions.count(func->name + "#" + std::to_string(n)))
				n++;
			fkey = func->name + "#" + std::to_string(n);
			info.cppName = "yfo" + std::to_string(n) + "_" + func->name; // "yf_" + name of another function can never spell this
			reassignedFuncs.insert(func->name);
		}
		g_funcKey[s] = fkey;
		info.returnType = func->returnType;
		info.returnsRef = func->returnsRef;
		info.returnsConst = func->returnsConst;
		info.params = func->params;
		info.variadicIdx = -1;
		info.kwargsIdx = -1;
		for (size_t i = 0; i < func->params.size(); i++) {
			if (func->params[i].isVariadic)
				info.variadicIdx = (int)i;
			if (func->params[i].isKwargs)
				info.kwargsIdx = (int)i;
		}

		bool hasReturn = containsReturn(func->body);

		if (func->returnType == ValueType::NOTYPE && !hasReturn) {
			info.returnTypeStr = "void";
		} else {
			info.returnTypeStr = getCppType(func->returnType, CopyMode::SHALLOW, func->returnsConst, true, func->returnsRef);
		}

		if (func->name == "main") {
			hasUserMain = true;
		}

		std::string paramsStr = "";
		for (size_t i = 0; i < func->params.size(); i++) {
			const auto &p = func->params[i];
			std::string pType;
			if (p.isVariadic || p.isKwargs) {
				pType = "Value";
			} else {
				pType = getCppType(p.type, p.mode, p.isConst, false, p.mode == CopyMode::REF);
			}
			info.paramTypeStrs.push_back(pType);
			paramsStr += pType + " " + cppParam(p);
			if (p.isVariadic) {
				paramsStr += " = Value::Tuple({})";
			} else if (p.isKwargs) {
				paramsStr += " = Value::Dict({})";
			}
			if (i < func->params.size() - 1)
				paramsStr += ", ";
		}

		userFunctions[fkey] = info;

		userFunctionDecls += "inline auto " + info.cppName + "(" + paramsStr + ") -> " + info.returnTypeStr + ";\n";
	}
}

std::string CppTranspiler::transpileExprRaw(Expr *e) {
	if (!e)
		return "Value::None()";

	switch (e->type) {
	case ExprType::NUMBER: {
		auto num = static_cast<NumberExpr *>(e);
		if (num->isFloat) {
			if (!num->raw.empty())
				return "Value::Float(" + num->raw + ")";
			return "Value::Float(" + to_string(num->val) + ")";
		} else {
			if (!num->raw.empty()) {
				try {
					std::stoll(num->raw);
					return "Value::Int(" + num->raw + "LL)";
				} catch (...) {
					return "Value::BigInt(\"" + num->raw + "\")";
				}
			}
			return "Value::Int(" + to_string((long long)num->val) + "LL)";
		}
	}
	case ExprType::STRING: {
		auto str = static_cast<StringExpr *>(e);
		return "Value::String(" + cppStr(str->val) + ")";
	}
	case ExprType::BOOL: {
		auto b = static_cast<BoolExpr *>(e);
		return string("Value::Bool(") + (b->value ? "true" : "false") + ")";
	}
	case ExprType::VAR: {
		auto v = static_cast<VarExpr *>(e);
		if (v->name == "\x01L") return "_sl"; // operand temporaries of a sequenced operator
		if (v->name == "\x01R") return "_sr";
		if (auto *nv = lookupNativeVar(v->name)) {
			const std::string &cpp = nv->cppName.empty() ? v->name : nv->cppName;
			return nv->cppType == "Value" ? "__y_rd(" + cpp + ")" : cpp;
		}
		auto *cs = lookupConst(v->name);
		if (cs) {
			if (cs->type == ConstType::STRING) {
				return "Value::String(" + cs->cppName + ")";
			}
			return cs->cppName;
		}
		// Dynamic variable lookup
		return "__y_get_site(__y_site<__COUNTER__>(), current_env, \"" + v->name + "\")";
	}
	case ExprType::CALL: {
		auto call = static_cast<CallExpr *>(e);
		bool hasSpread = false;
		for (Expr *a : call->args)
			hasSpread |= a && a->type == ExprType::SPREAD;
		if (call->name == "super") { // the next class in the MRO of the method's object
			VarExpr selfVar("self"), objVar("obj");
			std::string op = newOp("OP_SUPER", 0, "", "", e->line, e->col);
			return "__y_super(" + op + ", " + (inMethod() ? "__y_val(" + transpileExpr(&selfVar) + ")" : std::string("Value::None()")) + ", " + (inMethod() ? "__y_val(" + transpileExpr(&objVar) + ")" : std::string("Value::None()")) + ")";
		}
		auto it = (call->callee || hasSpread) ? userFunctions.end() : findUserFn(call->name);
		if (it != userFunctions.end()) { // a default that is not a literal runs in the callee's scope (it may use earlier parameters): the VM's binder does it
			size_t nNormal = 0;
			bool complexDefault = false;
			for (const auto &p : it->second.params) {
				if (p.isVariadic || p.isKwargs) continue;
				nNormal++;
				if (p.defaultValue && p.defaultValue->type != ExprType::NUMBER && p.defaultValue->type != ExprType::STRING && p.defaultValue->type != ExprType::BOOL)
					complexDefault = true;
			}
			if (complexDefault && call->args.size() < nNormal) it = userFunctions.end();
		}
		if (it != userFunctions.end()) {
			const auto &info = it->second;
			std::string targetFunc = info.cppName;

			// Separate positional and keyword arguments
			std::vector<Expr *> posArgs;
			std::vector<CopyMode> posModes;
			std::vector<std::pair<std::string, Expr *>> kwArgs;
			std::vector<int> posSrc, kwSrc; // the index in the call's argument list of every positional / keyword argument (source order)
			for (size_t i = 0; i < call->args.size(); i++) {
				Expr *arg = call->args[i];
				CopyMode mode = (i < call->modes.size()) ? call->modes[i] : CopyMode::SHALLOW;
				// the callee declared this parameter `@x`: bind a reference even though the call site has no `@` (as the VM's compiler does)
				if (mode == CopyMode::SHALLOW && i < info.params.size() && info.params[i].mode == CopyMode::REF && !info.params[i].isVariadic && arg &&
					 (arg->type == ExprType::VAR || arg->type == ExprType::INDEX || arg->type == ExprType::GET))
					mode = CopyMode::REF;
				std::string kwName = "";
				Expr *kwVal = nullptr;
				if (arg && arg->type == ExprType::BINARY) {
					auto bin = static_cast<BinExpr *>(arg);
					if (bin->op == TokenType::COLON) {
						if (bin->left && bin->left->type == ExprType::STRING) {
							kwName = static_cast<StringExpr *>(bin->left)->val;
							kwVal = bin->right;
						} else if (bin->left && bin->left->type == ExprType::VAR) {
							kwName = static_cast<VarExpr *>(bin->left)->name;
							kwVal = bin->right;
						}
					}
				}
				if (!kwName.empty()) {
					kwArgs.push_back({kwName, kwVal});
					kwSrc.push_back((int)i);
				} else {
					posArgs.push_back(arg);
					posSrc.push_back((int)i);
					posModes.push_back(mode);
				}
			}

			size_t normalParamCount = 0;
			for (const auto &p : info.params) {
				if (!p.isVariadic && !p.isKwargs)
					normalParamCount++;
			}

			std::string curParamName;
			CopyMode curParamMode = CopyMode::SHALLOW;
			auto formatArg = [&](const std::string &paramType, CopyMode mode, Expr *argExpr) -> std::string {
				// the callee declared the parameter `@x`: a variable / element argument binds a reference even without `@` at the call site
				if (mode == CopyMode::SHALLOW && curParamMode == CopyMode::REF && argExpr &&
					 (argExpr->type == ExprType::VAR || argExpr->type == ExprType::INDEX))
					mode = CopyMode::REF;
				// `f(x)` to an @ param passes a copy (only `f(@x)` aliases); bind a temporary that lives for the call
				if (mode != CopyMode::REF && paramType.back() == '&' && paramType.rfind("const ", 0) != 0) {
					if (paramType == "Value&") // a variable that itself is a reference (`for @v`, `let r = @x`) passes that reference on
						if (auto v = dynamic_cast<VarExpr *>(argExpr)) {
							if (auto *nv = lookupNativeVar(v->name)) {
								if (baseCppType(nv->cppType) == "Value" && !nv->cppName.empty())
									return "__y_tmp_lvalue(__y_val(" + nv->cppName + "))";
							} else if (!lookupConst(v->name)) {
								return "__y_tmp_lvalue(__y_arg_val(current_env, \"" + v->name + "\"))";
							}
						}
					std::string conv = paramType == "long long&" ? "__y_arg_int" : paramType == "double&" ? "__y_arg_float" : paramType == "bool&" ? "__y_arg_bool" : paramType == "std::string&" ? "__y_arg_str" : "__y_val";
					return "__y_tmp_lvalue(" + conv + "(" + transpileExpr(argExpr) + (conv == "__y_val" ? "" : ", " + cppStr(curParamName)) + "))";
				}
				if (mode == CopyMode::REF && argExpr && argExpr->type == ExprType::INDEX && (paramType == "long long&" || paramType == "double&" || paramType == "bool&")) {
					auto idx = static_cast<IndexExpr *>(argExpr); // @l[i] to a typed `@x: int` parameter: the element itself, type-checked
					return std::string(paramType == "long long&" ? "__y_ref_int" : paramType == "double&" ? "__y_ref_float" : "__y_ref_bool") + "(__y_index_ref(__y_val(" + transpileExpr(idx->base) + "), __y_val(" + transpileExpr(idx->index) + ")), " + cppStr(curParamName) + ")";
				}
				if (paramType == "long long&" || paramType == "const long long&") {
					if (auto v = dynamic_cast<VarExpr *>(argExpr)) {
						if (auto *nv = lookupNativeVar(v->name)) {
							if (baseCppType(nv->cppType) == "long long")
								return transpileExpr(argExpr);
							return "__y_arg_int(" + transpileExpr(argExpr) + ", " + cppStr(curParamName) + ")";
						} else {
							return "__y_env_int_ref(current_env, \"" + v->name + "\", " + cppStr(curParamName) + ")";
						}
					} else {
						return "__y_arg_int(" + transpileExpr(argExpr) + ", " + cppStr(curParamName) + ")";
					}
				} else if (paramType == "double&" || paramType == "const double&") {
					if (auto v = dynamic_cast<VarExpr *>(argExpr)) {
						if (auto *nv = lookupNativeVar(v->name)) {
							if (baseCppType(nv->cppType) == "double")
								return transpileExpr(argExpr);
							return "__y_arg_float(" + transpileExpr(argExpr) + ", " + cppStr(curParamName) + ")";
						} else {
							return "__y_env_float_ref(current_env, \"" + v->name + "\", " + cppStr(curParamName) + ")";
						}
					} else {
						return "__y_arg_float(" + transpileExpr(argExpr) + ", " + cppStr(curParamName) + ")";
					}
				} else if (paramType == "bool&" || paramType == "const bool&") {
					if (auto v = dynamic_cast<VarExpr *>(argExpr)) {
						if (auto *nv = lookupNativeVar(v->name)) {
							if (baseCppType(nv->cppType) == "bool")
								return transpileExpr(argExpr);
							return "__y_arg_bool(" + transpileExpr(argExpr) + ", " + cppStr(curParamName) + ")";
						} else {
							return "__y_env_bool_ref(current_env, \"" + v->name + "\", " + cppStr(curParamName) + ")";
						}
					} else {
						return "__y_arg_bool(" + transpileExpr(argExpr) + ", " + cppStr(curParamName) + ")";
					}
				} else if (paramType == "Value&" || paramType == "const Value&") {
					if (auto v = dynamic_cast<VarExpr *>(argExpr)) {
						if (auto *nv = lookupNativeVar(v->name)) {
							if (baseCppType(nv->cppType) == "Value")
								return transpileExpr(argExpr);
							return "__y_val(" + transpileExpr(argExpr) + ")";
						} else {
							return std::string(mode == CopyMode::REF ? "__y_hooked_ref" : "__y_env_val_ref") + "(current_env, \"" + v->name + "\")"; // `@x` runs __ref__ of an object
						}
					} else if (mode == CopyMode::REF && argExpr && argExpr->type == ExprType::INDEX) {
						auto idx = static_cast<IndexExpr *>(argExpr); // @l[i]: the callee aliases the element
						return "__y_tmp_lvalue(__y_index_ref(__y_val(" + transpileExpr(idx->base) + "), __y_val(" + transpileExpr(idx->index) + ")))";
					} else if (mode == CopyMode::REF && argExpr && argExpr->type == ExprType::GET) {
						auto g = static_cast<GetExpr *>(argExpr); // @obj.field: the callee aliases the field
						return "__y_tmp_lvalue(__y_get_prop(" + newOp("OP_REF_PROPERTY", 1, g->name, "", argExpr->line, argExpr->col) + ", __y_val(" + transpileExpr(g->object) + ")))";
					} else {
						return "__y_val(" + transpileExpr(argExpr) + ")";
					}
				} else if (exprType(argExpr, true) == baseCppType(paramType)) {
					return emitNative(argExpr, true); // typed param: an overflow is a type error, as in the VM
				} else if (paramType == "long long" || paramType == "const long long") {
					return "__y_arg_int(" + transpileExpr(argExpr) + ", " + cppStr(curParamName) + ")";
				} else if (paramType == "double" || paramType == "const double") {
					return "__y_arg_float(" + transpileExpr(argExpr) + ", " + cppStr(curParamName) + ")";
				} else if (paramType == "bool" || paramType == "const bool") {
					return "__y_arg_bool(" + transpileExpr(argExpr) + ", " + cppStr(curParamName) + ")";
				} else if (paramType == "std::string" || paramType == "const std::string&") {
					return "__y_arg_str(" + transpileExpr(argExpr) + ", " + cppStr(curParamName) + ")";
				} else {
					if (mode == CopyMode::REF) {
						if (auto v = dynamic_cast<VarExpr *>(argExpr)) {
							return "__y_make_ref(current_env, \"" + v->name + "\")";
						} else {
							return "__y_val(" + transpileExpr(argExpr) + ")";
						}
					} else if (mode == CopyMode::DEEP) { // a `$p` parameter copies on entry
						return "__y_deep(__y_val(" + transpileExpr(argExpr) + "))";
					} else if (curParamMode == CopyMode::SHALLOW && argExpr && argExpr->type != ExprType::LIST && argExpr->type != ExprType::DICT &&
								  argExpr->type != ExprType::SET && argExpr->type != ExprType::VECTOR && argExpr->type != ExprType::LAMBDA &&
								  argExpr->type != ExprType::NUMBER && argExpr->type != ExprType::BOOL) {
						return "__y_shallow(__y_val(" + transpileExpr(argExpr) + "))"; // a plain parameter binds a copy
					} else {
						return "__y_val(" + transpileExpr(argExpr) + ")";
					}
				}
			};

			std::string argsStr = "";
			std::vector<bool> kwConsumed(kwArgs.size(), false);
			const ParamSpec *curParam = nullptr;
			std::vector<std::pair<std::string, int>> pieces; // one C++ argument per parameter, with the source index of the first argument evaluated in it (INT_MAX: only defaults)

			for (size_t i = 0; i < info.params.size(); i++) {
				const auto &p = info.params[i];
				const std::string &paramType = info.paramTypeStrs[i];
				curParamName = p.name;
				curParamMode = p.mode;
				curParam = &p;
				size_t pieceStart = argsStr.size();
				int pieceSrc = INT_MAX;

				if (p.isVariadic) {
					if (posArgs.size() > normalParamCount) pieceSrc = posSrc[normalParamCount];
					if (posArgs.size() > normalParamCount) {
						std::string tupleElems = "";
						for (size_t j = normalParamCount; j < posArgs.size(); j++) {
							tupleElems += "__y_val(" + transpileExpr(posArgs[j]) + ")";
							if (j < posArgs.size() - 1)
								tupleElems += ", ";
						}
						argsStr += "Value::Tuple({" + tupleElems + "})";
					} else {
						argsStr += "Value::Tuple({})";
					}
				} else if (p.isKwargs) {
					std::string dictElems = "";
					bool first = true;
					for (size_t j = 0; j < kwArgs.size(); j++) {
						if (!kwConsumed[j]) {
							pieceSrc = std::min(pieceSrc, kwSrc[j]);
							if (!first)
								dictElems += ", ";
							dictElems += "{ Value::String(\"" + kwArgs[j].first + "\"), __y_val(" + transpileExpr(kwArgs[j].second) + ") }";
							first = false;
						}
					}
					argsStr += "Value::Dict({" + dictElems + "})";
				} else {
					if (i < posArgs.size() && !(posArgs[i] && posArgs[i]->type == ExprType::OMIT_MARKER_EXPR)) {
						pieceSrc = posSrc[i];
						argsStr += formatArg(paramType, posModes[i], posArgs[i]);
					} else {
						bool foundKw = false, kwOmit = false;
						for (size_t j = 0; j < kwArgs.size(); j++) {
							if (!kwConsumed[j] && kwArgs[j].first == p.name) {
								kwConsumed[j] = true;
								if (kwArgs[j].second && kwArgs[j].second->type == ExprType::OMIT_MARKER_EXPR) { // `b = omit`: as if not given
									kwOmit = true;
									break;
								}
								pieceSrc = kwSrc[j];
								argsStr += formatArg(paramType, CopyMode::SHALLOW, kwArgs[j].second);
								foundKw = true;
								break;
							}
						}
						if (!foundKw) {
							const bool omitted = kwOmit || (i < posArgs.size() && posArgs[i] && posArgs[i]->type == ExprType::OMIT_MARKER_EXPR); // `omit` for a parameter without a default
							const std::string miss = omitted ? "__y_omitted_arg<" : "__y_missing_arg<";
							if (p.defaultValue) {
								argsStr += formatArg(paramType, CopyMode::SHALLOW, p.defaultValue);
							} else if (paramType == "long long" || paramType == "const long long") {
								argsStr += miss + "long long>(" + cppStr(p.name) + ")";
							} else if (paramType == "double" || paramType == "const double") {
								argsStr += miss + "double>(" + cppStr(p.name) + ")";
							} else if (paramType == "bool" || paramType == "const bool") {
								argsStr += miss + "bool>(" + cppStr(p.name) + ")";
							} else if (paramType == "std::string" || paramType == "const std::string&") {
								argsStr += miss + "std::string>(" + cppStr(p.name) + ")";
							} else {
								argsStr += miss + "Value>(" + cppStr(p.name) + ")";
							}
						}
					}
				}
				pieces.push_back({argsStr.substr(pieceStart), pieceSrc});
				if (i < info.params.size() - 1)
					argsStr += ", ";
			}
			{ // a keyword that fills no parameter (or one already filled by position); with **kwargs only the latter is an error
				for (size_t j = 0; j < kwArgs.size(); j++) {
					if (kwConsumed[j])
						continue;
					bool known = false;
					for (const auto &p : info.params)
						if (p.name == kwArgs[j].first && !p.isVariadic && !p.isKwargs)
							known = true;
					bool dupKw = false; // the same keyword given twice: the VM says so before it binds anything
					for (size_t k = 0; k < j; k++)
						dupKw |= kwArgs[k].first == kwArgs[j].first;
					if (info.kwargsIdx != -1 && !known && !dupKw)
						continue;
					std::string bad = "__y_bad_kw(" + cppStr(call->name) + ", " + cppStr(kwArgs[j].first) + ", " + (dupKw ? "2" : known ? "1" : "0") + ", " + std::to_string(e->line) + ", " + std::to_string(e->col) + ")";
					return "(" + bad + ", " + targetFunc + "(" + argsStr + "))";
				}
			}
			if (info.variadicIdx == -1 && posArgs.size() > normalParamCount) { // the VM: after the arguments are evaluated
				std::string over = "__y_too_many(" + cppStr(call->name) + ", " + std::to_string(normalParamCount) + ", " + std::to_string(posArgs.size() + kwArgs.size()) + ", " + std::to_string(e->line) + ", " + std::to_string(e->col) + ")";
				std::string ev;
				for (size_t k = 0; k < posArgs.size(); k++)
					ev += "(void)__y_val(" + transpileExpr(posArgs[k]) + "), ";
				return "(" + ev + over + ", " + targetFunc + "(" + argsStr + "))";
			}
			{ // C++ evaluates the arguments of a call in no fixed order (GCC: last first); the VM goes left to right
				int effectful = 0;
				for (Expr *a : call->args)
					if (mayHaveEffects(a))
						effectful++;
				if (effectful >= 2) {
					std::vector<size_t> order(pieces.size()); // evaluate in source order, pass in parameter order
					for (size_t k = 0; k < order.size(); k++) order[k] = k;
					std::stable_sort(order.begin(), order.end(), [&](size_t x, size_t y) { return pieces[x].second < pieces[y].second; });
					std::string ord = "[&]() -> decltype(auto) { ", fwd;
					for (size_t k : order)
						ord += "auto &&_o" + std::to_string(k) + " = " + pieces[k].first + "; ";
					for (size_t k = 0; k < pieces.size(); k++)
						fwd += (k ? ", " : "") + std::string("std::forward<decltype(_o") + std::to_string(k) + ")>(_o" + std::to_string(k) + ")";
					if (info.returnTypeStr == "void") ord += targetFunc + "(" + fwd + "); return Value::None(); }()"; // a function without a result gives None
					else ord += "return " + targetFunc + "(" + fwd + "); }()";
					if (programHasDelete)
						return "__y_pend([&]() -> decltype(auto) { return " + ord + "; })";
					return ord;
				}
			}
			if (info.returnTypeStr == "void") { // the value of a call to a function without a result is None
				std::string call = targetFunc + "(" + argsStr + ")";
				if (programHasDelete)
					return "__y_pend([&]() -> Value { " + call + "; return Value::None(); })";
				return "(" + call + ", Value::None())";
			}
			if (programHasDelete) // a local's destructor that failed as the function returned is raised at the call (as OP_RETURN does)
				return "__y_pend([&]() -> decltype(auto) { return " + targetFunc + "(" + argsStr + "); })";
			return targetFunc + "(" + argsStr + ")";
		}

		if ((call->name == "isConst" || call->name == "isLocked") && call->args.size() == 1 && call->args[0]->type == ExprType::VAR) {
			auto *nv = lookupNativeVar(static_cast<VarExpr *>(call->args[0])->name);
			if (nv && baseCppType(nv->cppType) != "Value" && nv->cppType != "" && !nv->isRef) // a native int / float / bool: both flags are known here
				return std::string("Value::Bool(") + ((call->name == "isConst" ? nv->isConst : nv->isLocked) ? "true" : "false") + ")";
		}
		if ((call->name == "isConst" || call->name == "isLocked") && call->args.size() == 1 && call->args[0]->type == ExprType::VAR &&
			 !lookupNativeVar(static_cast<VarExpr *>(call->args[0])->name)) {
			// the flags live on the variable in the Env (a const variable is also a C++ constant): ask it
			return "__y_var_flag(current_env, " + cppStr(static_cast<VarExpr *>(call->args[0])->name) + ", " + (call->name == "isConst" ? "true" : "false") + ")";
		}
		if (!call->callee && lenBuiltin(this, call))
			return "__y_length_ll(__y_val(" + transpileExpr(call->args[0]) + "))";
		string calleeStr = call->callee ? "__y_val(" + transpileExpr(call->callee) + ")" : "__y_get_site(__y_site<__COUNTER__>(), current_env, \"" + call->name + "\")";
		string argsStr = "";
		for (size_t i = 0; i < call->args.size(); i++) {
			CopyMode mode = (i < call->modes.size()) ? call->modes[i] : CopyMode::SHALLOW;
			if (mode == CopyMode::REF) {
				if (auto v = dynamic_cast<VarExpr *>(call->args[i])) {
					argsStr += "__y_make_ref(current_env, \"" + v->name + "\")";
				} else if (auto idx = dynamic_cast<IndexExpr *>(call->args[i])) {
					argsStr += "__y_index_ref(__y_val(" + transpileExpr(idx->base) + "), __y_val(" + transpileExpr(idx->index) + "))";
				} else if (auto g = dynamic_cast<GetExpr *>(call->args[i])) {
					argsStr += "__y_get_prop(" + newOp("OP_REF_PROPERTY", 1, g->name, "", e->line, e->col) + ", __y_val(" + transpileExpr(g->object) + "))";
				} else {
					argsStr += "__y_val(" + transpileExpr(call->args[i]) + ")";
				}
			} else if (mode == CopyMode::DEEP) {
				argsStr += "__y_deep(__y_val(" + transpileExpr(call->args[i]) + "))";
			} else if (call->args[i] && call->args[i]->type == ExprType::SPREAD) {
				auto sp = static_cast<SpreadExpr *>(call->args[i]); // `*xs` / `**d`: the elements join the argument list
				argsStr += "__y_spread_marker(" + std::string(sp->isDict ? "2" : "1") + ", __y_val(" + transpileExpr(sp->expr) + "))";
			} else {
				argsStr += "__y_val(" + transpileExpr(call->args[i]) + ")";
			}
			if (i < call->args.size() - 1)
				argsStr += ", ";
		}
		if (hasSpread) { // the VM builds one list of the arguments, then expands it
			std::string spreadOp = inMethod() ? "__y_call_in(" + newOp("OP_CALL", (int)call->args.size() + 1, "", std::to_string(call->args.size()), e->line, e->col) + ", " + calleeStr + ", __y_spread_args({" + argsStr + "}, " + std::to_string(e->line) + ", " + std::to_string(e->col) + "))" : "__y_call(" + calleeStr + ", __y_spread_args({" + argsStr + "}, " + std::to_string(e->line) + ", " + std::to_string(e->col) + "))";
			return spreadOp;
		}
		// For standard function calls (inside a method a constructor call must see the method's class: private constructors)
		if (inMethod()) {
			std::string op = newOp("OP_CALL", (int)call->args.size() + 1, "", std::to_string(call->args.size()), e->line, e->col);
			return "__y_call_in(" + op + ", " + calleeStr + ", {" + argsStr + "})";
		}
		return "__y_call(" + calleeStr + ", {" + argsStr + "})";
	}
	case ExprType::LAMBDA: {
		auto lambda = static_cast<LambdaExpr *>(e);
		// taken now: a lambda inside a default value or the body must not pick up this definition's name / Env
		const std::string lamName = std::move(pendingLambdaName), lamEnv = pendingLambdaEnv.empty() ? "__y_fresh_env()" : pendingLambdaEnv;
		pendingLambdaName.clear();
		pendingLambdaEnv.clear();
		// a FunctionObject (typeof, printing, keyword calls, argument errors as the VM): its binder does defaults, keywords,
		// *args/**kw, copy modes and type checks and hands the bound parameters to the C++ body in order
		string lambdaStr;
		{
			std::string specs;
			for (size_t i = 0; i < lambda->params.size(); i++) {
				const auto &p = lambda->params[i];
				std::string dflt = "nullptr";
				if (p.defaultValue) {
					auto sn = std::move(nativeScopes);
					nativeScopes.clear();
					funcDepth++;
					std::string saved = output;
					dflt = "[__b = current_env](const std::vector<Value> &_pa) -> Value { auto current_env = " + dfltEnv(lambda->params, i, "__b", 0) + "; return __y_val(" + transpileExpr(p.defaultValue) + "); }";
					output = saved;
					funcDepth--;
					nativeScopes = std::move(sn);
				}
				specs += (i ? ", " : "") + std::string("__y_param(") + cppStr(p.name) + ", static_cast<CopyMode>(" + std::to_string((int)p.mode) + "), static_cast<ValueType>(" + std::to_string((int)p.type) + "), " + (p.isConst ? "true" : "false") + ", " + (p.isVariadic ? "true" : "false") + ", " + (p.isKwargs ? "true" : "false") + ", " + dflt + ", " + cppStr(p.spec ? p.spec->str() : "") + ", " + std::to_string(i) + ")";
			}
			lambdaStr = "__y_func(" + cppStr(lamName) + ", {" + specs + "}, static_cast<ValueType>(" + std::to_string((int)lambda->returnType) + "), " + (lambda->returnsConst ? "true" : "false") + ", " + (lambda->returnsRef ? "true" : "false") + ", " + "false" /* a cached lambda memoizes below, in its body: the VM's table belongs to the lambda expression, every value made by it shares it */ + std::string(", ") + cppStr(lambda->returnSpec ? lambda->returnSpec->str() : "") + ", [current_env = " + lamEnv + "](const std::vector<Value>& _a, int, int) mutable -> Value {\n"; // y-- has no closures: a lambda sees its own parameters and the globals
		}
		// a `cached` lambda keeps its results per bound argument list (errors are not kept, a None result is)
		const bool memoLambda = lambda->isCached && !lambda->returnsRef;
		if (memoLambda) {
			lambdaStr += "        static std::unordered_map<std::vector<Value>, Value, VectorHash, VectorEqual> __memo;\n";
			lambdaStr += "        std::vector<Value> _memo_key(_a.begin(), _a.end());\n";
			lambdaStr += "        { auto _hit = __memo.find(_memo_key); if (_hit != __memo.end()) return _hit->second; }\n";
			lambdaStr += "        Value _memo_res = [&]() -> Value {\n";
		}
		lambdaStr += "        __YFrame __y_frame;\n        EnvRestorer env_restorer(current_env);\n"; // a lambda is a call frame of its own in the VM

		constScopes.push_back({});

		for (size_t i = 0; i < lambda->params.size(); i++) {
			const auto &p = lambda->params[i];
			g_fnNames.insert(p.name);
			shadowConst(p.name);
			bool isLocked = (p.type != ValueType::NOTYPE);
			std::string a = "_a[" + std::to_string(i) + "]";
			if (p.isVariadic) {
				lambdaStr += "        current_env->set(\"" + p.name + "\", " + a + ", false, true);\n";
			} else if (p.isKwargs) {
				lambdaStr += "        current_env->set(\"" + p.name + "\", " + a + ", false, " + (p.isConst ? "true" : "false") + ");\n";
			} else if (p.mode == CopyMode::REF) {
				lambdaStr += "        if (" + a + ".type == ValueType::REFERENCE && " + a + ".get_ptr_safe()) {\n";
				lambdaStr += "            __y_bind_refparam(current_env, \"" + p.name + "\", " + a + ", " + (isLocked ? "true" : "false") + ", " + (p.isConst ? "true" : "false") + ");\n";
				lambdaStr += "        } else {\n";
				lambdaStr += "            current_env->set(\"" + p.name + "\", " + a + ", " + (isLocked ? "true" : "false") + ", " + (p.isConst ? "true" : "false") + ");\n";
				lambdaStr += "        }\n";
			} else {
				lambdaStr += "        current_env->set(\"" + p.name + "\", " + a + ", " + (isLocked ? "true" : "false") + ", " + (p.isConst ? "true" : "false") + ");\n";
			}
		}

		bool oldReturnsConst = currentFuncReturnsConst;
		bool oldReturnsRef = currentFuncReturnsRef;
		std::string oldNativeReturnType = currentFuncNativeReturnType;
		Expr *oldDefaultRet = currentFuncDefaultRet;
		auto oldNativeScopes = nativeScopes;
		auto oldEnvScopes = envScopeStack; // the lambda has its own Env
		envScopeStack.clear();
		auto oldTries = std::move(tryStack); // a return in the body leaves this function, not the tries around its definition
		tryStack.clear();
		funcDepth++;
		currentFuncReturnsConst = lambda->returnsConst;
		currentFuncReturnsRef = lambda->returnsRef;
		currentFuncNativeReturnType = "Value"; // the generated C++ lambda always returns Value
		currentFuncDefaultRet = lambda->defaultRetArgs.empty() ? nullptr : lambda->defaultRetArgs[0];
		nativeScopes = {{}};
		for (const auto &p : lambda->params)
			bindPlain(p.name);

		// Body
		string saved_output = output;
		output = ""; // Temporary redirect

		for (auto stmt : lambda->body) {
			transpileStmt(stmt);
		}
		ReturnStmt fallOff(nullptr); // None, or the declared default
		transpileStmt(&fallOff);

		string bodyOutput = output;
		output = saved_output; // Restore

		constScopes.pop_back();
		currentFuncReturnsConst = oldReturnsConst;
		currentFuncReturnsRef = oldReturnsRef;
		currentFuncNativeReturnType = oldNativeReturnType;
		currentFuncDefaultRet = oldDefaultRet;
		nativeScopes = oldNativeScopes;
		envScopeStack = oldEnvScopes;
		tryStack = std::move(oldTries);
		funcDepth--;

		lambdaStr += bodyOutput;
		if (memoLambda)
			lambdaStr += "        }();\n        __memo[_memo_key] = _memo_res;\n        return _memo_res;\n";
		lambdaStr += "    })";
		return lambdaStr;
	}
	case ExprType::METHOD_CALL: {
		auto mc = static_cast<MethodCallExpr *>(e);
		string objStr = "__y_val(" + transpileExpr(mc->object) + ")";
		if (mc->object->type == ExprType::VAR) { // a const receiver keeps its flag: a method that may mutate is refused
			const std::string &rn = static_cast<VarExpr *>(mc->object)->name;
			auto *rv = lookupNativeVar(rn);
			if ((rv ? rv->isConst : lookupConst(rn) != nullptr))
				objStr = "__y_const(" + objStr + ")";
		}
		string argsStr = "";
		bool hasSpread = false;
		for (size_t i = 0; i < mc->args.size(); i++) {
			if (mc->args[i] && mc->args[i]->type == ExprType::SPREAD) { // `o.f(*xs, **d)`: the elements join the argument list
				auto sp = static_cast<SpreadExpr *>(mc->args[i]);
				argsStr += "__y_spread_marker(" + std::string(sp->isDict ? "2" : "1") + ", __y_val(" + transpileExpr(sp->expr) + "))";
				hasSpread = true;
			} else
				argsStr += "__y_val(" + transpileExpr(mc->args[i]) + ")";
			if (i < mc->args.size() - 1)
				argsStr += ", ";
		}
		std::string op = newOp("OP_INVOKE", 1 + (int)mc->args.size(), mc->method, std::to_string(mc->args.size()), e->line, e->col);
		if (hasSpread)
			return "__y_invoke(" + op + ", " + objStr + ", __y_spread_args({" + argsStr + "}, " + std::to_string(e->line) + ", " + std::to_string(e->col) + "))";
		return "__y_invoke(" + op + ", " + objStr + ", {" + argsStr + "})";
	}
	case ExprType::INDEX: {
		auto idx = static_cast<IndexExpr *>(e);
		string baseStr = "__y_val(" + transpileExpr(idx->base) + ")";
		if (idx->base->type == ExprType::VAR && !mayHaveEffects(idx->index) && baseStr.rfind("__y_val(__y_rd(", 0) == 0)
			baseStr = baseStr.substr(8, baseStr.size() - 9); // a boxed local read in place: nothing can change it before the lookup, so no copy
		string idxStr = operand(idx->index);
		return "__y_get_index(" + baseStr + ", " + idxStr + ", " + std::to_string(e->line) + ", " + std::to_string(e->col) + ")";
	}
	case ExprType::LIST: {
		auto lst = static_cast<ListExpr *>(e);
		string s = "Value::List(std::vector<Value>{";
		for (size_t i = 0; i < lst->elements.size(); i++) {
			s += "__y_val(" + transpileExpr(lst->elements[i]) + ")";
			if (i < lst->elements.size() - 1)
				s += ", ";
		}
		s += "})";
		return s;
	}
	case ExprType::INC_DEC: {
		auto incDec = static_cast<IncDecExpr *>(e);
		if (incDec->expr->type == ExprType::VAR) {
			auto varExpr = static_cast<VarExpr *>(incDec->expr);
			if (auto *nv = lookupNativeVar(varExpr->name)) {
				std::string cpp = nv->cppName.empty() ? varExpr->name : nv->cppName;
				std::string op = incDec->isIncrement ? "++" : "--";
				if (nv->cppType == "Value") {
					std::string helper = incDec->isIncrement ? (stmtIncDec ? "__y_inc_stmt" : "__y_inc") : "__y_dec";
					if (incDec->isPrefix || stmtIncDec)
						return "[&]() { Value tmp = " + helper + "(__y_rd(" + cpp + ")); __y_assign_local(" + cpp + ", tmp); return tmp; }()";
					return std::string("[&]() { Value old; Value tmp = __y_incdec_post(__y_rd(") + cpp + "), " + (incDec->isIncrement ? "true" : "false") + ", old); __y_assign_local(" + cpp + ", tmp); return old; }()";
				}
				if (baseCppType(nv->cppType) == "long long") { // a native int never wraps: the VM's overflow error (it would grow into a BigInt)
					const bool named = nv->cppType == "long long" && nv->si.spec == "int()"; // `let y: int`: the error names y; a reference does not
					const std::string fn = std::string(incDec->isIncrement ? "add" : "sub");
					const std::string step = (named ? "__y_ckn_" : "__y_ck_") + fn + "(" + cpp + ", 1LL" + (named ? ", " + cppStr(varExpr->name) : "") + ")";
					if (incDec->isPrefix || stmtIncDec)
						return "(" + cpp + " = " + step + ")";
					return "[&]() { long long _o = " + cpp + "; " + cpp + " = " + step + "; return _o; }()";
				}
				return incDec->isPrefix ? "(" + op + cpp + ")" : "(" + cpp + op + ")";
			}
			string varName = "\"" + varExpr->name + "\"";
			string helper = incDec->isIncrement ? (stmtIncDec ? "__y_inc_stmt" : "__y_inc") : "__y_dec";
			std::string chk; // `let y: int`: a result that leaves the declared type is the VM's type mismatch
			if (const SpecInfo *si = findSpec(varExpr->name))
				chk = "tmp = __y_typed(tmp, " + specRef(si->spec) + ", " + cppStr(si->owner.empty() ? varExpr->name : si->owner) + "); ";
			if (incDec->isPrefix || stmtIncDec) {
				return "[&]() { Value tmp = " + helper + "(__y_get(current_env, " + varName + ")); " + chk + "__y_assign(current_env, " + varName + ", tmp); return tmp; }()";
			} else {
				return std::string("[&]() { Value old; Value tmp = __y_incdec_post(__y_get(current_env, ") + varName + "), " + (incDec->isIncrement ? "true" : "false") + ", old); " + chk + "__y_assign(current_env, " + varName + ", tmp); return old; }()";
			}
		}
		if (incDec->expr->type == ExprType::GET) {
			auto g = static_cast<GetExpr *>(incDec->expr);
			std::string op = newOp("OP_INC_PROPERTY", 1, g->name, std::string(incDec->isIncrement ? "1" : "0") + ", " + (incDec->isPrefix ? "1" : "0"), e->line, e->col);
			return "__y_get_prop(" + op + ", __y_val(" + transpileExpr(g->object) + "))";
		}
		if (incDec->expr->type == ExprType::INDEX) { // xs[i]++ : the VM's OP_INC_INDEX
			auto ix = static_cast<IndexExpr *>(incDec->expr);
			std::string op = newOp("OP_INC_INDEX", 2, "", std::string(incDec->isIncrement ? "1" : "0") + ", " + (incDec->isPrefix ? "1" : "0"), e->line, e->col);
			return "__y_op2(" + op + ", __y_val(" + transpileExpr(ix->base) + "), __y_val(" + transpileExpr(ix->index) + "))";
		}
		return "Value::None() /* Unsupported IncDec expr */";
	}
	case ExprType::DICT: {
		auto dict = static_cast<DictExpr *>(e);
		string s = "__y_dict_lit({";
		for (size_t i = 0; i < dict->items.size(); i++) {
			s += "{__y_val(" + transpileExpr(dict->items[i].first) + "), __y_val(" + transpileExpr(dict->items[i].second) + ")}";
			if (i < dict->items.size() - 1)
				s += ", ";
		}
		s += "})";
		return s;
	}
	case ExprType::OWNERSHIP: {
		auto o = static_cast<OwnershipExpr *>(e);
		if (o->mode == CopyMode::REF) {
			if (auto v = dynamic_cast<VarExpr *>(o->expr)) {
				return "__y_make_ref(current_env, \"" + v->name + "\")";
			} else if (auto idx = dynamic_cast<IndexExpr *>(o->expr)) {
				return "__y_ref_index(__y_val(" + transpileExpr(idx->base) + "), __y_val(" + transpileExpr(idx->index) + "))";
			} else if (auto g = dynamic_cast<GetExpr *>(o->expr)) { // @obj.field
				std::string op = newOp("OP_REF_PROPERTY", 1, g->name, "", e->line, e->col);
				return "__y_get_prop(" + op + ", __y_val(" + transpileExpr(g->object) + "))";
			}
		} else if (o->mode == CopyMode::DEEP) {
			return "__y_deep(__y_val(" + transpileExpr(o->expr) + "))";
		}
		return transpileExpr(o->expr);
	}
	case ExprType::BINARY: {
		auto bin = static_cast<BinExpr *>(e);
		if (needsOrder(bin)) { // both operands call user code: evaluate them in source order, then apply the operator to the two temporaries
			VarExpr phl("\x01L"), phr("\x01R");
			BinExpr tmp(&phl, &phr, bin->op);
			std::string lt = exprType(bin->left, false), rt = exprType(bin->right, false);
			if ((lt == "long long" || lt == "double") && (rt == "long long" || rt == "double") && !nativeScopes.empty()) {
				// both operands are native (calls of typed functions): keep the temporaries unboxed
				auto &top = nativeScopes.back();
				auto oldL = top.find("\x01L"), oldR = top.find("\x01R");
				bool hadL = oldL != top.end(), hadR = oldR != top.end();
				NativeVar sl = hadL ? oldL->second : NativeVar(), sr = hadR ? oldR->second : NativeVar();
				top["\x01L"] = {lt, false, false, "_sl"};
				top["\x01R"] = {rt, false, false, "_sr"};
				std::string nbody = transpileExpr(&tmp);
				if (hadL) top["\x01L"] = sl; else top.erase("\x01L");
				if (hadR) top["\x01R"] = sr; else top.erase("\x01R");
				return "[&]() -> Value { " + lt + " _sl = " + transpileExpr(bin->left) + "; " + rt + " _sr = " + transpileExpr(bin->right) + "; return __y_val(" + nbody + "); }()";
			}
			std::string body = transpileExpr(&tmp);
			return "[&]() -> Value { Value _sl = __y_val(" + transpileExpr(bin->left) + "); Value _sr = __y_val(" + transpileExpr(bin->right) + "); return __y_val(" + body + "); }()";
		}
		if (isNativeType(exprType(e, false)))
			return emitNative(e, false);
		if (bin->op == TokenType::MINUS && bin->unary) // an object answers with __negative__
			return "__y_neg(__y_val(" + transpileExpr(bin->right) + "))";
		if (!bin->left && bin->op == TokenType::NOT) {
			return "Value::Bool(!__y_is_truthy(" + transpileExpr(bin->right) + "))";
		}
		if (!bin->left && bin->op == TokenType::BITWISE_NOT) {
			return "__y_bitnot(__y_val(" + transpileExpr(bin->right) + "))";
		}
		string left = operand(bin->left);
		string right = operand(bin->right);
		switch (bin->op) {
		case TokenType::PLUS:
			return "__y_add(" + left + ", " + right + ")";
		case TokenType::MINUS:
			return "__y_sub(" + left + ", " + right + ")";
		case TokenType::STAR:
			return "__y_mul(" + left + ", " + right + ")";
		case TokenType::SLASH:
			return "__y_div(" + left + ", " + right + ")";
		case TokenType::EQ:
			return "__y_veq(" + left + ", " + right + ")";
		case TokenType::NEQ:
			return "__y_vneq(" + left + ", " + right + ")";
		case TokenType::STRICT_EQ:
			return "__y_vseq(" + left + ", " + right + ")";
		case TokenType::STRICT_NEQ:
			return "__y_vsneq(" + left + ", " + right + ")";
		case TokenType::LT:
			return "__y_vlt(" + left + ", " + right + ")";
		case TokenType::LTE:
			return "__y_vlte(" + left + ", " + right + ")";
		case TokenType::GT:
			return "__y_vgt(" + left + ", " + right + ")";
		case TokenType::GTE:
			return "__y_vgte(" + left + ", " + right + ")";
		case TokenType::AND: // `a and b` is a if a is falsy, else b (an operand, not a bool), and b is not evaluated for a falsy a
			return "([&]() -> Value { Value _l = __y_val(" + left + "); if (!__y_is_truthy(_l)) return _l; return __y_val(" + right + "); })()";
		case TokenType::OR:
			return "([&]() -> Value { Value _l = __y_val(" + left + "); if (__y_is_truthy(_l)) return _l; return __y_val(" + right + "); })()";
		case TokenType::FLOOR_DIV:
			return "__y_binop(TokenType::FLOOR_DIV, __y_val(" + left + "), __y_val(" + right + "))";
		case TokenType::MOD:
			return "__y_binop(TokenType::MOD, __y_val(" + left + "), __y_val(" + right + "))";
		case TokenType::POW:
			return "__y_binop(TokenType::POW, __y_val(" + left + "), __y_val(" + right + "))";
		case TokenType::BITWISE_AND:
			return "__y_binop(TokenType::BITWISE_AND, __y_val(" + left + "), __y_val(" + right + "))";
		case TokenType::BITWISE_OR:
			return "__y_binop(TokenType::BITWISE_OR, __y_val(" + left + "), __y_val(" + right + "))";
		case TokenType::BITWISE_XOR:
			return "__y_binop(TokenType::BITWISE_XOR, __y_val(" + left + "), __y_val(" + right + "))";
		case TokenType::BITWISE_SHL:
			return "__y_binop(TokenType::BITWISE_SHL, __y_val(" + left + "), __y_val(" + right + "))";
		case TokenType::BITWISE_SHR:
			return "__y_binop(TokenType::BITWISE_SHR, __y_val(" + left + "), __y_val(" + right + "))";
		case TokenType::IS_IN:
			return "Value::Bool(__y_is_in(__y_val(" + left + "), __y_val(" + right + ")))";
		case TokenType::IS_NOT_IN:
			return "Value::Bool(__y_is_not_in(__y_val(" + left + "), __y_val(" + right + ")))";
		case TokenType::IS:
		case TokenType::IS_NOT: {
			bool neg = bin->op == TokenType::IS_NOT;
			if (bin->left && bin->right && bin->left->type == ExprType::STRING && bin->right->type == ExprType::STRING && static_cast<StringExpr *>(bin->left)->val == static_cast<StringExpr *>(bin->right)->val)
				return std::string("Value::Bool(") + (neg ? "false" : "true") + ")"; // equal literals are one constant in the VM's chunk
			return std::string("Value::Bool(") + (neg ? "!" : "") + "__y_is(__y_val(" + left + "), __y_val(" + right + ")))";
		}
		case TokenType::XOR: // no short circuit: both sides are evaluated, left first (a braced list is evaluated in order)
			return "__y_logic(0, std::array<Value, 2>{__y_val(" + left + "), __y_val(" + right + ")})";
		case TokenType::NXOR:
			return "__y_logic(1, std::array<Value, 2>{__y_val(" + left + "), __y_val(" + right + ")})";
		case TokenType::NAND:
			return "__y_logic(2, std::array<Value, 2>{__y_val(" + left + "), __y_val(" + right + ")})";
		case TokenType::NOR:
			return "__y_logic(3, std::array<Value, 2>{__y_val(" + left + "), __y_val(" + right + ")})";
		case TokenType::COLON:
			return "Value::Paired({ {__y_val(" + left + "), __y_val(" + right + ")} })";
		default:
			break;
		}
		return "__y_binop(TokenType::PLUS, __y_val(" + left + "), __y_val(" + right + "))";
	}
	case ExprType::TUPLE: {
		auto tup = static_cast<TupleExpr *>(e);
		string s = "__y_tuple_lit(std::vector<Value>{";
		for (size_t i = 0; i < tup->elements.size(); i++) {
			s += "__y_val(" + transpileExpr(tup->elements[i]) + ")";
			if (i < tup->elements.size() - 1)
				s += ", ";
		}
		s += "})";
		return s;
	}
	case ExprType::VECTOR:
	case ExprType::SET: {
		const auto &els = e->type == ExprType::VECTOR ? static_cast<VectorExpr *>(e)->elements : static_cast<SetExpr *>(e)->elements;
		std::string items;
		for (size_t i = 0; i < els.size(); i++)
			items += (i ? ", " : "") + std::string("__y_val(") + transpileExpr(els[i]) + ")";
		if (e->type == ExprType::VECTOR)
			return "Value::Vector(std::vector<Value>{" + items + "})";
		return "__y_set_lit({" + items + "})";
	}
	case ExprType::TERNARY: {
		auto t = static_cast<TernaryExpr *>(e);
		if (isNativeType(exprType(e, false)))
			return "(" + transpileCond(t->condition) + " ? " + emitNative(t->trueBranch, false) + " : " + emitNative(t->falseBranch, false) + ")";
		return "(" + transpileCond(t->condition) + " ? __y_val(" + transpileExpr(t->trueBranch) + ") : __y_val(" + transpileExpr(t->falseBranch) + "))";
	}
	case ExprType::RANGE: {
		auto r = static_cast<RangeExpr *>(e);
		std::string step = r->step ? "__y_val(" + transpileExpr(r->step) + ")" : "Value::Int(1LL)";
		return "__y_range(__y_val(" + transpileExpr(r->start) + "), __y_val(" + transpileExpr(r->end) + "), " + step + ", " +
				 (r->startInclusive ? "true" : "false") + ", " + (r->endInclusive ? "true" : "false") + ")";
	}
	case ExprType::SLICE: {
		auto sl = static_cast<SliceExpr *>(e);
		auto part = [&](Expr *x) { return x ? "__y_val(" + transpileExpr(x) + ")" : std::string("Value::None()"); };
		return "__y_slice(" + part(sl->start) + ", " + part(sl->end) + ", " + part(sl->step) + ")";
	}
	case ExprType::COMPREHENSION: {
		// same as the VM: the clauses (`for` / `if`, in source order) nest; each `for` iterates the stream and binds its
		// variable(s) in a fresh scope, the innermost body collects
		auto c = static_cast<CompExpr *>(e);
		bool isDict = c->typeToken == TokenType::LBRACE && c->valueExpr;
		bool isSet = c->typeToken == TokenType::LBRACE && !isDict;
		std::vector<CompClause> clauses;
		{
			CompClause f;
			f.var = c->varName;
			f.iterable = c->iterable;
			clauses.push_back(f);
			if (c->filter) {
				CompClause g;
				g.cond = c->filter;
				clauses.push_back(g);
			}
			clauses.insert(clauses.end(), c->rest.begin(), c->rest.end());
		}
		beginScope("");
		const bool simpleComp = c->rest.empty() && c->varName.find(',') == std::string::npos; // one variable, at most one `if`: the variable is a C++ local
		std::string compVar;
		for (const auto &cl : clauses) {
			if (cl.var.empty())
				continue;
			g_fnNames.insert(cl.var.substr(0, cl.var.find(',')));
			size_t comma = cl.var.find(',');
			if (simpleComp) {
				compVar = getUniqueVar("y_" + cl.var);
				nativeScopes.back()[cl.var] = {"Value", false, false, compVar}; // no Env per element
			} else if (comma == std::string::npos) {
				nativeScopes.back()[cl.var] = {"", false, false}; // the loop variable lives in current_env
			} else {
				nativeScopes.back()[cl.var.substr(0, comma)] = {"", false, false};
				nativeScopes.back()[cl.var.substr(comma + 1)] = {"", false, false};
			}
		}
		std::string code;
		std::string closes;
		int level = 0;
		for (const auto &cl : clauses) {
			if (!cl.var.empty()) {
				std::string it = "_it" + std::to_string(level++);
				size_t comma = cl.var.find(',');
				if (simpleComp) {
					code += "        for (const Value &" + it + " : __y_iter_vector(__y_val(" + transpileExpr(cl.iterable) + "))) {\n";
					code += "        Value " + compVar + " = " + it + ";\n";
				} else if (comma == std::string::npos) {
					code += "        for (const Value &" + it + " : __y_iter_vector(__y_val(" + transpileExpr(cl.iterable) + "))) {\n";
					code += "        EnvRestorer _comp_env" + it + "(current_env);\n";
					code += "        current_env->set(" + cppStr(cl.var) + ", " + it + ", false, false);\n";
				} else {
					code += "        for (const auto &" + it + " : __y_pair_items(__y_val(" + transpileExpr(cl.iterable) + "))) {\n";
					code += "        EnvRestorer _comp_env" + it + "(current_env);\n";
					code += "        current_env->set(" + cppStr(cl.var.substr(0, comma)) + ", " + it + ".first, false, false);\n";
					code += "        current_env->set(" + cppStr(cl.var.substr(comma + 1)) + ", " + it + ".second, false, false);\n";
				}
				closes += "        }\n";
			} else {
				code += "        if (" + transpileCond(cl.cond) + ") {\n";
				closes += "        }\n";
			}
		}
		if (isDict)
			code += "        _out[__y_val(" + transpileExpr(c->expression) + ")] = __y_val(" + transpileExpr(c->valueExpr) + ");\n";
		else if (isSet)
			code += "        _out.insert(__y_val(" + transpileExpr(c->expression) + "));\n";
		else
			code += "        _out.push_back(__y_val(" + transpileExpr(c->expression) + "));\n";
		endScope(false);
		std::string container = isDict ? "std::unordered_map<Value, Value, ValueHash, ValueEqual>" : isSet ? "std::unordered_set<Value, ValueHash, ValueEqual>" : "std::vector<Value>";
		std::string make = isDict ? "Value::Dict(_out)" : isSet ? "Value::Set(_out)" : c->typeToken == TokenType::LPAREN ? "Value::Tuple(_out)" : c->typeToken == TokenType::LT ? "Value::Vector(_out)" : "Value::List(_out)";
		return "([&]() -> Value {\n        " + container + " _out;\n" + code + closes + "        return " + make + ";\n    })()";
	}
	case ExprType::FSTRING: {
		auto fs = static_cast<FStringExpr *>(e);
		string s = "([&]() -> Value { std::string _res = \"\"; ";
		for (auto part : fs->parts) {
			s += "_res += valueToString(__y_val(" + transpileExpr(part) + ")); ";
		}
		s += "return Value::String(_res); })()";
		return s;
	}
	case ExprType::GET: {
		auto g = static_cast<GetExpr *>(e);
		if (g->name == "line" || g->name == "col")
			g_usesPos = true;
		std::string op = newOp("OP_GET_PROPERTY", 1, g->name, "", e->line, e->col);
		return "__y_get_prop(" + op + ", __y_val(" + transpileExpr(g->object) + "))";
	}
	case ExprType::OMIT_MARKER_EXPR:
		return "Value::Omit()"; // an argument left out: the callee's default applies
	default:
		unsupportedAt("this expression", e->line, e->col);
		return "Value::None() /* Unimplemented Expr */";
	}
}

std::string CppTranspiler::transpileCond(Expr *e) {
	if (!e)
		return "true";

	if (exprType(e, false) == "bool")
		return emitNative(e, false);
	if (e->type == ExprType::BINARY) {
		auto bin = static_cast<BinExpr *>(e);
		string left = operand(bin->left);
		string right = operand(bin->right);
		switch (bin->op) {
		case TokenType::LT:
			return "__y_lt(" + left + ", " + right + ")";
		case TokenType::LTE:
			return "__y_lte(" + left + ", " + right + ")";
		case TokenType::GT:
			return "__y_gt(" + left + ", " + right + ")";
		case TokenType::GTE:
			return "__y_gte(" + left + ", " + right + ")";
		case TokenType::EQ:
			return "__y_eq(" + left + ", " + right + ")";
		case TokenType::NEQ:
			return "__y_neq(" + left + ", " + right + ")";
		case TokenType::STRICT_EQ:
			return "__y_strict_eq(" + left + ", " + right + ")";
		case TokenType::STRICT_NEQ:
			return "__y_strict_neq(" + left + ", " + right + ")";
		case TokenType::AND:
			return "(" + transpileCond(bin->left) + " && " + transpileCond(bin->right) + ")";
		case TokenType::OR:
			return "(" + transpileCond(bin->left) + " || " + transpileCond(bin->right) + ")";
		case TokenType::IS_IN:
			return "__y_is_in(__y_val(" + left + "), __y_val(" + right + "))";
		case TokenType::IS_NOT_IN:
			return "__y_is_not_in(__y_val(" + left + "), __y_val(" + right + "))";
		case TokenType::IS:
		case TokenType::IS_NOT: {
			bool neg = bin->op == TokenType::IS_NOT;
			if (bin->left && bin->right && bin->left->type == ExprType::STRING && bin->right->type == ExprType::STRING && static_cast<StringExpr *>(bin->left)->val == static_cast<StringExpr *>(bin->right)->val)
				return neg ? "false" : "true";
			return std::string(neg ? "!" : "") + "__y_is(__y_val(" + left + "), __y_val(" + right + "))";
		}
		default:
			break;
		}
	}
	if (e->type == ExprType::BOOL) {
		auto b = static_cast<BoolExpr *>(e);
		return b->value ? "true" : "false";
	}
	return "__y_is_truthy(" + transpileExpr(e) + ")";
}

// the code of a finally block, in its own scope
void CppTranspiler::emitFinallyBlock(const std::vector<Stmt *> &body) {
	output += "    {\n";
	output += beginScope("env_restorer");
	for (auto stmt : body)
		transpileStmt(stmt);
	endScope(true);
	output += "    }\n";
}

// The finally code of the open tries (innermost first) while `go(ctx, a, b)` holds, as C++ text: each is marked as run before its
// code (an error from it must not run it a second time). The finally code is transpiled with only the tries outside its own open.
std::string CppTranspiler::unwindTries(size_t, bool (*go)(const TryCtx &, size_t, size_t), size_t a, size_t b) {
	std::string code, saved = output;
	auto savedTries = tryStack;
	output = "";
	for (size_t k = tryStack.size(); k-- > 0 && go(savedTries[k], a, b);) {
		output += "    " + savedTries[k].flag + " = true;\n";
		tryStack.resize(k);
		emitFinallyBlock(*savedTries[k].finallyBody);
	}
	code = output;
	output = saved;
	tryStack = savedTries;
	return code;
}

// `return` inside a try with finally: the value is computed first, then the finally code of every open try runs, then it returns
void CppTranspiler::wrapReturn(size_t start) {
	std::string text = output.substr(start);
	output.resize(start);
	std::string unwind = unwindTries(0, [](const TryCtx &, size_t, size_t) { return true; }, 0, 0);
	size_t p;
	// the shape of the return just emitted was recorded by the emitter (lastRetKind): the text holds user strings, so it is never searched for markers
	if (lastRetKind == 'T') {
		output += text;
	} else if (lastRetKind == 'V' || currentFuncNativeReturnType == "void") {
		p = text.rfind("return;"); // the statement ends with it
		output += p == std::string::npos ? text : text.substr(0, p) + unwind + text.substr(p);
	} else if (lastRetKind == 'C') {
		p = text.rfind("return _retVal;"); // the last one in the text is the emitted one
		output += text.substr(0, p) + unwind + text.substr(p);
	} else if ((p = text.find("return ")) == text.find_first_not_of(' ')) { // `    return EXPR;`: the emitted keyword leads the text
		std::string expr = text.substr(p + 7, text.rfind(';') - p - 7), rv = getUniqueVar("_retv");
		if (currentFuncNativeReturnType.find('&') != std::string::npos) // a reference result is read after the finally code
			output += unwind + text;
		else
			output += "    { " + currentFuncNativeReturnType + " " + rv + " = " + expr + ";\n" + unwind + "    return " + rv + "; }\n";
	} else {
		output += text;
	}
}

// the name `import Math` / `import "dir/f.ymm"` binds: the file name without directory and `.ymm` (as the VM's compiler derives it)
static std::string importModuleName(const std::string &path) {
	size_t slash = path.find_last_of("/\\");
	std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
	if (name.length() > 4 && name.compare(name.length() - 4, 4, ".ymm") == 0)
		name = name.substr(0, name.length() - 4);
	return name;
}

// an import of a file or an installed library: the VM's own OP_IMPORT (and the binding code the compiler
// emits after it) is compiled here and run at run time on transpiled_vm, so the module loader, const rules,
// idempotence and the circular-import error are the VM's
// local: the import is inside a function or block, its names become locals (see __y_run_import_scoped)
std::string CppTranspiler::emitVMImport(ImportStmt *imp, bool local) {
	Chunk ic;
	ByteCodeCompiler bc(&ic);
	bc.compileStmt(imp);
	bc.emitByte(OpCode::OP_NOTYPE, imp->line, 0);
	bc.emitByte(OpCode::OP_RETURN, imp->line, 0);
	std::string codeLit, constLit;
	for (uint8_t b : ic.code)
		codeLit += std::to_string((int)b) + ",";
	for (const Value &v : ic.constants)
		constLit += serializeValue(v) + ",";
	std::string line = std::to_string(imp->line), col = std::to_string(imp->col);
	std::string init = "static Chunk ic; if (ic.code.empty()) { ic.code = {" + codeLit + "}; ic.constants = {" + constLit + "}; ic.lines.assign(ic.code.size(), " + line +
		"); ic.columns.assign(ic.code.size(), " + col + "); } ";
	if (!local)
		return "    { " + init + "__y_run_import(ic); }\n";
	std::string names = imp->symbols.empty() ? importModuleName(imp->libName) : "";
	std::string bind;
	for (const auto &n : imp->symbols.empty() ? std::vector<std::string>{names} : imp->symbols) {
		bind += " __y_bind_import(_sc, current_env, " + cppStr(n) + ");";
		shadowWithEnv(n);
	}
	return "    { " + init + "auto _sc = __y_run_import_scoped(ic);" + bind + " }\n";
}

// Source positions of run-time errors. The VM stamps an error with the position of the instruction that raised it; the native helpers
// raise errors at 0:0. A program that reads `.line` / `.col` (g_usesPos) gets the VM's position: each operator, call and assignment is
// wrapped by __Y_AT / __Y_AT_STMT (defined in the generated file; they expand to nothing for every other program), and the innermost
// wrapper fills in a position that is still 0.
static bool wantsPosExpr(Expr *e) {
	if (e->type == ExprType::CALL)
		return true;
	if (e->type != ExprType::BINARY)
		return false;
	switch (static_cast<BinExpr *>(e)->op) {
	case TokenType::AND: case TokenType::OR: case TokenType::XOR: case TokenType::NXOR: case TokenType::NAND: case TokenType::NOR: case TokenType::COLON:
		return false;
	default:
		return true;
	}
}
std::string CppTranspiler::emitNative(Expr *e, bool checked) {
	std::string code = emitNativeRaw(e, checked);
	if (!wantsPosExpr(e) || e->type == ExprType::CALL)
		return code;
	if (!g_ckName.empty()) { // an overflow of a store into a typed int is the store's error (its position), not the operator's
		TokenType op = static_cast<BinExpr *>(e)->op;
		if (op == TokenType::PLUS || op == TokenType::MINUS || op == TokenType::STAR)
			return code;
	}
	return "__Y_AT(" + std::to_string(e->line) + ", " + std::to_string(e->col) + ", " + code + ")";
}
std::string CppTranspiler::transpileExpr(Expr *e) {
	std::string code = transpileExprRaw(e);
	if (!e || !wantsPosExpr(e) || code.empty())
		return code;
	return "__Y_AT(" + std::to_string(e->line) + ", " + std::to_string(e->col) + ", " + code + ")";
}
void CppTranspiler::transpileStmt(Stmt *s) {
	if (!s || s->type != StmtType::ASSIGN) {
		transpileStmtRaw(s);
		return;
	}
	size_t mark = output.size();
	transpileStmtRaw(s);
	std::string text = output.substr(mark);
	output.resize(mark);
	output += "    __Y_AT_STMT(" + std::to_string(s->line) + ", " + std::to_string(s->col) + ", {\n" + text + "    })\n";
}

void CppTranspiler::transpileStmtRaw(Stmt *s) {
	if (!s)
		return;
	struct TopGuard {
		int &n;
		bool on;
		TopGuard(int &c, bool o) : n(c), on(o) { if (on) n++; }
		~TopGuard() { if (on) n--; }
	} topGuard(topCode, funcDepth == 0 && s->type != StmtType::FUNC && s->type != StmtType::CLASS);
	if (s->type == StmtType::RETURN && !tryStack.empty() && !wrappingReturn) {
		size_t start = output.size();
		wrappingReturn = true;
		transpileStmt(s);
		wrappingReturn = false;
		wrapReturn(start);
		return;
	}


	switch (s->type) {
	case StmtType::LET: {
		auto let = static_cast<LetStmt *>(s);
		if (let->name.rfind("self.", 0) == 0 || let->name.rfind("obj.", 0) == 0) {
			transpileFieldLet(let);
			break;
		}
		auto declIt = letDecl.find(s);
		if (!let->isConst && declIt != letDecl.end() && !nativeScopes.empty() && (!let->spec || decls[declIt->second].kind == LocalDecl::NATIVE) &&
			 (decls[declIt->second].kind == LocalDecl::NATIVE || decls[declIt->second].kind == LocalDecl::VALUE)) {
			const LocalDecl &d = decls[declIt->second];
			std::string cpp = getUniqueVar("y_" + let->name); // a fresh name per `let`: a redeclaration may change type
			if (d.kind == LocalDecl::NATIVE) {
				std::string conv = d.type == "long long" ? "__y_to_int" : d.type == "double" ? "__y_to_float" : "__y_to_bool";
				std::string val = exprType(let->value, false) == d.type ? emitNative(let->value, false) : conv + "(" + transpileExpr(let->value) + ")";
				output += "    " + d.type + " " + cpp + " = " + val + ";\n";
			} else {
				std::string val = let->value ? letValue(let->value, transpileExpr(let->value)) : "Value::NoType()";
				output += "    Value " + cpp + " = __y_val(" + val + ");\n";
			}
			nativeScopes.back()[let->name] = {d.kind == LocalDecl::NATIVE ? d.type : "Value", false, false, cpp, d.kind == LocalDecl::NATIVE && let->isLocked};
			shadowConst(let->name);
			if (let->spec)
				setSpec(let->name, SpecInfo{let->spec->str(), "", let->isLocked}); // stores that overflow name the variable like the Env path does
			else
				bindPlain(let->name);
			inheritRefSpec(this, let);
			break;
		}
		if (let->isConst && let->value) {
			shadowWithEnv(let->name);
			std::string cppVar = getUniqueVar("c_" + let->name);
			if (let->value->type == ExprType::NUMBER) {
				auto num = static_cast<NumberExpr *>(let->value);
				if (num->isFloat) {
					declConst("double", cppVar, emitNative(num, false));
					output += "    current_env->set(\"" + let->name + "\", Value::Float(" + cppVar + "), true, true);\n";
					constScopes.back()[let->name] = {cppVar, ConstType::FLOAT, true};
				} else {
					std::string rawVal = !num->raw.empty() ? num->raw : to_string((long long)num->val);
					bool isBig = false;
					try {
						stoll(rawVal);
					} catch (...) {
						isBig = true;
					}
					if (!isBig) {
						declConst("long long", cppVar, rawVal + "LL");
						output += "    current_env->set(\"" + let->name + "\", Value::Int(" + cppVar + "), true, true);\n";
						constScopes.back()[let->name] = {cppVar, ConstType::INT, true};
					} else {
						declConst("Value", cppVar, "Value::BigInt(\"" + rawVal + "\")");
						output += "    current_env->set(\"" + let->name + "\", " + cppVar + ", true, true);\n";
						constScopes.back()[let->name] = {cppVar, ConstType::VALUE, false};
					}
				}
			} else if (let->value->type == ExprType::BOOL) {
				auto b = static_cast<BoolExpr *>(let->value);
				std::string bStr = b->value ? "true" : "false";
				declConst("bool", cppVar, bStr);
				output += "    current_env->set(\"" + let->name + "\", Value::Bool(" + cppVar + "), true, true);\n";
				constScopes.back()[let->name] = {cppVar, ConstType::BOOL, true};
			} else if (let->value->type == ExprType::STRING) {
				auto str = static_cast<StringExpr *>(let->value);
				declConst("std::string", cppVar, cppStr(str->val));
				output += "    current_env->set(\"" + let->name + "\", Value::String(" + cppVar + "), true, true);\n";
				constScopes.back()[let->name] = {cppVar, ConstType::STRING, false};
			} else {
				std::string valStr = letValue(let->value, transpileExpr(let->value));
				declConst("Value", cppVar, "__y_const(__y_val(" + valStr + "))");
				output += "    current_env->set(\"" + let->name + "\", " + cppVar + ", true, true);\n";
				constScopes.back()[let->name] = {cppVar, ConstType::VALUE, false};
			}
		} else {
			if (let->spec) { // `let x: int(5)`: declared default, the value must fit the type, a plain type locks the variable
				const TypeSpec *first = let->spec->alts.empty() ? let->spec.get() : nullptr;
				for (auto &alt : let->spec->alts)
					if (!first && !alt->defaults.empty())
						first = alt.get();
				std::string val;
				bool have = let->value != nullptr;
				if (have) {
					val = letValue(let->value, transpileExpr(let->value));
				} else if (first && !first->defaults.empty() && first->base != ValueType::DICT) {
					have = true;
					std::string items;
					for (Expr *d : first->defaults)
						items += (items.empty() ? "" : ", ") + std::string("__y_val(") + transpileExpr(d) + ")";
					switch (first->base) {
					case ValueType::LIST: val = "Value::List(std::vector<Value>{" + items + "})"; break;
					case ValueType::SET: val = "__y_set_lit({" + items + "})"; break;
					case ValueType::TUPLE: val = "Value::Tuple(std::vector<Value>{" + items + "})"; break;
					case ValueType::VECTOR: val = "Value::Vector(std::vector<Value>{" + items + "})"; break;
					default: val = transpileExpr(first->defaults[0]); break;
					}
				}
				bool lock = have && let->isLocked; // the VM locks only `:=`; a typed `let` is checked at its assignments (CHECK_TYPE)
				output += "    { Value _tv = " + (have ? "__y_val(" + val + ")" : std::string("Value::NoType()")) + "; ";
				if (have)
					output += "enforceType(_tv, " + specRef(let->spec->str()) + ", " + cppStr("'" + let->name + "'") + ", " + std::to_string(let->line) + ", " + std::to_string(let->col) + "); ";
				output += "current_env->set(" + cppStr(let->name) + ", _tv, " + (lock ? "true" : "false") + ", false); }\n";
				shadowWithEnv(let->name);
				setSpec(let->name, SpecInfo{let->spec->str(), "", let->isLocked});
				break;
			}
			string valStr = let->value ? letValue(let->value, transpileExpr(let->value)) : "Value::NoType()";
			output += "    __y_let(current_env, \"" + let->name + "\", __y_val(" + valStr + "), " +
						 (let->isLocked ? "true" : "false") + ", " +
						 (let->isConst ? "true" : "false") + ");\n";
			shadowWithEnv(let->name);
			bindPlain(let->name);
			inheritRefSpec(this, let);
		}
		break;
	}
	case StmtType::MULTI_LET: {
		auto ml = static_cast<MultiLetStmt *>(s);
		if (ml->unpack && !ml->values.empty() && ml->values[0]) { // one value unpacked into every name
			for (auto &n : ml->names) { shadowWithEnv(n); bindPlain(n); }
			output += "    { auto _un = __y_unpack(__y_val(" + transpileExpr(ml->values[0]) + "), " + std::to_string(ml->names.size()) + ", " + std::to_string(ml->line) + ", " + std::to_string(ml->col) + ");\n";
			for (size_t i = 0; i < ml->names.size(); i++)
				output += "    current_env->set(" + cppStr(ml->names[i]) + ", _un[" + std::to_string(i) + "], " + (ml->isLocked ? "true" : "false") + ", false);\n";
			output += "    }\n";
			break;
		}
		for (size_t i = 0; i < ml->names.size(); i++) {
			std::string name = ml->names[i];
			shadowWithEnv(name);
			Expr *val = (i < ml->values.size()) ? ml->values[i] : nullptr;
			bool isConst = (i < ml->isConsts.size()) ? ml->isConsts[i] : false;
			bool isLocked = ml->isLocked;
			if (isConst && val) {
				std::string cppVar = getUniqueVar("c_" + name);
				if (val->type == ExprType::NUMBER) {
					auto num = static_cast<NumberExpr *>(val);
					if (num->isFloat) {
						declConst("double", cppVar, emitNative(num, false));
						output += "    current_env->set(\"" + name + "\", Value::Float(" + cppVar + "), true, true);\n";
						constScopes.back()[name] = {cppVar, ConstType::FLOAT, true};
					} else {
						std::string rawVal = !num->raw.empty() ? num->raw : to_string((long long)num->val);
						bool isBig = false;
						try {
							stoll(rawVal);
						} catch (...) {
							isBig = true;
						}
						if (!isBig) {
							declConst("long long", cppVar, rawVal + "LL");
							output += "    current_env->set(\"" + name + "\", Value::Int(" + cppVar + "), true, true);\n";
							constScopes.back()[name] = {cppVar, ConstType::INT, true};
						} else {
							declConst("Value", cppVar, "Value::BigInt(\"" + rawVal + "\")");
							output += "    current_env->set(\"" + name + "\", " + cppVar + ", true, true);\n";
							constScopes.back()[name] = {cppVar, ConstType::VALUE, false};
						}
					}
				} else if (val->type == ExprType::BOOL) {
					auto b = static_cast<BoolExpr *>(val);
					std::string bStr = b->value ? "true" : "false";
					declConst("bool", cppVar, bStr);
					output += "    current_env->set(\"" + name + "\", Value::Bool(" + cppVar + "), true, true);\n";
					constScopes.back()[name] = {cppVar, ConstType::BOOL, true};
				} else if (val->type == ExprType::STRING) {
					auto str = static_cast<StringExpr *>(val);
					declConst("std::string", cppVar, cppStr(str->val));
					output += "    current_env->set(\"" + name + "\", Value::String(" + cppVar + "), true, true);\n";
					constScopes.back()[name] = {cppVar, ConstType::STRING, false};
				} else {
					std::string valStr = transpileExpr(val);
					declConst("Value", cppVar, "__y_const(__y_val(" + valStr + "))");
					output += "    current_env->set(\"" + name + "\", " + cppVar + ", true, true);\n";
					constScopes.back()[name] = {cppVar, ConstType::VALUE, false};
				}
			} else if (i < ml->specs.size() && ml->specs[i] && !ml->unpack) { // `let a, b: int = 1, 2`: each typed name is checked like a single typed let
				const auto &sp = ml->specs[i];
				bool have = val != nullptr;
				std::string valCode = have ? transpileExpr(val) : "";
				if (!have) { // `let a: int(7), b: str("s")`: the declared default is the value
					const TypeSpec *first = sp->alts.empty() ? sp.get() : nullptr;
					for (auto &alt : sp->alts)
						if (!first && !alt->defaults.empty())
							first = alt.get();
					if (first && !first->defaults.empty() && first->base != ValueType::DICT) {
						have = true;
						std::string items;
						for (Expr *d : first->defaults)
							items += (items.empty() ? "" : ", ") + std::string("__y_val(") + transpileExpr(d) + ")";
						switch (first->base) {
						case ValueType::LIST: valCode = "Value::List(std::vector<Value>{" + items + "})"; break;
						case ValueType::SET: valCode = "__y_set_lit({" + items + "})"; break;
						case ValueType::TUPLE: valCode = "Value::Tuple(std::vector<Value>{" + items + "})"; break;
						case ValueType::VECTOR: valCode = "Value::Vector(std::vector<Value>{" + items + "})"; break;
						default: valCode = transpileExpr(first->defaults[0]); break;
						}
					}
				}
				bool lock = have && isLocked;
				output += "    { Value _tv = " + (have ? "__y_val(" + valCode + ")" : std::string("Value::NoType()")) + "; ";
				if (have)
					output += "enforceType(_tv, " + specRef(sp->str()) + ", " + cppStr("'" + name + "'") + ", " + std::to_string(ml->line) + ", " + std::to_string(ml->col) + "); ";
				output += "current_env->set(" + cppStr(name) + ", _tv, " + (lock ? "true" : "false") + ", false); }\n";
				bindPlain(name);
				setSpec(name, SpecInfo{sp->str(), "", false});
			} else {
				bindPlain(name);
				std::string valStr = val ? "__y_val(" + transpileExpr(val) + ")" : "Value::NoType()";
				output += "    current_env->set(\"" + name + "\", " + valStr + ", " +
							 (isLocked ? "true" : "false") + ", " +
							 (isConst ? "true" : "false") + ");\n";
			}
		}
		break;
	}
	case StmtType::ASSIGN: {
		auto assign = static_cast<AssignStmt *>(s);
		if (assign->op == TokenType::AND_EQ || assign->op == TokenType::OR_EQ || assign->op == TokenType::XOR_EQ) {
			// `x &= v` / `|=` / `^=` are logical (`x = x and v`, the operand semantics of and / or, a bool for xor)
			BinExpr logical(assign->target, assign->value, assign->op == TokenType::AND_EQ ? TokenType::AND : assign->op == TokenType::OR_EQ ? TokenType::OR : TokenType::XOR);
			AssignStmt plain(assign->target, TokenType::ASSIGN, &logical);
			plain.line = assign->line;
			plain.col = assign->col;
			transpileStmt(&plain);
			break;
		}
		if (assign->target->type == ExprType::VAR) {
			auto v = static_cast<VarExpr *>(assign->target);
			if (assign->op == TokenType::ASSIGN && assign->value && assign->value->type == ExprType::OWNERSHIP &&
				 static_cast<OwnershipExpr *>(assign->value)->mode == CopyMode::REF && !lookupConst(v->name)) {
				// `r = @y` rebinds the reference variable (a plain `r = 9` writes through it)
				auto *nv = lookupNativeVar(v->name);
				if (nv && nv->cppType == "Value" && !nv->isConst)
					output += "    __y_rebind(" + (nv->cppName.empty() ? v->name : nv->cppName) + ", __y_val(" + transpileExpr(assign->value) + "));\n";
				else if (!nv)
					output += "    __y_rebind_env(current_env, \"" + v->name + "\", __y_val(" + transpileExpr(assign->value) + "));\n";
				if (!nv || (nv->cppType == "Value" && !nv->isConst))
					break;
			}
			if (lookupConst(v->name)) {
				bool global = false; // a global const names itself in the error, a local one does not
				for (auto it = constScopes.rbegin(); it != constScopes.rend(); ++it)
					if (it->count(v->name)) {
						global = (std::next(it) == constScopes.rend());
						break;
					}
				output += "    throw ConstError(__y_const_msg(current_env, " + cppStr(v->name) + ", " + cppStr(global ? "Cannot assign to const variable '" + v->name + "'" : "Cannot assign to const variable") + "), 0, 0);\n";
				break;
			}
			if (auto *numOne = dynamic_cast<NumberExpr *>(assign->value)) { // `x += 1` / `x -= 1` act like `x++` / `x--` (the VM's OP_INCDEC): an object answers with __increment__
				auto *nv0 = lookupNativeVar(v->name);
				if ((assign->op == TokenType::PLUS_EQ || assign->op == TokenType::MINUS_EQ) && numOne->val == 1 && !numOne->isFloat && (!nv0 || nv0->cppType == "Value") && !(nv0 && nv0->isConst)) {
					IncDecExpr incDec(assign->target, assign->op == TokenType::PLUS_EQ, true);
					stmtIncDec = true;
					std::string code = transpileExpr(&incDec);
					stmtIncDec = false;
					output += "    " + code + ";\n";
					break;
				}
			}
			if (auto *nv = lookupNativeVar(v->name)) {
				if (nv->isConst) {
					output += "    throw ConstError(\"Cannot assign to const variable\", 0, 0);\n";
					break;
				}
				std::string cpp = nv->cppName.empty() ? v->name : nv->cppName;
				if (nv->cppType == "Value") {
					std::string val = "__y_val(" + (assign->op == TokenType::ASSIGN ? letValue(assign->value, transpileExpr(assign->value)) : transpileExpr(assign->value)) + ")"; // `b = a` copies like `let b = a`
					if (assign->op == TokenType::PLUS_EQ) { // `s += x` appends in place when nothing else holds the string
						output += "    __y_iadd_to(" + cpp + ", " + val + ");\n";
						break;
					}
					if (assign->op == TokenType::ASSIGN && nv->si.spec.size()) // a reference to a typed variable
						val = "__y_typed(" + val + ", " + specRef(nv->si.spec) + ", " + cppStr(nv->si.owner.empty() ? v->name : nv->si.owner) + ")";
					const char *helper = assign->op == TokenType::PLUS_EQ ? "__y_iadd" : assign->op == TokenType::MINUS_EQ ? "__y_isub" : assign->op == TokenType::STAR_EQ ? "__y_imul" : assign->op == TokenType::DIV_EQ ? "__y_idiv" : nullptr;
					if (helper)
						val = std::string(helper) + "(__y_rd(" + cpp + "), " + val + ")";
					else if (!compoundCall(assign->op, "x", "y").empty())
						val = compoundCall(assign->op, "__y_rd(" + cpp + ")", val);
					output += "    __y_assign_local(" + cpp + ", " + val + ");\n";
					break;
				}
				std::string bt = baseCppType(nv->cppType);
				if (isNativeType(bt) && (assign->op == TokenType::ASSIGN || compoundOp(assign->op) != TokenType::ASSIGN)) {
					BinExpr bin(assign->target, assign->value, compoundOp(assign->op));
					Expr *rhs = assign->op == TokenType::ASSIGN ? assign->value : &bin;
					if (exprType(rhs, true) == bt) { // stores into typed ints are overflow-checked, like the VM's type lock
						g_ckName = (nv->si.spec == "int()" && !(assign->op != TokenType::ASSIGN && nv->si.locked)) ? v->name : "";
						output += "    " + cpp + " = " + emitNative(rhs, true) + ";\n";
						g_ckName.clear();
						break;
					}
				}
				string valStr = transpileExpr(assign->value);
				if (nv->cppType == "long long" || nv->cppType == "long long&") {
					valStr = std::string(nv->cppType == "long long&" ? "__y_to_int_ref(" : "__y_to_int(") + valStr + ")";
				} else if (nv->cppType == "double" || nv->cppType == "double&") {
					valStr = "__y_to_float(" + valStr + ")";
				} else if (nv->cppType == "bool" || nv->cppType == "bool&") {
					valStr = "__y_to_bool(" + valStr + ")";
				} else if (nv->cppType == "std::string" || nv->cppType == "std::string&") {
					valStr = "__y_to_str(" + valStr + ")";
				}
				if (assign->op == TokenType::ASSIGN) {
					output += "    " + cpp + " = " + valStr + ";\n";
				} else if (assign->op == TokenType::PLUS_EQ) {
					output += "    " + cpp + " += " + valStr + ";\n";
				} else if (assign->op == TokenType::MINUS_EQ) {
					output += "    " + cpp + " -= " + valStr + ";\n";
				} else if (assign->op == TokenType::STAR_EQ) {
					output += "    " + cpp + " *= " + valStr + ";\n";
				} else if (assign->op == TokenType::DIV_EQ) {
					output += "    " + cpp + " /= " + valStr + ";\n";
				} else if (!compoundCall(assign->op, "x", "y").empty() && (nv->cppType == "long long" || nv->cppType == "double" || nv->cppType == "bool")) {
					output += "    " + cpp + " = " + (nv->cppType == "long long" ? "__y_to_int" : nv->cppType == "double" ? "__y_to_float" : "__y_to_bool") + "(" +
								 compoundCall(assign->op, "__y_val(" + cpp + ")", "__y_val(" + transpileExpr(assign->value) + ")") + ");\n";
				} else {
					output += "    " + cpp + " = " + valStr + ";\n";
				}
				break;
			}
			string valStr = transpileExpr(assign->value);
			string varName = "\"" + v->name + "\"";
			if (const SpecInfo *si = assign->op == TokenType::ASSIGN ? findSpec(v->name) : nullptr) {
				output += "    __y_assign(current_env, " + varName + ", __y_typed(__y_val(" + letValue(assign->value, valStr) + "), " + specRef(si->spec) + ", " + cppStr(si->owner.empty() ? v->name : si->owner) + "));\n";
			} else if (assign->op == TokenType::ASSIGN) {
				output += "    __y_assign(current_env, " + varName + ", __y_val(" + letValue(assign->value, valStr) + "));\n";
			} else if (assign->op == TokenType::PLUS_EQ) {
				output += "    __y_assign(current_env, " + varName + ", __y_iadd(__y_get(current_env, " + varName + "), __y_val(" + valStr + ")));\n";
			} else if (assign->op == TokenType::MINUS_EQ) {
				output += "    __y_assign(current_env, " + varName + ", __y_isub(__y_get(current_env, " + varName + "), __y_val(" + valStr + ")));\n";
			} else if (assign->op == TokenType::STAR_EQ) {
				output += "    __y_assign(current_env, " + varName + ", __y_imul(__y_get(current_env, " + varName + "), __y_val(" + valStr + ")));\n";
			} else if (assign->op == TokenType::DIV_EQ) {
				output += "    __y_assign(current_env, " + varName + ", __y_idiv(__y_get(current_env, " + varName + "), __y_val(" + valStr + ")));\n";
			} else if (!compoundCall(assign->op, "x", "y").empty()) {
				output += "    __y_assign(current_env, " + varName + ", " + compoundCall(assign->op, "__y_get(current_env, " + varName + ")", "__y_val(" + valStr + ")") + ");\n";
			} else {
				output += "    __y_assign(current_env, " + varName + ", __y_val(" + valStr + "));\n";
			}
		} else if (assign->target->type == ExprType::INDEX) {
			auto idx = static_cast<IndexExpr *>(assign->target);
			string baseStr = transpileExpr(idx->base);
			if (auto bv = dynamic_cast<VarExpr *>(idx->base))
				if (lookupConst(bv->name)) baseStr = "__y_const(__y_val(" + baseStr + "))"; // a const string / number keeps its flag here
			string idxStr = operand(idx->index);
			string valStr = "__y_val(" + transpileExpr(assign->value) + ")";
			if (assign->op != TokenType::ASSIGN && !compoundCall(assign->op, "x", "y").empty())
				valStr = compoundCall(assign->op, "__y_get_index(" + baseStr + ", " + idxStr + ")", valStr);
			// base, index, then value, in that order (C++ leaves the order of call arguments open)
			output += "    { auto &&_sb = " + baseStr + "; auto &&_si = " + idxStr + "; auto &&_sv = " + valStr + "; __y_set_index(_sb, _si, _sv); }\n";
		} else if (assign->target->type == ExprType::GET) {
			auto g = static_cast<GetExpr *>(assign->target);
			std::string setOp = newOp("OP_SET_PROPERTY", 2, g->name, std::to_string(assign->lockType ? 8 : 0), s->line, s->col);
			std::string tmp = getUniqueVar("_o");
			std::string val = "__y_val(" + transpileExpr(assign->value) + ")";
			if (assign->op != TokenType::ASSIGN) {
				// `o.f op= v` reads the field, applies the in-place operator (objects: __plus_eq__, ...) and stores
				std::string getOp = newOp("OP_GET_PROPERTY", 1, g->name, "", s->line, s->col);
				val = compoundCall(assign->op, "__y_get_prop(" + getOp + ", " + tmp + ")", val);
			}
			output += "    { Value " + tmp + " = __y_val(" + transpileExpr(g->object) + "); __y_set_prop(" + setOp + ", " + tmp + ", " + val + "); }\n";
		}
		break;
	}
	case StmtType::MULTI_ASSIGN: {
		// `a, b = b, a`: evaluate every value first, then assign each target (as the VM does)
		auto ma = static_cast<MultiAssignStmt *>(s);
		output += "    {\n";
		beginScope("");
		std::vector<std::string> temps;
		bool unpackOne = ma->unpack && ma->values.size() == 1;
		if (unpackOne) {
			output += "    auto _mu = __y_unpack(__y_val(" + transpileExpr(ma->values[0]) + "), " + std::to_string(ma->targets.size()) + ", " + std::to_string(ma->line) + ", " + std::to_string(ma->col) + ");\n";
			for (size_t i = 0; i < ma->targets.size(); i++) {
				std::string tmp = getUniqueVar("_ma");
				output += "    Value " + tmp + " = _mu[" + std::to_string(i) + "];\n";
				temps.push_back(tmp);
			}
		}
		for (size_t i = 0; i < ma->values.size() && !unpackOne; i++) {
			std::string tmp = getUniqueVar("_ma");
			output += "    Value " + tmp + " = __y_val(" + transpileExpr(ma->values[i]) + ");\n";
			temps.push_back(tmp);
		}
		for (size_t i = 0; i < ma->targets.size() && i < temps.size(); i++) {
			std::string name = "__ma_value_" + std::to_string(i);
			nativeScopes.back()[name] = {"Value", false, false, temps[i]};
			VarExpr tmpVar(name);
			AssignStmt as(ma->targets[i], TokenType::ASSIGN, &tmpVar);
			transpileStmt(&as);
		}
		endScope(false);
		output += "    }\n";
		break;
	}
	case StmtType::IF: {
		auto ifStmt = static_cast<IfStmt *>(s);
		output += "    if (" + transpileCond(ifStmt->condition) + ") {\n";
		output += beginScope("env_restorer");
		for (auto stmt : ifStmt->body)
			transpileStmt(stmt);
		endScope(true);
		output += "    }\n";
		for (const auto &elif : ifStmt->elifs) {
			output += "    else if (" + transpileCond(elif.first) + ") {\n";
			output += beginScope("env_restorer");
			for (auto stmt : elif.second)
				transpileStmt(stmt);
			endScope(true);
			output += "    }\n";
		}
		if (!ifStmt->elseBody.empty()) {
			output += "    else {\n";
			output += beginScope("env_restorer");
			for (auto stmt : ifStmt->elseBody)
				transpileStmt(stmt);
			endScope(true);
			output += "    }\n";
		}
		break;
	}
	case StmtType::WHILE: {
		auto wStmt = static_cast<WhileStmt *>(s);
		int loopId = loopIdCounter++;
		loopStack.push_back({loopId, false});
		output += "    {\n";
		output += beginScope("env_restorer_loop");
		output += "        while (" + transpileCond(wStmt->condition) + ") {\n";
		beginScope("");
		if (programHasDelete)
			output += "    __y_gc_poll(); // cycles of objects are collected at loop iterations (the VM does it at calls and back edges)\n";
		for (auto stmt : wStmt->body)
			transpileStmt(stmt);
		endScope(false);
		endScope(true);
		output += "        }\n";
		output += "    }\n";
		loopStack.pop_back();
		break;
	}
	case StmtType::DO_WHILE: {
		auto dw = static_cast<DoWhileStmt *>(s);
		int loopId = loopIdCounter++;
		loopStack.push_back({loopId, false});
		output += "    {\n";
		output += beginScope("env_restorer_loop");
		output += "        do {\n";
		beginScope("");
		if (programHasDelete)
			output += "    __y_gc_poll(); // cycles of objects are collected at loop iterations (the VM does it at calls and back edges)\n";
		for (auto stmt : dw->body)
			transpileStmt(stmt);
		endScope(false);
		output += "        } while (" + transpileCond(dw->condition) + ");\n";
		endScope(true);
		output += "    }\n";
		loopStack.pop_back();
		break;
	}
	case StmtType::FOR: {
		auto fStmt = static_cast<ForStmt *>(s);
		int loopId = loopIdCounter++;
		loopStack.push_back({loopId, false});
		output += "    {\n";
		output += beginScope("env_restorer_outer");
		for (auto stmt : fStmt->inits)
			transpileStmt(stmt);
		output += "        for (; " + transpileCond(fStmt->condition) + "; ";
		if (!fStmt->steps.empty()) {
			output += "[&]() {\n";
			for (auto stmt : fStmt->steps)
				transpileStmt(stmt);
			output += "        }()";
		}
		output += ") {\n";
		beginScope("");
		if (programHasDelete)
			output += "    __y_gc_poll(); // cycles of objects are collected at loop iterations (the VM does it at calls and back edges)\n";
		for (auto stmt : fStmt->body)
			transpileStmt(stmt);
		endScope(false);
		output += "        }\n";
		endScope(true);
		output += "    }\n";
		loopStack.pop_back();
		break;
	}
	case StmtType::FOR_EACH: {
		auto fe = static_cast<ForEachStmt *>(s);
		int loopId = loopIdCounter++;
		loopStack.push_back({loopId, true});
		auto rl = letDecl.find(s);
		bool nativeBounds = true;
		if (rl != letDecl.end() && decls[rl->second].init == &g_loopInit)
			for (auto a : static_cast<CallExpr *>(fe->collections[0])->args)
				if (exprType(a, false) != "long long") nativeBounds = false;
		if (rl != letDecl.end() && decls[rl->second].init == &g_loopInit && decls[rl->second].kind == LocalDecl::VALUE && !nativeBounds) {
			// `for i in range(..)` with bounds of any type: the loop variable is a boxed local, the bounds are evaluated once (__YRangeLoop)
			auto call = static_cast<CallExpr *>(fe->collections[0]);
			std::string id = std::to_string(loopId), idx = "_iter_idx_" + id, args;
			for (size_t i = 0; i < call->args.size(); i++)
				args += (i ? ", " : "") + std::string("__y_val(") + transpileExpr(call->args[i]) + ")";
			std::string cpp = getUniqueVar("y_" + fe->loopVars[0]);
			output += "    {\n";
			output += beginScope("env_restorer_outer");
			output += "        __YRangeLoop _rl_" + id + "(__y_site<__COUNTER__>(), current_env, {" + args + "});\n";
			output += "        long long " + idx + " = 0;\n";
			output += "        for (;; " + idx + "++) {\n";
			output += "            Value " + cpp + ";\n";
			output += "            if (!_rl_" + id + ".next(" + idx + ", " + cpp + ")) break;\n";
			beginScope("");
			nativeScopes.back()[fe->loopVars[0]] = {"Value", false, false, cpp};
			shadowConst(fe->loopVars[0]);
			for (auto stmt : fe->body)
				transpileStmt(stmt);
			endScope(false);
			output += "        }\n";
			endScope(true);
			output += "    }\n";
			loopStack.pop_back();
			break;
		}
		if (rl != letDecl.end() && decls[rl->second].init == &g_loopInit && (decls[rl->second].kind == LocalDecl::NATIVE || decls[rl->second].kind == LocalDecl::VALUE)) {
			// `for i in range(..)` with a variable nothing reaches by name: a C++ loop on long long (range arguments and counter as the VM's range does)
			const LocalDecl &d = decls[rl->second];
			auto call = static_cast<CallExpr *>(fe->collections[0]);
			std::string idx = "_iter_idx_" + std::to_string(loopId), id = std::to_string(loopId);
			std::string a0 = "0LL", a1, a2 = "1LL";
			if (call->args.size() == 1) {
				a1 = emitNative(call->args[0], false);
			} else {
				a0 = emitNative(call->args[0], false);
				a1 = emitNative(call->args[1], false);
				if (call->args.size() == 3)
					a2 = emitNative(call->args[2], false);
			}
			std::string cpp = getUniqueVar("y_" + fe->loopVars[0]);
			output += "    {\n";
			output += beginScope("env_restorer_outer");
			output += "        long long _rs_" + id + " = " + a0 + ", _re_" + id + " = " + a1 + ", _rt_" + id + " = " + a2 + ";\n";
			output += "        __y_range_check(_rs_" + id + ", _re_" + id + ", _rt_" + id + ");\n";
			output += "        long long " + idx + " = 0;\n";
			output += "        for (;; " + idx + "++) {\n";
			output += "            if (" + idx + " < 0) " + idx + " = 0; // `skip -n` past the start begins again\n";
			output += "            long long _cur_" + id + ";\n";
			output += "            if (!__y_range_at(_rs_" + id + ", _rt_" + id + ", " + idx + ", _re_" + id + ", _cur_" + id + ")) break;\n";
			output += std::string("            ") + (d.kind == LocalDecl::NATIVE ? "long long " + cpp + " = _cur_" + id : "Value " + cpp + " = Value::Int(_cur_" + id + ")") + ";\n";
			beginScope("");
			if (programHasDelete)
				output += "    __y_gc_poll(); // cycles of objects are collected at loop iterations (the VM does it at calls and back edges)\n";
			nativeScopes.back()[fe->loopVars[0]] = {d.kind == LocalDecl::NATIVE ? d.type : "Value", false, false, cpp};
			shadowConst(fe->loopVars[0]);
			for (auto stmt : fe->body)
				transpileStmt(stmt);
			endScope(false);
			output += "        }\n";
			endScope(true);
			output += "    }\n";
			loopStack.pop_back();
			break;
		}
		output += "    {\n";
		output += beginScope("env_restorer_outer");
 		auto vl = letDecl.find(s);
		bool valueVar = vl != letDecl.end() && decls[vl->second].kind == LocalDecl::VALUE;
		std::string valueCpp = valueVar ? getUniqueVar("y_" + fe->loopVars[0]) : "";
		if (!valueVar)
			for (const auto &lv : fe->loopVars)
				shadowWithEnv(lv);
		output += "        long long _iter_idx_" + std::to_string(loopId) + " = 0;\n";
		bool isDictUnpack = (fe->collections.size() == 1 && fe->loopVars.size() == 2);
		std::string idxVar = "_iter_idx_" + std::to_string(loopId), lp = "_lp_" + std::to_string(loopId);
		unsigned refMask = 0, constMask = 0;
		for (size_t i = 0; i < fe->loopVars.size() && i < fe->isRef.size(); i++)
			if (fe->isRef[i])
				refMask |= 1u << i;
		for (size_t i = 0; i < fe->loopVars.size() && i < fe->isConst.size(); i++)
			if (fe->isConst[i])
				constMask |= 1u << i;
		if (isDictUnpack) {
			output += "        __YLoop " + lp + "(" + transpileExpr(fe->collections[0]) + ", " + std::to_string(refMask) + "u, true, " + std::to_string(constMask) + "u);\n";
		} else {
			std::string cols;
			for (auto col : fe->collections)
				cols += (cols.empty() ? "" : ", ") + std::string("__y_val(") + transpileExpr(col) + ")";
			output += "        __YLoop " + lp + "(std::vector<Value>{" + cols + "}, " + std::to_string(refMask) + "u, " + std::to_string(constMask) + "u);\n";
		}
		output += "        for (; " + lp + ".next(" + idxVar + "); " + idxVar + "++) {\n";
		beginScope("");
		if (programHasDelete)
			output += "    __y_gc_poll(); // cycles of objects are collected at loop iterations (the VM does it at calls and back edges)\n";
		if (valueVar) {
			output += "            Value " + valueCpp + " = " + lp + ".v[0];\n";
			nativeScopes.back()[fe->loopVars[0]] = {"Value", false, false, valueCpp};
			shadowConst(fe->loopVars[0]);
		} else
		for (size_t i = 0; i < fe->loopVars.size(); i++)
			output += "            __y_bind_loop(current_env, \"" + fe->loopVars[i] + "\", " + lp + ".v[" + std::to_string(i) + "]);\n";
		for (auto stmt : fe->body)
			transpileStmt(stmt);
		endScope(false);
		output += "        }\n";
		endScope(true);
		output += "    }\n";
		loopStack.pop_back();
		break;
	}
	case StmtType::SKIP: {
		auto sk = static_cast<SkipStmt *>(s);
		if (loopStack.empty() || !loopStack.back().second) {
			output += "    /* ERROR: skip statement outside of for-each loop */\n";
			break;
		}
		int loopId = loopStack.back().first;
		output += "    __y_skip(_iter_idx_" + std::to_string(loopId) + ", __y_val(" + transpileExpr(sk->count) + "));\n";
		break;
	}

	case StmtType::BREAK: {
		// a break leaves the innermost switch or loop; only the tries opened inside it are left
		bool inSwitch = !switchLoops.empty() && switchLoops.back() == loopStack.size();
		output += unwindTries(0, [](const TryCtx &t, size_t sd, size_t ld) { return sd != (size_t)-1 ? t.switchDepth >= sd : t.loopDepth >= ld; },
			inSwitch ? switchLoops.size() : (size_t)-1, loopStack.size());
		output += "    break;\n";
		break;
	}
	case StmtType::CONTINUE: {
		output += unwindTries(0, [](const TryCtx &t, size_t, size_t ld) { return t.loopDepth >= ld; }, (size_t)-1, loopStack.size());
		if (!switchLoops.empty() && switchLoops.back() == loopStack.size() && !g_openSwitches.empty()) { // `continue` in a switch continues the loop around it
			g_openSwitches.back().second = true;
			output += "    { __swc_" + std::to_string(g_openSwitches.back().first) + " = true; break; }\n";
		} else {
			output += "    continue;\n";
		}
		break;
	}
	case StmtType::RETURN: {
		auto ret = static_cast<ReturnStmt *>(s);
		if (currentFuncNativeReturnType == "void") {
			if (ret->value) {
				output += "    " + transpileExpr(ret->value) + "; return;\n";
			} else {
				output += "    return;\n";
			}
			lastRetKind = 'V';
			break;
		}

		Expr *retExpr = ret->value ? ret->value : currentFuncDefaultRet;
		// returning a reference to this call's own local: the VM raises OwnershipError
		Expr *refTarget = (currentFuncReturnsRef && ret->value) ? ret->value : nullptr;
		if (ret->value && ret->value->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(ret->value)->mode == CopyMode::REF)
			refTarget = static_cast<OwnershipExpr *>(ret->value)->expr;
		if (refTarget && refTarget->type == ExprType::VAR) {
			auto it = varDecl.find(refTarget);
			if (it != varDecl.end() && !decls[it->second].refParam && funcDepth > 0) {
				output += "    throw OwnershipError(\"Cannot return a reference to a local variable\", 0, 0);\n";
				lastRetKind = 'T';
				break;
			}
		}
		string valStr;
		if (currentFuncReturnsRef && ret->value) {
			if (auto v = dynamic_cast<VarExpr *>(ret->value)) {
				std::string rt = baseCppType(currentFuncNativeReturnType);
				if (auto *nv = lookupNativeVar(v->name)) {
					const std::string &cpp = nv->cppName.empty() ? v->name : nv->cppName;
					valStr = baseCppType(nv->cppType) == "Value" && nv->cppType.back() != '&' ? "__y_ref_of(" + cpp + ")" : nv->cppType == "Value&" ? "__y_ref_of(" + cpp + ")" : "__y_val(" + cpp + ")";
				} else if (currentFuncNativeReturnType.back() == '&') { // bind the caller's variable itself
					valStr = std::string(rt == "long long" ? "__y_env_int_ref" : rt == "double" ? "__y_env_float_ref" : rt == "bool" ? "__y_env_bool_ref" : "__y_env_val_ref") + "(current_env, \"" + v->name + "\")";
				} else {
					valStr = "__y_make_ref(current_env, \"" + v->name + "\")";
				}
			} else if (auto idx = dynamic_cast<IndexExpr *>(ret->value)) {
				valStr = "__y_index_ref(__y_val(" + transpileExpr(idx->base) + "), __y_val(" + transpileExpr(idx->index) + "))";
			} else {
				valStr = transpileExpr(ret->value);
			}
		} else {
			valStr = retExpr ? transpileExpr(retExpr) : "Value::None()";
		}

		lastRetKind = 'P'; // set after the value: a lambda inside it has returns of its own
		if (retExpr && !(currentFuncReturnsRef && ret->value) && isNativeType(currentFuncNativeReturnType) &&
			 exprType(retExpr, true) == currentFuncNativeReturnType) {
			if (currentFuncNativeReturnType == "long long")
				g_ckName = "^" + g_curFuncName; // an overflow is the return type mismatch
			output += "    return " + emitNative(retExpr, true) + ";\n";
			g_ckName.clear();
		} else if (currentFuncNativeReturnType == "long long") {
			output += "    return __y_arg_int(" + valStr + ", " + cppStr("^" + g_curFuncName) + ");\n";
		} else if (currentFuncNativeReturnType == "double") {
			output += "    return __y_arg_float(" + valStr + ", " + cppStr("^" + g_curFuncName) + ");\n";
		} else if (currentFuncNativeReturnType == "bool") {
			output += "    return __y_arg_bool(" + valStr + ", " + cppStr("^" + g_curFuncName) + ");\n";
		} else if (currentFuncNativeReturnType == "std::string") {
			output += "    return __y_arg_str(" + valStr + ", " + cppStr("^" + g_curFuncName) + ");\n";
		} else if (currentFuncNativeReturnType == "long long&" ||
					  currentFuncNativeReturnType == "const long long&" ||
					  currentFuncNativeReturnType == "double&" ||
					  currentFuncNativeReturnType == "const double&" ||
					  currentFuncNativeReturnType == "bool&" ||
					  currentFuncNativeReturnType == "const bool&" ||
					  currentFuncNativeReturnType == "std::string&" ||
					  currentFuncNativeReturnType == "const std::string&" ||
					  currentFuncNativeReturnType == "Value&" ||
					  currentFuncNativeReturnType == "const Value&") {
			output += "    return " + valStr + ";\n";
		} else {
			std::string retVal = "__y_val(" + valStr + ")";
			if (!currentFuncRetSpec.empty() && funcDepth == retSpecDepth) // `-> Point`: the value must fit
				retVal = "__y_ret_spec(" + retVal + ", " + cppStr(currentFuncRetSpec) + ", " + cppStr(currentFuncNameForSpec) + ")";
			if (currentFuncReturnsConst) {
				output += "    { Value _retVal = " + retVal + "; _retVal.isConst = true; return _retVal; }\n";
				lastRetKind = 'C';
			} else {
				output += "    return " + retVal + ";\n";
			}
		}
		break;
	}
	case StmtType::SWITCH: {
		auto sw = static_cast<SwitchStmt *>(s);
		string targetStr = transpileExpr(sw->target);
		switchLoops.push_back(loopStack.size());
		int swId = g_switchCounter++;
		g_openSwitches.push_back({swId, false});
		output += "    { bool __swc_" + std::to_string(swId) + " = false;\n";
		output += "    for (;;) {\n";
		output += "        Value __switch_target = __y_val(" + targetStr + ");\n";
		bool firstCase = true;
		for (const auto &c : sw->cases) {
			string caseValStr = transpileExpr(c.value);
			if (firstCase) {
				output += "        if (__y_strict_eq(__switch_target, " + caseValStr + ")) {\n";
				firstCase = false;
			} else {
				output += "        else if (__y_strict_eq(__switch_target, " + caseValStr + ")) {\n";
			}
			output += beginScope("env_restorer");
			for (auto stmt : c.body)
				transpileStmt(stmt);
			endScope(true);
			output += "        }\n";
		}
		if (!sw->defaultBody.empty()) {
			if (firstCase) {
				output += "        {\n";
			} else {
				output += "        else {\n";
			}
			output += beginScope("env_restorer");
			for (auto stmt : sw->defaultBody)
				transpileStmt(stmt);
			endScope(true);
			output += "        }\n";
		}
		output += "    }\n"; // end of for (;;)
		if (g_openSwitches.back().second)
			output += "    if (__swc_" + std::to_string(swId) + ") continue;\n";
		output += "    }\n";
		g_openSwitches.pop_back();
		switchLoops.pop_back();
		break;
	}
	case StmtType::ASSERT: {
		auto astmt = static_cast<AssertStmt *>(s);
		output += "    if (!" + transpileCond(astmt->condition) + ") {\n";
		if (astmt->message) {
			output += "        throw AssertionError(__y_val(" + transpileExpr(astmt->message) + ").asString(), " + std::to_string(astmt->line) + ", 0);\n";
		} else {
			output += "        throw AssertionError(\"Assertion failed on line " + std::to_string(astmt->line) + "\", " + std::to_string(astmt->line) + ", 0);\n"; // the VM's default message
		}
		output += "    }\n";
		break;
	}
	case StmtType::THROW: {
		auto tstmt = static_cast<ThrowStmt *>(s);
		std::string pos = std::to_string(tstmt->line) + ", " + std::to_string(tstmt->col);
		if (tstmt->errorType.empty())
			output += "    __y_throw_value(__y_val(" + transpileExpr(tstmt->message) + "), " + pos + ");\n";
		else
			output += "    __y_throw_typed(" + cppStr(tstmt->errorType) + ", __y_val(" + transpileExpr(tstmt->message) + "), " + pos + ");\n";
		break;
	}
	case StmtType::TRY: {
		auto tstmt = static_cast<TryStmt *>(s);
		bool hasFinally = !tstmt->finallyBlock.empty(), hasElse = !tstmt->elseBlock.empty();
		std::string okVar = getUniqueVar("_try_ok");
		// finally also runs when an error escapes the try, a catch or the else block: wrap everything, run it, rethrow
		std::string finFlag = getUniqueVar("_fin_done");
		if (hasFinally) {
			output += "    bool " + finFlag + " = false;\n    try {\n";
			tryStack.push_back({&tstmt->finallyBlock, finFlag, loopStack.size(), switchLoops.size()});
		}
		if (hasElse)
			output += "    bool " + okVar + " = true;\n";
		output += "    try {\n";
		if (programHasDelete)
			output += "    __YTryDepth _td_" + std::to_string(opCounter++) + ";\n    {\n"; // the block's locals die before the pending destructor failure is raised
		if (!tstmt->catches.empty()) { // let a Warning (and a failing destructor) see this try's catch types
			std::string types;
			for (const auto &cb : tstmt->catches)
				for (const auto &t : cb.types)
					types += (types.empty() ? "" : ", ") + cppStr(t);
			if (!types.empty()) {
				std::string id = std::to_string(opCounter++);
				output += "    static Chunk *_tc_" + id + " = __y_try_chunk({" + types + "});\n    __YTryReg _tr_" + id + "(_tc_" + id + ");\n";
			}
		}
		output += beginScope("env_restorer");
		for (auto stmt : tstmt->tryBlock)
			transpileStmt(stmt);
		endScope(true);
		if (programHasDelete)
			output += "    }\n    __y_pending();\n"; // a destructor that failed inside this try is raised while its catch is still active
		output += "    }\n";
		if (!tstmt->catches.empty()) {
			output += "    catch (...) {\n";
			if (hasElse)
				output += "        " + okVar + " = false;\n";
			output += "        LangError _err = __y_current_error();\n";
			output += "        Value _errv = errorInstance(_err);\n";
			bool first = true;
			for (const auto &catchBlock : tstmt->catches) {
				std::string cond;
				for (const auto &t : catchBlock.types)
					cond += (cond.empty() ? "" : " || ") + std::string("errorValueMatches(_errv, ") + cppStr(t) + ")";
				output += std::string(first ? "        if (" : "        else if (") + (cond.empty() ? "true" : cond) + ") {\n";
				first = false;
				output += beginScope("env_restorer");
				if (!catchBlock.binding.empty()) {
					shadowWithEnv(catchBlock.binding);
					output += "        current_env->set(" + cppStr(catchBlock.binding) + ", _errv, false, false);\n";
				}
				for (auto stmt : catchBlock.body)
					transpileStmt(stmt);
				endScope(true);
				output += "        }\n";
			}
			output += "        else throw;\n";
			output += "    }\n";
		} else {
			output += "    catch (...) { throw; }\n"; // C++ needs a handler; finally-only try
		}
		if (hasElse) {
			output += "    if (" + okVar + ") {\n";
			output += beginScope("env_restorer");
			for (auto stmt : tstmt->elseBlock)
				transpileStmt(stmt);
			endScope(true);
			output += "    }\n";
		}
		if (hasFinally) {
			tryStack.pop_back(); // the finally code is outside its own try
			output += "    } catch (...) {\n    if (!" + finFlag + ") {\n    " + finFlag + " = true;\n";
			emitFinallyBlock(tstmt->finallyBlock);
			output += "    }\n    throw;\n    }\n";
			emitFinallyBlock(tstmt->finallyBlock);
		}
		break;
	}
	case StmtType::EXPR: {
		auto exprStmt = reinterpret_cast<struct ExprStmt *>(s);
		stmtIncDec = exprStmt->expr->type == ExprType::INC_DEC; // the value of `x++;` is unused
		std::string code = transpileExpr(exprStmt->expr);
		stmtIncDec = false;
		output += "    " + code + ";\n";
		break;
	}
	case StmtType::FUNC: {
		auto func = reinterpret_cast<struct FuncStmt *>(s);
		if (funcDepth > 0) {
			LambdaExpr lam(func->params, func->returnType, func->defaultRetArgs, func->returnsConst, func->body, func->isCached, func->returnsRef);
			lam.returnSpec = func->returnSpec;
			pendingLambdaName = func->name;
			pendingLambdaEnv = "";
			const bool shared = inTopFunc && funcDepth == 1; // siblings see each other (also those defined later), nothing else of the enclosing function
			std::string fenv = shared ? "_nenv" : getUniqueVar("_fenv");
			pendingLambdaEnv = fenv;
			std::string code = transpileExpr(&lam);
			if (shared) nestedEnvUsed = true;
			else {
				output += "    auto " + fenv + " = std::make_shared<Env>();\n";
				output += "    " + fenv + "->parent = y_transpile_globals;\n";
			}
			// a function defined inside a block outlives the block: the VM binds it in the enclosing function's own scope
			output += "    { Value _fv = " + code + "; " + fenv + "->set(" + cppStr(func->name) + ", _fv, false, false); current_env->set(" + cppStr(func->name) + ", _fv, false, false);" + (shared ? " _topenv->set(" + cppStr(func->name) + ", _fv, false, false);" : "") + " }\n";
			shadowWithEnv(func->name);
			break;
		}
		auto it = userFunctions.find(funcKeyOf(func));
		if (it == userFunctions.end())
			break;
		const auto &info = it->second;

		std::string funcDef = "";
		std::string paramsStr = "";
		for (size_t i = 0; i < info.params.size(); i++) {
			paramsStr += info.paramTypeStrs[i] + " " + cppParam(info.params[i]);
			if (i < info.params.size() - 1)
				paramsStr += ", ";
		}

		// a `cached` function: the definition becomes <name>__impl, <name> is a memo wrapper (results are kept per argument list, errors are not)
		const bool memoized = func->isCached && info.returnTypeStr != "void" && info.returnTypeStr.find('&') == std::string::npos;
		funcDef += "inline auto " + info.cppName + (memoized ? "__impl" : "") + "(" + paramsStr + ") -> " + info.returnTypeStr + " {\n";
		funcDef += "    __YFrame __y_frame;\n";
		for (size_t pi = 0; pi < info.params.size(); pi++) { // object(), list(), string(), ...: a type the C++ signature does not carry
			const auto &p = info.params[pi];
			if (!p.spec && p.type != ValueType::NOTYPE && !p.isVariadic && !p.isKwargs && baseCppType(info.paramTypeStrs[pi]) == "Value")
				funcDef += "    __y_check_param(" + cppParam(p) + ", static_cast<ValueType>(" + std::to_string((int)p.type) + "), " + cppStr(p.name) + ");\n";
		}
		for (size_t pi = 0; pi < info.params.size(); pi++) { // `$p`: the callee works on its own deep copy (an object's __clone__ runs)
			const auto &p = info.params[pi];
			if (p.mode == CopyMode::DEEP && !p.isVariadic && !p.isKwargs && info.paramTypeStrs[pi] == "Value")
				funcDef += "    " + cppParam(p) + " = __y_deep(" + cppParam(p) + ");\n";
		}
		for (const auto &p : info.params) // a declared collection / union / class type: checked on entry, as the VM binder does
			if (p.spec && (p.spec->base != ValueType::NOTYPE || !p.spec->isPlain()) && !p.isVariadic && !p.isKwargs && baseCppType(getCppType(p.type, p.mode, p.isConst, false, p.mode == CopyMode::REF)) == "Value")
				funcDef += std::string(p.type != ValueType::NOTYPE && p.spec->className.empty() ? "    __y_check_param(" + cppParam(p) + ", static_cast<ValueType>(" + std::to_string((int)p.type) + "), " + cppStr(p.name) + ");\n" : "") + "    { static auto _sp = parseTypeSpecText(" + cppStr(p.spec->str()) + "); Value _c = " + cppParam(p) + "; enforceType(_c, _sp, " + cppStr("'" + p.name + "'") + ", 0, 0); }\n";
		for (const auto &p : info.params) // typed `*args` / `**kwargs`: every element is checked
			if ((p.isVariadic || p.isKwargs) && (p.type != ValueType::NOTYPE || p.spec))
				funcDef += "    __y_check_pack(" + cppParam(p) + ", static_cast<ValueType>(" + std::to_string((int)p.type) + "), " + cppStr(p.spec ? p.spec->str() : "") + ", " + cppStr(p.name) + ");\n";
		funcDef += "    auto current_env = std::make_shared<Env>();\n";
		funcDef += "    current_env->parent = y_transpile_globals;\n";
		if (programHasDelete)
			funcDef += "    __YEnvReg _envreg(current_env);\n";

		analyzeFunction(func);
		funcDepth++;
		nativeScopes.push_back({});
		constScopes.push_back({});

		for (size_t i = 0; i < info.params.size(); i++) {
			const auto &p = info.params[i];
			const std::string &pType = info.paramTypeStrs[i];
			shadowConst(p.name); // a param hides a global const of the same name
			bindPlain(p.name);

			if (p.isVariadic) {
				funcDef += "    current_env->set(\"" + p.name + "\", " + cppParam(p) + ", false, true);\n";
			} else if (p.isKwargs) {
				funcDef += "    current_env->set(\"" + p.name + "\", " + cppParam(p) + ", false, " + (p.isConst ? "true" : "false") + ");\n";
			} else if (pType == "long long" || pType == "const long long" ||
						  pType == "long long&" || pType == "const long long&" ||
						  pType == "double" || pType == "const double" ||
						  pType == "double&" || pType == "const double&" ||
						  pType == "bool" || pType == "const bool" ||
						  pType == "bool&" || pType == "const bool&" ||
						  pType == "std::string" || pType == "const std::string&" ||
						  pType == "std::string&") {
				nativeScopes.back()[p.name] = {pType, (p.mode == CopyMode::REF), p.isConst, cppParam(p)};
			} else if (decls[paramDecl[i]].kind == LocalDecl::VALUE) {
				nativeScopes.back()[p.name] = {"Value", false, false, cppParam(p)}; // the C++ param itself, no Env slot
			} else {
				bool isLocked = (p.type != ValueType::NOTYPE);
				if (p.mode == CopyMode::REF) {
					funcDef += "    if (" + cppParam(p) + ".type == ValueType::REFERENCE && " + cppParam(p) + ".get_ptr_safe()) {\n";
					funcDef += "        __y_bind_refparam(current_env, \"" + p.name + "\", " + cppParam(p) + ", " + (isLocked ? "true" : "false") + ", " + (p.isConst ? std::string("true") : cppParam(p) + ".isConst") + ");\n";
					funcDef += "    } else {\n";
					funcDef += "        current_env->setAlias(\"" + p.name + "\", const_cast<Value*>(&" + cppParam(p) + "), " + (isLocked ? "true" : "false") + ", " + (p.isConst ? std::string("true") : cppParam(p) + ".isConst") + ");\n";
					funcDef += "    }\n";
				} else {
					funcDef += "    current_env->set(\"" + p.name + "\", " + cppParam(p) + ", " + (isLocked ? "true" : "false") + ", " + (p.isConst ? "true" : "false") + ");\n";
				}
			}
		}

		bool oldReturnsConst = currentFuncReturnsConst;
		bool oldReturnsRef = currentFuncReturnsRef;
		std::string oldNativeReturnType = currentFuncNativeReturnType;
		Expr *oldDefaultRet = currentFuncDefaultRet;
		currentFuncReturnsConst = func->returnsConst;
		currentFuncReturnsRef = func->returnsRef;
		currentFuncNativeReturnType = info.returnTypeStr;
		g_curFuncName = func->name;
		auto oldTries = std::move(tryStack);
		tryStack.clear();
		currentFuncDefaultRet = func->defaultRetArgs.empty() ? nullptr : func->defaultRetArgs[0];
		std::string oldRetSpec = currentFuncRetSpec, oldRetName = currentFuncNameForSpec;
		int oldRetDepth = retSpecDepth;
		currentFuncRetSpec = func->returnSpec ? func->returnSpec->str() : "";
		currentFuncNameForSpec = func->name;
		retSpecDepth = funcDepth;

		std::string saved_output = output;
		output = "";
		const bool oldInTop = inTopFunc, oldNestedUsed = nestedEnvUsed;
		inTopFunc = true;
		nestedEnvUsed = false;
		// runs of 200 plain expression statements go into lambdas: GCC's time is quadratic in the size of one function
		// (30,000 `println(1)` took 20 minutes in one function). They declare nothing and cannot return or break.
		for (size_t i = 0; i < func->body.size();) {
			size_t run = 0;
			while (i + run < func->body.size() && func->body[i + run]->type == StmtType::EXPR && run < 200)
				run++;
			bool chunk = run == 200;
			if (chunk)
				output += "    [&]() {\n";
			// identical statements in a row (the same C++ text: nothing in it depends on its place in the source) become a counted loop:
			// a table-driven form that GCC compiles in time linear in the number of DISTINCT statements
			std::string lastText;
			size_t lastStart = 0, repeat = 0;
			auto flushRepeat = [&]() {
				if (repeat >= 4) {
					output.resize(lastStart);
					output += "    for (int _rep = 0; _rep < " + std::to_string(repeat) + "; _rep++) {\n" + lastText + "    }\n";
				} else if (repeat > 1) {
					output.resize(lastStart);
					for (size_t r = 0; r < repeat; r++) output += lastText;
				}
				repeat = 0;
			};
			for (size_t k = 0; k < (chunk ? run : 1); k++) {
				size_t mark = output.size();
				transpileStmt(func->body[i + k]);
				if (!chunk) continue;
				std::string text = output.substr(mark);
				if (repeat > 0 && text == lastText) {
					output.resize(mark);
					repeat++;
				} else {
					output.resize(mark); // flush the run before this statement, then put the statement back
					flushRepeat();
					lastText = text;
					lastStart = output.size();
					output += text;
					repeat = 1;
				}
			}
			if (chunk) flushRepeat();
			if (chunk)
				output += "    }();\n";
			i += chunk ? run : 1;
		}
		if (currentFuncDefaultRet && info.returnTypeStr != "void") {
			ReturnStmt fallOff(nullptr); // emits the declared default
			transpileStmt(&fallOff);
		} else if (info.returnTypeStr == "void") {
			output += "    return;\n";
		} else if (info.returnTypeStr == "Value") {
			output += "    return Value::None();\n";
		} else if (info.returnTypeStr == "long long") {
			output += "    return 0LL;\n";
		} else if (info.returnTypeStr == "double") {
			output += "    return 0.0;\n";
		} else if (info.returnTypeStr == "bool") {
			output += "    return false;\n";
		} else if (info.returnTypeStr == "std::string") {
			output += "    return \"\";\n";
		}

		if (nestedEnvUsed)
			output = "    auto _nenv = __y_fresh_env();\n    auto _topenv = current_env;\n" + output;
		nestedEnvUsed = oldNestedUsed;
		inTopFunc = oldInTop;
		// a body that never touches current_env (all locals native) needs no Env: skip the per-call and per-block allocations
		std::string body;
		for (size_t pos = 0; pos < output.size();) {
			size_t end = output.find('\n', pos);
			end = (end == std::string::npos) ? output.size() : end + 1;
			std::string_view line(output.data() + pos, end - pos);
			if (line.empty() || line[0] != '\x01')
				body += line;
			pos = end;
		}
		if (funcDef.find("current_env->set") == std::string::npos && body.find("current_env") == std::string::npos) {
			funcDef.erase(funcDef.find("    auto current_env"));
			funcDef += body;
		} else {
			funcDef += output;
		}
		funcDef += "}\n\n";
		if (memoized) {
			std::string keys, names;
			for (size_t i = 0; i < info.params.size(); i++) {
				keys += (i ? ", " : "") + std::string("__y_val(") + cppParam(info.params[i]) + ")";
				names += (i ? ", " : "") + cppParam(info.params[i]);
			}
			funcDef += "inline auto " + info.cppName + "(" + paramsStr + ") -> " + info.returnTypeStr + " {\n";
			funcDef += "    static std::unordered_map<std::vector<Value>, Value, VectorHash, VectorEqual> memo;\n";
			funcDef += "    std::vector<Value> key{" + keys + "};\n";
			funcDef += "    auto hit = memo.find(key);\n";
			funcDef += "    if (hit != memo.end()) return __y_as<" + info.returnTypeStr + ">(hit->second);\n";
			funcDef += "    " + info.returnTypeStr + " r = " + info.cppName + "__impl(" + names + ");\n";
			funcDef += "    memo[key] = __y_val(r);\n";
			funcDef += "    return r;\n}\n\n";
		}

		userFunctionDefs += funcDef;

		output = saved_output;
		funcDepth--;
		nativeScopes.pop_back();
		constScopes.pop_back();
		currentFuncRetSpec = oldRetSpec;
		currentFuncNameForSpec = oldRetName;
		retSpecDepth = oldRetDepth;
		currentFuncReturnsConst = oldReturnsConst;
		currentFuncReturnsRef = oldReturnsRef;
		tryStack = std::move(oldTries);
		currentFuncNativeReturnType = oldNativeReturnType;
		currentFuncDefaultRet = oldDefaultRet;

		// Generate reflection wrapper for globals in main()
		{ // `main` too (println(main), main(args): the binder checks what the VM checks)
			// the function value is a FunctionObject: the VM's own binder does defaults, keywords, *args/**kw, copy modes
			// and the type checks, then calls the C++ body with the bound parameters
			std::string specs, call;
			for (size_t i = 0; i < func->params.size(); i++) {
				const auto &p = func->params[i];
				std::string dflt = "nullptr";
				if (p.defaultValue) { // evaluated at each call that omits the argument
					auto sn = std::move(nativeScopes);
					nativeScopes.clear();
					funcDepth++;
					std::string saved = output;
					dflt = "[](const std::vector<Value> &_pa) -> Value { auto current_env = " + dfltEnv(func->params, i, "y_transpile_globals", 0) + "; return __y_val(" + transpileExpr(p.defaultValue) + "); }";
					output = saved;
					funcDepth--;
					nativeScopes = std::move(sn);
				}
				specs += (i ? ", " : "") + std::string("__y_param(") + cppStr(p.name) + ", static_cast<CopyMode>(" + std::to_string((int)p.mode) + "), static_cast<ValueType>(" + std::to_string((int)p.type) + "), " + (p.isConst ? "true" : "false") + ", " + (p.isVariadic ? "true" : "false") + ", " + (p.isKwargs ? "true" : "false") + ", " + dflt + ", " + cppStr(p.spec ? p.spec->str() : "") + ", " + std::to_string(i) + ")";
			}
			for (size_t i = 0; i < info.params.size(); i++) {
				const auto &pType = info.paramTypeStrs[i];
				std::string a = "_a[" + std::to_string(i) + "]";
				std::string conv;
				if (pType == "long long" || pType == "const long long")
					conv = a + ".asInt()";
				else if (pType == "double" || pType == "const double")
					conv = a + ".asFloat()";
				else if (pType == "bool" || pType == "const bool")
					conv = a + ".isTruthy()";
				else if (pType == "std::string" || pType == "const std::string&")
					conv = a + ".asString()";
				else if (pType == "long long&" || pType == "const long long&")
					conv = "(" + a + ".get_ptr_safe() ? " + a + ".get_ptr_safe()->iVal : const_cast<Value&>(" + a + ").iVal)";
				else if (pType == "double&" || pType == "const double&")
					conv = "(" + a + ".get_ptr_safe() ? " + a + ".get_ptr_safe()->fVal : const_cast<Value&>(" + a + ").fVal)";
				else if (pType == "bool&" || pType == "const bool&")
					conv = "(" + a + ".get_ptr_safe() ? " + a + ".get_ptr_safe()->bVal : const_cast<Value&>(" + a + ").bVal)";
				else if (pType == "std::string&")
					conv = "const_cast<Value&>(" + a + ").asString()";
				else if (pType == "Value&" || pType == "const Value&")
					conv = "(" + a + ".get_ptr_safe() ? *" + a + ".get_ptr_safe() : const_cast<Value&>(" + a + "))";
				else
					conv = a;
				call += (i ? ", " : "") + conv;
			}
			std::string invoke = info.returnTypeStr == "void" ? "{ " + info.cppName + "(" + call + "); return Value::None(); }" : "{ return __y_val(" + info.cppName + "(" + call + ")); }";
			std::string wrapper = "    __y_define_function(" + cppStr(func->name) + ", __y_func(" + cppStr(func->name) + ", {" + specs + "}, static_cast<ValueType>(" + std::to_string((int)func->returnType) + "), " + (func->returnsConst ? "true" : "false") + ", " + (func->returnsRef ? "true" : "false") + ", " + (func->isCached ? "true" : "false") + ", " + cppStr(func->returnSpec ? func->returnSpec->str() : "") + ", [](const std::vector<Value> &_a, int, int) -> Value " + invoke + "));\n";
			output += wrapper; // registered where the definition stands, as the VM defines it
			topDefined.insert(func->name);
		}

		break;
	}
	case StmtType::CLASS:
		transpileClass(static_cast<ClassStmt *>(s));
		break;
	case StmtType::IMPORT: {
		// built-in modules (Math, ...) resolve by name at run time; anything else needs the VM's loader
		auto imp = static_cast<ImportStmt *>(s);
		if (funcDepth > 0 && !(imp->symbols.size() == 1 && imp->symbols[0] == "*")) { // inside a function or block: locals, as in the VM
			output += emitVMImport(imp, true);
			break;
		}
		if (!isBuiltinModule || !isBuiltinModule(imp->libName)) {
			output += emitVMImport(imp);
			break;
		}
		output += "    // import " + imp->libName + ": built-in module\n";
		if (!imp->symbols.empty() && imp->symbols[0] != "*") { // a name that is already bound would hide that the module has no such symbol (the VM loads a scratch scope to check)
			output += "    __y_import_scratch(" + cppStr(imp->libName) + ", {";
			for (size_t i = 0; i < imp->symbols.size(); i++)
				output += (i ? ", " : "") + cppStr(imp->symbols[i]);
			output += "}, " + std::to_string(s->line) + ", " + std::to_string(s->col) + ");\n";
		}
		output += "    y_transpile_interp->resolveImport(" + cppStr(imp->libName) + ", {";
		for (size_t i = 0; i < imp->symbols.size(); i++)
			output += (i ? ", " : "") + cppStr(imp->symbols[i]);
		output += "}, y_transpile_globals);\n";
		if (!imp->symbols.empty() && imp->symbols[0] != "*") { // the VM raises InvalidImportError for a name the module does not define
			output += "    __y_check_imports(" + cppStr(imp->libName) + ", {";
			for (size_t i = 0; i < imp->symbols.size(); i++)
				output += (i ? ", " : "") + cppStr(imp->symbols[i]);
			output += "}, " + std::to_string(s->line) + ", " + std::to_string(s->col) + ");\n";
		}
		if (!imp->symbols.empty() && imp->symbols[0] != "*") { // a named import of a function or a class is const
			output += "    __y_const_imports({";
			for (size_t i = 0; i < imp->symbols.size(); i++)
				output += (i ? ", " : "") + cppStr(imp->symbols[i]);
			output += "});\n";
		}
		break;
	}
	case StmtType::DELETE: { // `delete x` / `delete xs[i]` / `delete obj.f`: the VM's own instructions
		auto d = static_cast<DeleteStmt *>(s);
		std::string del = newOp("OP_DELETE", 1, "", "", s->line, s->col);
		if (auto v = dynamic_cast<VarExpr *>(d->target)) {
			output += "    __y_delete(" + del + ", __y_make_ref(current_env, " + cppStr(v->name) + "));\n";
			output += "    __y_kill_var(current_env, " + cppStr(v->name) + ");\n";
		} else if (auto ix = dynamic_cast<IndexExpr *>(d->target)) { // the same as pop(i) / pop(k)
			std::string op = newOp("OP_INVOKE", 2, "__delete__", "1", s->line, s->col);
			output += "    __y_invoke(" + op + ", __y_val(" + transpileExpr(ix->base) + "), {__y_val(" + transpileExpr(ix->index) + ")});\n";
		} else if (auto g = dynamic_cast<GetExpr *>(d->target)) { // the field must exist (the \x01 mark)
			std::string ref = newOp("OP_REF_PROPERTY", 1, "\x01" + g->name, "", s->line, s->col);
			output += "    __y_delete(" + del + ", __y_get_prop(" + ref + ", __y_val(" + transpileExpr(g->object) + ")));\n";
		} else {
			output += "    throw SyntaxError(\"Can only delete variables or indices\", " + std::to_string(s->line) + ", " + std::to_string(s->col) + ");\n";
		}
		break;
	}
	default:
		unsupportedAt("this statement", s->line, s->col);
		output += "    // Unimplemented Stmt type: " + to_string((int)s->type) + "\n";
		break;
	}
}

// ---------------------------------------------------------------------------
// Classes and objects. A class is built at run time as the VM's own ClassObject (see "Classes and objects" in
// transpiler_runtime.hpp); its methods are C++ functions registered on it, every operation on an object is a
// __YOp bound to the class whose method contains it.
// ---------------------------------------------------------------------------

// a static __YOp for one VM instruction at this site; returns its C++ name
std::string CppTranspiler::newOp(const char *opcode, int nargs, const std::string &name, const std::string &imm, int line, int col, const std::string &spec) {
	std::string id = "__op" + std::to_string(opCounter++);
	globalDecls += "static __YOp " + id + "(OpCode::" + opcode + ", " + std::to_string(nargs) + ", " + (name.empty() ? "nullptr" : cppStr(name)) + ", std::vector<uint8_t>{" + imm + "}, " + std::to_string(line) + ", " + std::to_string(col) + ", " + (inMethod() ? classOwner : "nullptr") + ", " + cppStr(spec) + ");\n";
	return id;
}

// `let self.x = v` / `let obj.x = v` in a method: declares the field (access, const, locked) and stores the value
void CppTranspiler::transpileFieldLet(LetStmt *let) {
	bool isSelf = let->name.rfind("self.", 0) == 0;
	std::string prop = let->name.substr(isSelf ? 5 : 4);
	int declAccess = (int)(let->accessExplicit ? let->access : sectionAccess);
	int flags = declAccess | (let->isConst ? 4 : 0) | ((let->isLocked || (let->spec && let->spec->alts.empty())) ? 8 : 0) | 16;
	std::string op = newOp("OP_SET_PROPERTY", 2, prop, std::to_string(flags), let->line, let->col, let->spec ? let->spec->str() : "");
	VarExpr holder(isSelf ? "self" : "obj");
	std::string val = let->value ? letValue(let->value, transpileExpr(let->value)) : "Value::NoType()";
	output += "    __y_set_prop(" + op + ", __y_val(" + transpileExpr(&holder) + "), __y_val(" + val + "));\n";
}

// the C++ function of one method, and the expression that makes its FunctionObject
std::string CppTranspiler::transpileMethod(const std::string &className, FuncStmt *f, int access, const std::vector<Stmt *> &fieldInits) {
	(void)access;
	std::vector<ParamSpec> params;
	params.push_back({"self", CopyMode::SHALLOW, ValueType::NOTYPE, nullptr, nullptr, false, false, false});
	params.push_back({"obj", CopyMode::SHALLOW, ValueType::NOTYPE, nullptr, nullptr, false, false, false});
	for (const auto &p : f->params)
		params.push_back(p);
	std::vector<Stmt *> body = fieldInits;
	body.insert(body.end(), f->body.begin(), f->body.end());
	std::string safe = f->name;
	for (char &ch : safe)
		if (!isalnum((unsigned char)ch))
			ch = '_';
	std::string cppName = "m_" + className + "_" + safe + "_" + std::to_string(opCounter++);
	std::string key = className + "::" + f->name + "#" + cppName;
	FuncStmt syn(key, params, f->defaultRetArgs, body, f->returnType, f->returnsConst, f->isCached, f->returnsRef);
	UserFunctionInfo info;
	info.name = key;
	info.cppName = cppName;
	info.returnTypeStr = "Value"; // the VM checks and converts the result (OP_RETURN of the method's FunctionObject)
	info.returnType = f->returnType;
	info.returnsRef = false;
	info.returnsConst = false;
	info.params = params;
	for (size_t i = 0; i < params.size(); i++) {
		const auto &p = params[i];
		if (p.isVariadic)
			info.variadicIdx = (int)i;
		if (p.isKwargs)
			info.kwargsIdx = (int)i;
		info.paramTypeStrs.push_back((p.isVariadic || p.isKwargs) ? "Value" : getCppType(p.type, p.mode, p.isConst, false, p.mode == CopyMode::REF));
	}
	userFunctions[key] = info;

	// C++ names of the parameters: a user name may be a C++ keyword (`short`, `new`)
	auto cp = [](const ParamSpec &p) { return cppParam(p); };
	std::string paramsStr;
	for (size_t i = 0; i < params.size(); i++)
		paramsStr += (i ? ", " : "") + info.paramTypeStrs[i] + " " + cp(params[i]);
	userFunctionDecls += "inline auto " + cppName + "(" + paramsStr + ") -> Value;\n";

	// the enclosing code (a class defined inside a function) keeps its analysis and scopes
	auto savedDecls = decls;
	auto savedFnNames = g_fnNames;
	auto savedLetDecl = letDecl;
	auto savedVarDecl = varDecl;
	auto savedParamDecl = paramDecl;
	auto savedNativeScopes = std::move(nativeScopes);
	auto savedConstScopes = std::move(constScopes);
	auto savedEnvScopes = std::move(envScopeStack);
	auto savedTries = std::move(tryStack);
	auto savedLoops = std::move(loopStack);
	auto savedSwitchLoops = std::move(switchLoops);
	nativeScopes.clear();
	constScopes.clear();
	constScopes.push_back({});
	envScopeStack.clear();
	tryStack.clear();
	loopStack.clear();
	switchLoops.clear();
	bool oldReturnsConst = currentFuncReturnsConst, oldReturnsRef = currentFuncReturnsRef;
	std::string oldNativeReturnType = currentFuncNativeReturnType;
	Expr *oldDefaultRet = currentFuncDefaultRet;
	int oldMethodDepth = methodDepth;
	std::string oldOwner = classOwner;
	AccessLevel oldSection = sectionAccess;
	std::string oldRetSpec = currentFuncRetSpec;
	currentFuncRetSpec = ""; // a method's return type is checked by its FunctionObject (OP_RETURN)

	analyzeFunction(&syn);
	funcDepth++;
	methodDepth = funcDepth;
	classOwner = "&__cls_" + className;
	nativeScopes.push_back({});
	constScopes.push_back({});

	std::string funcDef = "inline auto " + cppName + "(" + paramsStr + ") -> Value {\n";
	funcDef += "    __YFrame __y_frame;\n";
	funcDef += "    auto current_env = std::make_shared<Env>();\n";
	funcDef += "    current_env->parent = y_transpile_globals;\n";
	if (programHasDelete)
		funcDef += "    __YEnvReg _envreg(current_env);\n";
	for (size_t i = 0; i < params.size(); i++) {
		const auto &p = params[i];
		const std::string &pType = info.paramTypeStrs[i];
		shadowConst(p.name);
		bindPlain(p.name);
		if (p.isVariadic) {
			funcDef += "    current_env->set(\"" + p.name + "\", " + cppParam(p) + ", false, true);\n";
		} else if (p.isKwargs) {
			funcDef += "    current_env->set(\"" + p.name + "\", " + cppParam(p) + ", false, " + (p.isConst ? "true" : "false") + ");\n";
		} else if (isNativeType(baseCppType(pType)) || baseCppType(pType) == "std::string") {
			nativeScopes.back()[p.name] = {pType, (p.mode == CopyMode::REF), p.isConst, cppParam(p)};
		} else if (decls[paramDecl[i]].kind == LocalDecl::VALUE) {
			nativeScopes.back()[p.name] = {"Value", false, false, cppParam(p)};
		} else {
			bool isLocked = (p.type != ValueType::NOTYPE);
			if (p.mode == CopyMode::REF) {
				funcDef += "    if (" + cppParam(p) + ".type == ValueType::REFERENCE && " + cppParam(p) + ".get_ptr_safe()) {\n";
				funcDef += "        __y_bind_refparam(current_env, \"" + p.name + "\", " + cppParam(p) + ", " + (isLocked ? "true" : "false") + ", " + (p.isConst ? "true" : "false") + ");\n";
				funcDef += "    } else {\n";
				funcDef += "        current_env->setAlias(\"" + p.name + "\", const_cast<Value*>(&" + cppParam(p) + "), " + (isLocked ? "true" : "false") + ", " + (p.isConst ? "true" : "false") + ");\n";
				funcDef += "    }\n";
			} else {
				funcDef += "    current_env->set(\"" + p.name + "\", " + cppParam(p) + ", " + (isLocked ? "true" : "false") + ", " + (p.isConst ? "true" : "false") + ");\n";
			}
		}
	}
	currentFuncReturnsConst = f->returnsConst;
	currentFuncReturnsRef = f->returnsRef;
	currentFuncNativeReturnType = "Value";
	currentFuncDefaultRet = f->defaultRetArgs.empty() ? nullptr : f->defaultRetArgs[0];
	std::string savedOutput = output;
	output = "";
	sectionAccess = AccessLevel::PUBLIC; // body-level fields of the class already carry their section's access
	for (auto *st : fieldInits)
		transpileStmt(st);
	sectionAccess = (AccessLevel)access;
	for (auto *st : f->body)
		transpileStmt(st);
	if (currentFuncDefaultRet) {
		ReturnStmt fallOff(nullptr);
		transpileStmt(&fallOff);
	} else {
		output += "    return Value::NoType();\n";
	}
	std::string bodyText;
	for (size_t pos = 0; pos < output.size();) {
		size_t end = output.find('\n', pos);
		end = (end == std::string::npos) ? output.size() : end + 1;
		std::string_view line(output.data() + pos, end - pos);
		if (line.empty() || line[0] != '\x01')
			bodyText += line;
		pos = end;
	}
	if (funcDef.find("current_env->set") == std::string::npos && bodyText.find("current_env") == std::string::npos) {
		funcDef.erase(funcDef.find("    auto current_env"));
		funcDef += bodyText;
	} else {
		funcDef += output;
	}
	funcDef += "}\n\n";
	userFunctionDefs += funcDef;

	output = savedOutput;
	funcDepth--;
	methodDepth = oldMethodDepth;
	classOwner = oldOwner;
	sectionAccess = oldSection;
	currentFuncRetSpec = oldRetSpec;
	nativeScopes = std::move(savedNativeScopes);
	constScopes = std::move(savedConstScopes);
	envScopeStack = std::move(savedEnvScopes);
	tryStack = std::move(savedTries);
	loopStack = std::move(savedLoops);
	switchLoops = std::move(savedSwitchLoops);
	decls = std::move(savedDecls);
	g_fnNames = std::move(savedFnNames);
	letDecl = std::move(savedLetDecl);
	varDecl = std::move(savedVarDecl);
	paramDecl = std::move(savedParamDecl);
	currentFuncReturnsConst = oldReturnsConst;
	currentFuncReturnsRef = oldReturnsRef;
	currentFuncNativeReturnType = oldNativeReturnType;
	currentFuncDefaultRet = oldDefaultRet;

	// the FunctionObject: parameters as the VM binds them, and a lambda that calls the C++ body with them
	std::string specs;
	std::string call;
	for (size_t i = 0; i < f->params.size(); i++) {
		const auto &p = f->params[i];
		std::string dflt = "nullptr";
		if (p.defaultValue) { // evaluated by the VM at each call that omits the argument
			auto sn = std::move(nativeScopes);
			nativeScopes.clear();
			funcDepth++;
			std::string saved = output;
			dflt = "[](const std::vector<Value> &_pa) -> Value { auto current_env = " + dfltEnv(f->params, i, "y_transpile_globals", 2) + "; return __y_val(" + transpileExpr(p.defaultValue) + "); }";
			output = saved;
			funcDepth--;
			nativeScopes = std::move(sn);
		}
		specs += (i ? ", " : "") + std::string("__y_param(") + cppStr(p.name) + ", static_cast<CopyMode>(" + std::to_string((int)p.mode) + "), static_cast<ValueType>(" + std::to_string((int)p.type) + "), " + (p.isConst ? "true" : "false") + ", " + (p.isVariadic ? "true" : "false") + ", " + (p.isKwargs ? "true" : "false") + ", " + dflt + ", " + cppStr(p.spec ? p.spec->str() : "") + ", " + std::to_string(i + 2) + ")";
	}
	for (size_t i = 0; i < params.size(); i++) {
		const auto &pType = info.paramTypeStrs[i];
		std::string a = "_a[" + std::to_string(i) + "]";
		std::string conv;
		if (pType == "long long" || pType == "const long long")
			conv = a + ".asInt()";
		else if (pType == "double" || pType == "const double")
			conv = a + ".asFloat()";
		else if (pType == "bool" || pType == "const bool")
			conv = a + ".isTruthy()";
		else if (pType == "std::string" || pType == "const std::string&")
			conv = a + ".asString()";
		else if (pType == "long long&" || pType == "const long long&")
			conv = "(" + a + ".get_ptr_safe() ? " + a + ".get_ptr_safe()->iVal : const_cast<Value&>(" + a + ").iVal)";
		else if (pType == "double&" || pType == "const double&")
			conv = "(" + a + ".get_ptr_safe() ? " + a + ".get_ptr_safe()->fVal : const_cast<Value&>(" + a + ").fVal)";
		else if (pType == "bool&" || pType == "const bool&")
			conv = "(" + a + ".get_ptr_safe() ? " + a + ".get_ptr_safe()->bVal : const_cast<Value&>(" + a + ").bVal)";
		else if (pType == "std::string&")
			conv = "const_cast<Value&>(" + a + ").asString()";
		else if (pType == "Value&" || pType == "const Value&")
			conv = "(" + a + ".get_ptr_safe() ? *" + a + ".get_ptr_safe() : const_cast<Value&>(" + a + "))";
		else
			conv = a;
		call += (i ? ", " : "") + conv;
	}
	return "__y_method(" + cppStr(f->name) + ", {" + specs + "}, static_cast<ValueType>(" + std::to_string((int)f->returnType) + "), " + (f->returnsConst ? "true" : "false") + ", " + (f->returnsRef ? "true" : "false") + ", " + (f->isCached ? "true" : "false") + ", " + cppStr(f->returnSpec ? f->returnSpec->str() : "") + ", [](const std::vector<Value> &_a, int, int) -> Value { return " + cppName + "(" + call + "); })";
}

void CppTranspiler::transpileClass(ClassStmt *c) {
	const std::string &cn = c->name;
	std::string var = "__cls_" + cn;
	if (globalDecls.find("ClassObject *" + var + " ") == std::string::npos)
		globalDecls += "static ClassObject *" + var + " = nullptr;\n";
	std::string line = std::to_string(c->line), col = "0";
	output += "    { // class " + cn + "\n";
	std::string parents;
	for (const auto &p : c->parents)
		parents += (parents.empty() ? "" : ", ") + std::string("__y_get(current_env, ") + cppStr(p) + ")";
	output += "    Value __k = __y_class_new(" + cppStr(cn) + ", {" + parents + "}, " + line + ", " + col + ");\n";

	// instance fields (`let self.x` in the class body): declared at class level, initialised by the constructor
	std::vector<Stmt *> instanceFields;
	auto collect = [&](const std::vector<Stmt *> &body, AccessLevel access) {
		for (auto *st : body)
			if (st->type == StmtType::LET) {
				auto let = static_cast<LetStmt *>(st);
				if (let->name.rfind("self.", 0) == 0) {
					if (!let->accessExplicit) {
						let->access = access;
						let->accessExplicit = true;
					}
					instanceFields.push_back(let);
				}
			}
	};
	collect(c->publicBody, AccessLevel::PUBLIC);
	collect(c->privateBody, AccessLevel::PRIVATE);
	collect(c->protectedBody, AccessLevel::PROTECTED);

	auto emitField = [&](const std::string &rawName, Expr *value, int flags, const std::shared_ptr<TypeSpec> &spec, int ln) {
		std::string prop = rawName;
		bool isInstance = false;
		if (prop.rfind("self.", 0) == 0) {
			prop = prop.substr(5);
			isInstance = true;
		} else if (prop.rfind("obj.", 0) == 0)
			prop = prop.substr(4);
		std::string val = (isInstance || !value) ? "Value::NoType()" : transpileExpr(value);
		std::string sp = (!isInstance && value && spec) ? spec->str() : "";
		output += "    __y_class_field(__k, __y_val(" + val + "), " + std::to_string(flags) + ", " + cppStr(prop) + ", " + cppStr(sp) + ", " + std::to_string(ln) + ", 0);\n";
	};
	auto body = [&](const std::vector<Stmt *> &stmts, AccessLevel access) {
		for (auto *st : stmts) {
			if (st->type == StmtType::FUNC) {
				auto *fn = static_cast<FuncStmt *>(st);
				std::vector<Stmt *> inits;
				if (fn->name == "__construct__")
					inits = instanceFields;
				sectionAccess = access;
				std::string expr = transpileMethod(cn, fn, (int)access, inits);
				sectionAccess = AccessLevel::PUBLIC;
				output += "    __y_class_method(__k, " + expr + ", " + std::to_string((int)access) + ", " + std::to_string(st->line) + ", 0);\n";
			} else if (st->type == StmtType::LET) {
				auto let = static_cast<LetStmt *>(st);
				int flags = (int)(let->accessExplicit ? let->access : access) | (let->isConst ? 4 : 0) | ((let->isLocked || (let->spec && let->spec->alts.empty())) ? 8 : 0);
				emitField(let->name, let->value, flags, let->spec, let->line);
			} else if (st->type == StmtType::MULTI_LET) {
				auto ml = static_cast<MultiLetStmt *>(st);
				for (size_t i = 0; i < ml->names.size(); i++) {
					int flags = (int)(ml->accesses[i] != AccessLevel::PUBLIC ? ml->accesses[i] : access) | (ml->isConsts[i] ? 4 : 0) | (ml->isLocked ? 8 : 0);
					emitField(ml->names[i], i < ml->values.size() ? ml->values[i] : nullptr, flags, nullptr, ml->line);
				}
			}
		}
	};
	body(c->publicBody, AccessLevel::PUBLIC);
	body(c->privateBody, AccessLevel::PRIVATE);
	body(c->protectedBody, AccessLevel::PROTECTED);
	bool ownCtor = false;
	for (auto *b : {&c->publicBody, &c->privateBody, &c->protectedBody})
		for (auto *st : *b)
			if (st->type == StmtType::FUNC && static_cast<FuncStmt *>(st)->name == "__construct__")
				ownCtor = true;
	if (!ownCtor && !instanceFields.empty()) { // no constructor to carry the field declarations: a hidden initialiser runs them
		FuncStmt init("__fields__", {}, {}, {}, ValueType::NOTYPE, false, false);
		init.line = c->line;
		std::string expr = transpileMethod(cn, &init, (int)AccessLevel::PRIVATE, instanceFields);
		output += "    __y_class_method(__k, " + expr + ", " + std::to_string((int)AccessLevel::PRIVATE) + ", " + line + ", 0);\n";
	}
	output += "    " + var + " = static_cast<ClassObject *>(__k.ref.get());\n";
	output += "    __y_define_class(current_env, " + cppStr(cn) + ", __k, " + line + ", " + col + ");\n";
	output += "    }\n";
	shadowWithEnv(cn);
}

std::string CppTranspiler::finalize(const std::string &scriptName) {
	stringstream ss;
	ss << "// Auto generated by y-- transpiler DO NOT EDIT THIS FILE!!!\n";
	ss << "#include \"ylang/transpiler_runtime.hpp\"\n\n";
	if (g_usesPos || std::getenv("YMM_TP_POS")) // the program reads an error's position: see wantsPosExpr
		ss << "#define __Y_AT(L, C, ...) __y_at_wrap(L, C, [&]() -> decltype(auto) { return (__VA_ARGS__); })\n"
			  "#define __Y_AT_STMT(L, C, ...) try __VA_ARGS__ catch (LangError &_pe) { if (_pe.line == 0) { _pe.line = L; _pe.col = C; } throw; }\n\n";
	else
		ss << "#define __Y_AT(L, C, ...) (__VA_ARGS__)\n#define __Y_AT_STMT(L, C, ...) __VA_ARGS__\n\n";

	ss << "// --- Global Constants ---\n" << globalDecls << "\n";
	ss << "// --- User Function Declarations ---\n";
	ss << userFunctionDecls << "\n";
	ss << "// --- User Function Definitions ---\n";
	ss << userFunctionDefs << "\n";


	ss << "static int __y_main(int argc, char* argv[]) {\n";
	ss << "    __y_stack_init((char *)__builtin_frame_address(0));\n";
	ss << "    __y_script_name = " << cppStr(scriptName + ".ymm") << ";\n";
	ss << "    try {\n";
	ss << "    Interpreter transpiled_interp;\n";
	ss << "    y_transpile_interp = &transpiled_interp;\n";
	ss << "    y_transpile_globals = transpiled_interp.env;\n";
	ss << "    transpiled_vm.globals = y_transpile_globals;\n";
	ss << "    transpiled_vm.methodResolver = [&](MethodCallExpr *m) { return transpiled_interp.Resolve_methods(m); };\n";
	ss << "    transpiled_vm.importResolver = [&](std::string l, std::vector<std::string> sy, std::shared_ptr<Env> te) { transpiled_interp.resolveImport(l, sy, te); };\n";
	ss << "    std::shared_ptr<Env> current_env = y_transpile_globals;\n";
	ss << "    { auto _r = y_transpile_globals->vars.find(\"range\"); if (_r != y_transpile_globals->vars.end()) __y_range_builtin = _r->second.value.ref; }\n\n";

	ss << userFunctionRegistrations << "\n";
	ss << output;

	if (hasUserMain) {
		// same as the VM: main() gets nothing, main(*a) a tuple (script path first), main(a) a list of the words after it
		const auto &params = userFunctions["main"].params;
		if (params.empty()) {
			ss << "    y_user_main();\n";
		} else if (params[0].isVariadic) {
			ss << "    std::vector<Value> args_vec;\n";
			ss << "    args_vec.push_back(Value::String(" << cppStr(scriptName + ".ymm") << "));\n";
			ss << "    for (int i = 1; i < argc; i++) args_vec.push_back(Value::String(argv[i]));\n";
			ss << "    y_user_main(Value::Tuple(args_vec));\n";
		} else {
			ss << "    std::vector<Value> args_vec;\n";
			ss << "    for (int i = 1; i < argc; i++) args_vec.push_back(Value::String(argv[i]));\n";
			ss << "    __y_call(y_transpile_globals->get(\"main\"), {Value::List(args_vec)});\n";
		}
	}

	ss << "    __y_pending();\n";
	ss << "    runExitDestructors();\n"; // objects still alive get their __destruct__, oldest first, before the program ends
	ss << "    } catch (...) {\n";
	ss << "        return __y_report_uncaught();\n";
	ss << "    }\n";
	ss << "    return 0;\n";
	ss << "}\n";
	ss << "int main(int argc, char* argv[]) { return __y_run_big_stack(__y_main, argc, argv); }\n";
	// drop the block EnvRestorers whose block never declared anything in current_env
	std::string code = ss.str(), out;
	out.reserve(code.size());
	for (size_t pos = 0; pos < code.size();) {
		size_t end = code.find('\n', pos);
		end = (end == std::string::npos) ? code.size() : end + 1;
		if (code[pos] != '\x01') {
			out.append(code, pos, end - pos);
		} else { // a block restorer: kept (without its marker) only when the block declared something in current_env
			size_t close = code.find('\x01', pos + 1);
			if (envNeeded[std::stoi(code.substr(pos + 1, close - pos - 1))])
				out.append(code, close + 1, end - close - 1);
		}
		pos = end;
	}
	return out;
}
