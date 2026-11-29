#include "internal.hpp"

// a C++ string literal with the same bytes as s
std::string cppStr(const std::string &s) {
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

std::string serializeValue(const Value &val) {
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
std::string cppParam(const ParamSpec &p) { return (p.name == "self" || p.name == "obj") ? p.name : "a_" + p.name; }

// `let x = y` stores a shallow copy, exactly when the VM's compiler emits OP_SHALLOW_COPY
std::string letValue(Expr *value, const std::string &code) {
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
std::set<std::string> g_globalNames; // names the program binds at top level (let, define, import symbols): they may shadow a built-in
std::set<std::string> g_fnNames;         // every name the function being analyzed binds (param, let, loop variable, catch binding, nested function)
// `length(x)` calls the built-in (nothing of this program can have rebound the name): the call has an int result or throws
bool lenBuiltin(CppTranspiler *t, const CallExpr *c) {
	if (c->callee || c->name != "length" || c->args.size() != 1 || !c->args[0])
		return false;
	if (!c->modes.empty() && c->modes[0] != CopyMode::SHALLOW)
		return false;
	if (c->args[0]->type == ExprType::BINARY && static_cast<BinExpr *>(c->args[0])->op == TokenType::COLON)
		return false;
	return !t->userFunctions.count("length") && !g_globalNames.count("length") && !g_fnNames.count("length") && !t->lookupNativeVar("length") && !t->lookupConst("length");
}
std::string g_curFuncName; // the function whose body is being emitted (for return type errors)
std::string specRef(const std::string &text) {
	return "[]() -> const std::shared_ptr<TypeSpec>& { static const auto s = parseTypeSpecText(" + cppStr(text) + "); return s; }()";
}

// open switches, innermost last: {id, a `continue` inside left it}. A switch is a loop in the VM (the target is evaluated again after a case body, `break` leaves).
std::vector<std::pair<int, bool>> g_openSwitches;
int g_switchCounter = 0;

// does evaluating this expression run user code (a call)? Two such operands of one operator must run left first: C++ leaves the order of
// function arguments and operands unspecified (GCC goes right to left).
bool hasCall(Expr *e) {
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
bool needsOrder(BinExpr *b) {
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

bool isNativeType(const std::string &t) { return t == "long long" || t == "double" || t == "bool"; }

std::string baseCppType(std::string t) {
	if (t.rfind("const ", 0) == 0)
		t = t.substr(6);
	if (!t.empty() && t.back() == '&')
		t.pop_back();
	return t;
}

std::string joinType(const std::string &a, const std::string &b) {
	if (a == "?")
		return b;
	if (b == "?" || a == b)
		return a;
	return "Value";
}

TokenType compoundOp(TokenType op) {
	switch (op) {
	case TokenType::PLUS_EQ: return TokenType::PLUS;
	case TokenType::MINUS_EQ: return TokenType::MINUS;
	case TokenType::STAR_EQ: return TokenType::STAR;
	case TokenType::DIV_EQ: return TokenType::SLASH;
	default: return TokenType::ASSIGN;
	}
}

// the C++ call for `cur op= val` on a value that may be an object (in-place dunders); "" for a plain `=`
std::string compoundCall(TokenType op, const std::string &cur, const std::string &val) {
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

bool intLiteral(NumberExpr *n) {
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
std::unordered_map<Stmt *, std::string> g_funcKey;
std::string funcKeyOf(FuncStmt *f) {
	auto it = g_funcKey.find(f);
	return it == g_funcKey.end() ? f->name : it->second;
}

// can evaluating the expression change anything (a call, ++/--)? Used to keep the VM's left-to-right argument order.
// a default value runs in a scope that holds the parameters before it (`prefix`: self and obj of a method)
// `let r = @x` where x has a declared type: r keeps it (the VM's compiler does the same) and names x in type errors
void inheritRefSpec(CppTranspiler *t, LetStmt *let) {
	if (let->spec || !let->value || let->value->type != ExprType::OWNERSHIP || static_cast<OwnershipExpr *>(let->value)->mode != CopyMode::REF) return;
	auto rv = dynamic_cast<VarExpr *>(static_cast<OwnershipExpr *>(let->value)->expr);
	if (!rv) return;
	const SpecInfo *src = t->findSpec(rv->name);
	if (!src) return;
	SpecInfo si{src->spec, src->owner.empty() ? rv->name : src->owner, false};
	t->setSpec(let->name, si);
}
bool mayHaveEffects(Expr *e) {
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
