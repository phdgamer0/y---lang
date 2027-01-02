#include "internal.hpp"
#include "../strict_walk.hpp"
#include "ylang/type_test.hpp"

// a C++ string literal with the same bytes as s
std::string cppStr(const std::string &s) {
	std::string out = "\"";
	size_t start = 0;
	for (unsigned char c : s) {
		if (out.size() - start > 16000) out += "\" \"", start = out.size(); // before MSVC 14.51 one string of more than 16,380 bytes is an error (C2026)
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
		std::string s = "Value::Set(ValueSet{";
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
		std::string s = "Value::Dict(ValueMap{";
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
	case ExprType::COMPREHENSION: // a fresh container nothing else holds: nothing to copy
		return code;
	default:
		return "__y_sc(__y_val(" + code + "))";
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
bool g_constToRef = false; // the program hands a const to an `@` parameter (handsConstToRef)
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
std::string CppTranspiler::varRef(const std::string &name, const char *make) const {
	if (auto *nv = lookupNativeVar(name); nv && !nv->cppType.empty()) { // not in the Env: an `@` parameter handed on, else a const parameter or loop variable (a write through the reference raises)
		const std::string cpp = nv->cppName.empty() ? name : nv->cppName;
		return nv->isRef && !nv->isConst && baseCppType(nv->cppType) == "Value" ? "__y_ref_of(" + cpp + ")" : "__y_const_ref(__y_val(" + cpp + "))";
	}
	const std::string ref = std::string(make) + "(current_env, " + cppStr(name) + ")";
	const SpecInfo *si = findSpec(name);
	return si && !si->spec.empty() ? "__y_typed_ref(" + ref + ", " + specRef(si->spec) + ", []() -> const Value & { static const Value n = Value::String(" + cppStr(si->owner.empty() ? name : si->owner) + "); return n; }())" : ref;
}

// open switches, innermost last: {id, a `continue` inside left it}. A switch is a loop in the VM (the target is evaluated again after a case body, `break` leaves).
std::vector<std::pair<int, bool>> g_openSwitches;
int g_switchCounter = 0;

// does evaluating this expression run user code or change state (a call, ++/--)? Walks every kind of expression.
CppTranspiler *g_curTranspiler = nullptr; // the transpiler running (set by transpileExprRaw): hasCall asks it whether a name is still the built-in
// `length(x)`, `abs(x)`, `min(a, b)`, `max(a, b)` while nothing of the program rebinds the name: they only read (and may raise)
static bool pureBuiltin(const CallExpr *c) {
	CppTranspiler *t = g_curTranspiler;
	if (!t || c->callee || (c->name != "length" && c->name != "abs" && c->name != "min" && c->name != "max"))
		return false;
	return !t->userFunctions.count(c->name) && !g_globalNames.count(c->name) && !g_fnNames.count(c->name) && !t->lookupNativeVar(c->name) && !t->lookupConst(c->name);
}
bool hasCall(Expr *e) {
	if (!e)
		return false;
	auto any = [](const std::vector<Expr *> &v) {
		for (Expr *x : v)
			if (hasCall(x))
				return true;
		return false;
	};
	switch (e->type) {
	case ExprType::CALL:
		if (pureBuiltin(static_cast<CallExpr *>(e)))
			return any(static_cast<CallExpr *>(e)->args);
		return true;
	case ExprType::METHOD_CALL: case ExprType::INC_DEC: // `i-- - --i`: also a side effect
		return true;
	case ExprType::BINARY: return hasCall(static_cast<BinExpr *>(e)->left) || hasCall(static_cast<BinExpr *>(e)->right);
	case ExprType::INDEX: return hasCall(static_cast<IndexExpr *>(e)->base) || hasCall(static_cast<IndexExpr *>(e)->index);
	case ExprType::GET: return hasCall(static_cast<GetExpr *>(e)->object);
	case ExprType::TERNARY: {
		auto t = static_cast<TernaryExpr *>(e);
		return hasCall(t->condition) || hasCall(t->trueBranch) || hasCall(t->falseBranch);
	}
	case ExprType::OWNERSHIP: return hasCall(static_cast<OwnershipExpr *>(e)->expr);
	case ExprType::SPREAD: return hasCall(static_cast<SpreadExpr *>(e)->expr);
	case ExprType::FSTRING: return any(static_cast<FStringExpr *>(e)->parts);
	case ExprType::LIST: return any(static_cast<ListExpr *>(e)->elements);
	case ExprType::SET: return any(static_cast<SetExpr *>(e)->elements);
	case ExprType::TUPLE: return any(static_cast<TupleExpr *>(e)->elements);
	case ExprType::VECTOR: return any(static_cast<VectorExpr *>(e)->elements);
	case ExprType::DICT:
		for (auto &kv : static_cast<DictExpr *>(e)->items)
			if (hasCall(kv.first) || hasCall(kv.second))
				return true;
		return false;
	case ExprType::RANGE: {
		auto r = static_cast<RangeExpr *>(e);
		return hasCall(r->start) || hasCall(r->end) || hasCall(r->step);
	}
	case ExprType::SLICE: {
		auto r = static_cast<SliceExpr *>(e);
		return hasCall(r->start) || hasCall(r->end) || hasCall(r->step);
	}
	case ExprType::COMPREHENSION: {
		auto c = static_cast<CompExpr *>(e);
		if (hasCall(c->expression) || hasCall(c->valueExpr) || hasCall(c->iterable) || hasCall(c->filter))
			return true;
		for (auto &cl : c->rest)
			if (hasCall(cl.iterable) || hasCall(cl.cond))
				return true;
		return false;
	}
	default: return false;
	}
}
// a comprehension body / filter without a lambda or an @reference to the comprehension variable (nothing can reach it by name, so it may be a native int)
bool simpleCompExpr(Expr *e) {
	if (!e)
		return true;
	auto all = [](const std::vector<Expr *> &v) {
		for (Expr *x : v)
			if (!simpleCompExpr(x))
				return false;
		return true;
	};
	switch (e->type) {
	case ExprType::NUMBER: case ExprType::STRING: case ExprType::BOOL: case ExprType::VAR: return true;
	case ExprType::BINARY: return simpleCompExpr(static_cast<BinExpr *>(e)->left) && simpleCompExpr(static_cast<BinExpr *>(e)->right);
	case ExprType::INDEX: return simpleCompExpr(static_cast<IndexExpr *>(e)->base) && simpleCompExpr(static_cast<IndexExpr *>(e)->index);
	case ExprType::GET: return simpleCompExpr(static_cast<GetExpr *>(e)->object);
	case ExprType::TERNARY: {
		auto t = static_cast<TernaryExpr *>(e);
		return simpleCompExpr(t->condition) && simpleCompExpr(t->trueBranch) && simpleCompExpr(t->falseBranch);
	}
	case ExprType::LIST: return all(static_cast<ListExpr *>(e)->elements);
	case ExprType::TUPLE: return all(static_cast<TupleExpr *>(e)->elements);
	case ExprType::CALL: {
		auto c = static_cast<CallExpr *>(e);
		return !c->callee && all(c->args);
	}
	case ExprType::METHOD_CALL: {
		auto c = static_cast<MethodCallExpr *>(e);
		return simpleCompExpr(c->object) && all(c->args);
	}
	case ExprType::SET: return all(static_cast<SetExpr *>(e)->elements);
	case ExprType::VECTOR: return all(static_cast<VectorExpr *>(e)->elements);
	case ExprType::FSTRING: return all(static_cast<FStringExpr *>(e)->parts);
	case ExprType::DICT:
		for (auto &kv : static_cast<DictExpr *>(e)->items)
			if (!simpleCompExpr(kv.first) || !simpleCompExpr(kv.second))
				return false;
		return true;
	case ExprType::COMPREHENSION: { // an inner comprehension sees the variable through the same native scope
		auto c = static_cast<CompExpr *>(e);
		if (!simpleCompExpr(c->expression) || !simpleCompExpr(c->valueExpr) || !simpleCompExpr(c->iterable) || !simpleCompExpr(c->filter))
			return false;
		for (auto &cl : c->rest)
			if (!simpleCompExpr(cl.iterable) || !simpleCompExpr(cl.cond))
				return false;
		return true;
	}
	default: return false;
	}
}
bool hasIncDec(Expr *e) {
	if (!e)
		return false;
	switch (e->type) {
	case ExprType::INC_DEC: return true;
	case ExprType::BINARY: return hasIncDec(static_cast<BinExpr *>(e)->left) || hasIncDec(static_cast<BinExpr *>(e)->right);
	case ExprType::INDEX: return hasIncDec(static_cast<IndexExpr *>(e)->base) || hasIncDec(static_cast<IndexExpr *>(e)->index);
	case ExprType::GET: return hasIncDec(static_cast<GetExpr *>(e)->object);
	case ExprType::OWNERSHIP: return hasIncDec(static_cast<OwnershipExpr *>(e)->expr);
	case ExprType::TERNARY: {
		auto t = static_cast<TernaryExpr *>(e);
		return hasIncDec(t->condition) || hasIncDec(t->trueBranch) || hasIncDec(t->falseBranch);
	}
	case ExprType::CALL: {
		auto c = static_cast<CallExpr *>(e);
		for (Expr *a : c->args)
			if (hasIncDec(a))
				return true;
		return hasIncDec(c->callee);
	}
	case ExprType::METHOD_CALL: {
		auto c = static_cast<MethodCallExpr *>(e);
		for (Expr *a : c->args)
			if (hasIncDec(a))
				return true;
		return hasIncDec(c->object);
	}
	default: return false;
	}
}

// The one rule for operands of one construct (binary operator, call, index, slice, method call, ...): the VM evaluates them left to
// right, each to a value. C++ orders function arguments freely (GCC: right to left) and reads variables lazily. So when one of the
// operands can run user code (hasCall) and another is not trivial, every non-trivial operand is evaluated first, in source order, into
// a temporary by value (CppTranspiler::hoistValues). Trivial: a literal, a constant, a C++ local that nothing but this function can
// reach. Two operands that can raise need the order as well: the first one's error is the program's (seqNeeded).
bool CppTranspiler::trivialOperand(Expr *e, bool strict) {
	if (!e)
		return true;
	switch (e->type) {
	case ExprType::NUMBER: case ExprType::STRING: case ExprType::BOOL: case ExprType::LAMBDA: case ExprType::OMIT_MARKER_EXPR:
		return true;
	case ExprType::VAR: {
		if (strict)
			return false;
		const std::string &n = static_cast<VarExpr *>(e)->name;
		if (n == "\x01L" || n == "\x01R")
			return true;
		if (auto *nv = lookupNativeVar(n))
			return !nv->isRef && (nv->cppType.empty() || nv->cppType.back() != '&');
		return lookupConst(n) != nullptr;
	}
	case ExprType::BINARY: { // `-1`, comparisons of trivial operands
		auto b = static_cast<BinExpr *>(e);
		if (!trivialOperand(b->left, strict) || !trivialOperand(b->right, strict))
			return false;
		switch (b->op) {
		case TokenType::LT: case TokenType::LTE: case TokenType::GT: case TokenType::GTE: case TokenType::EQ: case TokenType::NEQ:
		case TokenType::STRICT_EQ: case TokenType::STRICT_NEQ: case TokenType::NOT:
			return true;
		default:
			return b->unary && (!b->left || b->left->type == ExprType::NUMBER) && b->right && b->right->type == ExprType::NUMBER;
		}
	}
	default:
		return false;
	}
}
// can evaluating an expression without calls raise an error (an index, a missing field, a division by zero, an operator on the wrong types)?
// `number` tells whether its value is a number whatever the variables hold; one walk, long operator chains ask for every operator
bool CppTranspiler::canRaise(Expr *e, bool &number) {
	number = false;
	if (!e)
		return false;
	auto any = [&](const std::vector<Expr *> &v) { bool n; for (Expr *x : v) if (canRaise(x, n)) return true; return false; };
	switch (e->type) {
	case ExprType::NUMBER: number = true; return false;
	case ExprType::VAR: case ExprType::INC_DEC: number = isNativeType(exprType(e, false)); return false;
	case ExprType::STRING: case ExprType::BOOL: case ExprType::LAMBDA: case ExprType::OMIT_MARKER_EXPR: return false;
	case ExprType::OWNERSHIP: return canRaise(static_cast<OwnershipExpr *>(e)->expr, number);
	case ExprType::LIST: return any(static_cast<ListExpr *>(e)->elements);
	case ExprType::TUPLE: return any(static_cast<TupleExpr *>(e)->elements);
	case ExprType::TERNARY: { auto t = static_cast<TernaryExpr *>(e); return any({t->condition, t->trueBranch, t->falseBranch}); }
	case ExprType::BINARY: {
		auto b = static_cast<BinExpr *>(e);
		bool ln = true, rn;
		bool raises = b->left && canRaise(b->left, ln);
		raises |= canRaise(b->right, rn);
		switch (b->op) {
		case TokenType::AND: case TokenType::OR: case TokenType::XOR: case TokenType::NXOR: case TokenType::NAND: case TokenType::NOR: case TokenType::NOT:
		case TokenType::EQ: case TokenType::NEQ: case TokenType::STRICT_EQ: case TokenType::STRICT_NEQ: case TokenType::IS: case TokenType::IS_NOT: case TokenType::COLON:
			return raises;
		case TokenType::LT: case TokenType::LTE: case TokenType::GT: case TokenType::GTE:
			return raises || !(ln && rn);
		case TokenType::PLUS: case TokenType::MINUS: case TokenType::STAR:
			number = ln && rn;
			return raises || !number;
		case TokenType::SLASH: case TokenType::FLOOR_DIV: case TokenType::MOD:
			number = ln && rn;
			return raises || !number || b->right->type != ExprType::NUMBER || static_cast<NumberExpr *>(b->right)->val == 0;
		default: return true;
		}
	}
	default: return true;
	}
}
// does it show whether `one` (a receiver, a callee) or the arguments are evaluated first?
bool CppTranspiler::actsWith(Expr *one, const std::vector<Expr *> &args) {
	bool number;
	const bool raises = canRaise(one, number);
	return std::any_of(args.begin(), args.end(), [&](Expr *a) { return hasCall(a) || (raises && canRaise(a, number)); });
}
bool CppTranspiler::seqNeeded(const std::vector<Expr *> &es) {
	bool anyCall = false, inc = false;
	for (Expr *e : es) {
		anyCall |= hasCall(e);
		inc |= hasIncDec(e);
	}
	if (!anyCall) {
		int raising = 0;
		bool number;
		for (Expr *e : es)
			raising += canRaise(e, number);
		return raising >= 2;
	}
	int nontrivial = 0;
	for (Expr *e : es)
		nontrivial += !trivialOperand(e, inc);
	return nontrivial >= 2;
}
// replaces the code of every non-trivial operand by a temporary; returns the declarations (evaluated in source order), "" if no ordering is needed
std::string CppTranspiler::hoistValues(const std::vector<Expr *> &es, std::vector<std::string> &codes) {
	if (!seqNeeded(es))
		return "";
	bool inc = false;
	for (Expr *e : es)
		inc |= hasIncDec(e);
	std::string pre;
	for (size_t i = 0; i < es.size() && i < codes.size(); i++) {
		if (codes[i].empty() || trivialOperand(es[i], inc))
			continue;
		std::string tmp = getUniqueVar("_q");
		pre += "Value " + tmp + " = __y_val(" + codes[i] + "); ";
		codes[i] = tmp;
	}
	return pre;
}
// an expression that yields a fresh object nothing else holds: a call, a method call, an operator result
bool tempObject(Expr *e) { return e && (e->type == ExprType::CALL || e->type == ExprType::METHOD_CALL || e->type == ExprType::BINARY); }
bool CppTranspiler::needsOrder(BinExpr *b) {
	if (!b->left || !b->right)
		return false;
	if (programHasDelete && tempObject(b->left) && tempObject(b->right) && hasCall(b->left) && hasCall(b->right) && b->op != TokenType::AND && b->op != TokenType::OR && b->op != TokenType::COLON &&
		 b->op != TokenType::XOR && b->op != TokenType::NXOR && b->op != TokenType::NAND && b->op != TokenType::NOR)
		return true; // temporaries of a program with destructors: the ordered form destroys them in the VM's order
	if ((b->op == TokenType::IS || b->op == TokenType::IS_NOT) && b->right->type == ExprType::VAR && ylang_tt::isTypeName(static_cast<VarExpr *>(b->right)->name))
		return false; // `f() is int`: the type name is no value
	switch (b->op) {
	case TokenType::AND: case TokenType::OR: case TokenType::XOR: case TokenType::NXOR: case TokenType::NAND: case TokenType::NOR:
	case TokenType::COLON:
		return false; // short circuit (already sequential) or built with braces
	default:
		return seqNeeded({b->left, b->right});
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
		return "__y_set_xor(std::array<Value, 2>{__y_val(" + cur + "), __y_val(" + val + ")})";
	if (op == TokenType::AND_EQ || op == TokenType::OR_EQ)
		return barOpCode(op == TokenType::OR_EQ, cur, val);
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
bool mayHaveEffects(Expr *e) { return hasCall(e); }

// is this expression itself `@x` or a closure that captures `@x`, for one of the names? (calls: also for a call that drops the reference when it returns)
static bool takesRefOf(CppTranspiler *t, Expr *e, const std::unordered_set<std::string> &names, bool calls) {
	if (e->type == ExprType::OWNERSHIP) {
		auto o = static_cast<OwnershipExpr *>(e);
		return o->mode == CopyMode::REF && o->expr && o->expr->type == ExprType::VAR && names.count(static_cast<VarExpr *>(o->expr)->name);
	}
	if (e->type == ExprType::LAMBDA)
		for (const auto &c : static_cast<LambdaExpr *>(e)->captures)
			if (c.mode == CopyMode::REF && (c.wildcard || names.count(c.name))) return true;
	if (e->type == ExprType::CALL) { // `f(@x)`: the mode stands beside the argument; a parameter declared `@x` takes a reference without it
		auto c = static_cast<CallExpr *>(e);
		auto it = c->callee || t->reassignedFuncs.count(c->name) ? t->userFunctions.end() : t->findUserFn(c->name);
		const UserFunctionInfo *f = it == t->userFunctions.end() ? nullptr : &it->second;
		for (Expr *a : c->args)
			if (a && (a->type == ExprType::SPREAD || (a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON))) f = nullptr; // argument i need not be parameter i
		for (size_t i = 0; i < c->args.size(); i++) {
			if (!c->args[i] || c->args[i]->type != ExprType::VAR || !names.count(static_cast<VarExpr *>(c->args[i])->name)) continue;
			if (!(i < c->modes.size() && c->modes[i] == CopyMode::REF) && !(f && i < f->params.size() && f->params[i].mode == CopyMode::REF)) continue;
			if (calls || !f || i >= f->refEscapes.size() || f->refEscapes[i]) return true; // else the reference ends with the call
		}
	}
	return false;
}
bool compTakesRef(CppTranspiler *t, const CompExpr *c) {
	bool taken = false;
	for (Expr *part : {c->expression, c->valueExpr, c->filter})
		sw::visit(part, [&](Expr *e) { taken |= takesRefOf(t, e, {c->varName}, true); });
	return taken;
}

// does a loop body need a scope per iteration? It does when it directly declares a locked (`:=`) or const variable (the lock must not meet itself on the
// next round), and when `@` is taken of a variable of the round (a closure keeps the variable of its own round; a reference dies with it)
bool bodyNeedsScope(CppTranspiler *t, const std::vector<Stmt *> &body, const std::vector<std::string> &loopVars) {
	std::unordered_set<std::string> own(loopVars.begin(), loopVars.end());
	for (Stmt *st : body) {
		if (!st)
			continue;
		if (st->type == StmtType::LET) {
			auto l = static_cast<LetStmt *>(st);
			own.insert(l->name);
			if ((l->isLocked || l->isConst) && l->name.find('.') == std::string::npos)
				return true;
		} else if (st->type == StmtType::MULTI_LET) {
			auto m = static_cast<MultiLetStmt *>(st);
			own.insert(m->names.begin(), m->names.end());
			bool any = m->isLocked;
			for (bool c : m->isConsts)
				any |= c;
			if (any)
				return true;
		}
	}
	bool taken = false;
	if (!own.empty())
		sw::visitStmts(body, [](Stmt *) {}, [&](Expr *e) { taken |= takesRefOf(t, e, own, false); });
	return taken;
}

// a default that needs no scope of its own: a literal, possibly negative (`-1` is `0 - 1`)
static bool plainDefault(Expr *d) {
	if (!d)
		return true;
	if (d->type == ExprType::NUMBER || d->type == ExprType::STRING || d->type == ExprType::BOOL)
		return true;
	if (d->type == ExprType::BINARY) {
		auto b = static_cast<BinExpr *>(d);
		return b->unary && b->op == TokenType::MINUS && b->right && b->right->type == ExprType::NUMBER && (!b->left || b->left->type == ExprType::NUMBER);
	}
	return false;
}
// a call of a user function that is emitted through the general __y_call (a Value result) instead of straight to the C++ function:
// a callee expression, a spread, or a missing argument whose default runs in the callee's scope. exprType must agree with the emitter.
bool genericUserCall(CppTranspiler *t, const CallExpr *call) {
	if (call->callee)
		return true;
	for (Expr *a : call->args)
		if (a && a->type == ExprType::SPREAD)
			return true;
	auto it = t->findUserFn(call->name);
	if (it == t->userFunctions.end())
		return true;
	size_t nNormal = 0;
	bool complexDefault = false;
	for (const auto &p : it->second.params) {
		if (p.isVariadic || p.isKwargs)
			continue;
		nNormal++;
		if (p.defaultValue && !plainDefault(p.defaultValue))
			complexDefault = true;
	}
	return complexDefault && call->args.size() < nNormal;
}

// a returned const text kept in a C++ string (a const parameter, a constant of the file): the Value made of it carries the const mark, as on the VM. Any other expression: `code` as it is
std::string CppTranspiler::constTextCode(Expr *e, const std::string &code) {
	if (e && e->type == ExprType::TERNARY) {
		auto t = static_cast<TernaryExpr *>(e);
		const std::string a = constTextCode(t->trueBranch, ""), b = constTextCode(t->falseBranch, "");
		if (a.empty() && b.empty())
			return code;
		return "(" + transpileCond(t->condition) + " ? " + (a.empty() ? "__y_val(" + transpileExpr(t->trueBranch) + ")" : a) + " : " + (b.empty() ? "__y_val(" + transpileExpr(t->falseBranch) + ")" : b) + ")";
	}
	Expr *root = e;
	while (root && root->type == ExprType::INDEX) // `return s[0:3]` of a const text is const too
		root = static_cast<IndexExpr *>(root)->base;
	if (!root || root->type != ExprType::VAR)
		return code;
	const std::string &name = static_cast<VarExpr *>(root)->name;
	auto *nv = lookupNativeVar(name);
	if (nv ? !nv->isConst || baseCppType(nv->cppType) != "std::string" : !lookupConst(name))
		return code;
	return "__y_const(__y_val(" + transpileExpr(e) + "))";
}

// the result of a `-> str` function that may hand back a text somebody else holds (heldTextFns): an element, a name behind `@` and the result of a call are handed on, anything else is a copy
std::string CppTranspiler::textResult(Expr *e, const std::string &mark) {
	if (e && e->type == ExprType::TERNARY) {
		auto t = static_cast<TernaryExpr *>(e);
		return "(" + transpileCond(t->condition) + " ? " + textResult(t->trueBranch, mark) + " : " + textResult(t->falseBranch, mark) + ")";
	}
	if (!e)
		return "__y_ret_text(Value::None(), " + mark + ", false)";
	bool held = e->type == ExprType::INDEX || e->type == ExprType::CALL || e->type == ExprType::METHOD_CALL;
	if (e->type == ExprType::VAR) {
		auto *nv = lookupNativeVar(static_cast<VarExpr *>(e)->name);
		auto d = varDecl.find(e);
		held = (nv && nv->isRef) || (d != varDecl.end() && decls[d->second].refParam) || refLoopVars.count(static_cast<VarExpr *>(e)->name);
	}
	return "__y_ret_text(" + constTextCode(e, "__y_val(" + transpileExpr(e) + ")") + ", " + mark + (held ? ", true)" : ", false)");
}

// an argument that is a const or type-locked variable: the value keeps those flags into the callee (VM: the binder only adds flags)
std::string CppTranspiler::flagArg(Expr *arg, const std::string &code) {
	if (arg && arg->type == ExprType::TERNARY) { // `c if t else k`: the branch taken is the variable's value, flags included
		auto t = static_cast<TernaryExpr *>(arg);
		const std::string a = flagArg(t->trueBranch, "__y_val(" + transpileExpr(t->trueBranch) + ")"), b = flagArg(t->falseBranch, "__y_val(" + transpileExpr(t->falseBranch) + ")");
		if (a.rfind("__y_flagged", 0) != 0 && b.rfind("__y_flagged", 0) != 0)
			return code;
		return "(" + transpileCond(t->condition) + " ? " + a + " : " + b + ")";
	}
	if (!arg || arg->type != ExprType::VAR)
		return code;
	const std::string &name = static_cast<VarExpr *>(arg)->name;
	bool c = false, l = false;
	if (auto *nv = lookupNativeVar(name)) {
		if (nv->isRef || !isNativeType(baseCppType(nv->cppType))) // a string is copied by the binder: the copy is a new, unflagged object
			return code;
		c = nv->isConst;
		l = nv->isLocked;
	} else if (lookupConst(name))
		return std::string("__y_flagged_const(__y_val(") + code + "))"; // scalars and objects keep const; a string / collection is copied by the binder
	if (!c && !l)
		return code;
	return std::string("__y_flagged(__y_val(") + code + "), " + (c ? "true" : "false") + ", " + (l ? "true" : "false") + ")";
}
