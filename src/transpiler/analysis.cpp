#include "ylang/strict_emit.hpp"
#include "internal.hpp"

// an int operator below this one (through other int operators) is a + - * that may overflow
static bool wideBelow(Expr *e) {
	auto b = e && e->type == ExprType::BINARY ? static_cast<BinExpr *>(e) : nullptr;
	if (!b || !b->left)
		return false;
	for (Expr *c : {b->left, b->right}) {
		auto cb = c && c->type == ExprType::BINARY ? static_cast<BinExpr *>(c) : nullptr;
		if (!cb || !cb->left)
			continue;
		if (cb->op == TokenType::PLUS || cb->op == TokenType::MINUS || cb->op == TokenType::STAR || wideBelow(cb))
			return true;
	}
	return false;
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
if (it == userFunctions.end() || it->second.returnsRef || genericUserCall(this, static_cast<CallExpr *>(e)))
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
		if (!checked && optCompare(e))
			return "bool";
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
			if (ints && checked && wideBelow(b))
				return ""; // an operand may grow past 64 bits and come back (`x * 5 // 3`): the boxed code computes it like the VM
			return !num ? "" : unknown ? "?" : ints || checked ? "long long" : ""; // float // float may be a BigInt
		case TokenType::MOD:
			if (ints && checked && wideBelow(b))
				return "";
			return !num ? "" : unknown ? "?" : ints ? "long long" : "double";
		case TokenType::BITWISE_AND:
		case TokenType::BITWISE_OR:
		case TokenType::BITWISE_XOR:
		case TokenType::BITWISE_SHR:
			if (unknown && num)
				return "?";
			if (ints && checked && wideBelow(b))
				return "";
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

std::string asDouble(const std::string &code, const std::string &type) {
	return type == "double" ? code : "(double)(" + code + ")";
}

// checked int arithmetic: a store into `let x: int` names the variable in its overflow error (the Env path's text)
std::string g_ckName;
bool g_usesPos = false; // see wantsPosExpr
std::string ckCall(const char *op, const std::string &L, const std::string &R) {
	if (g_ckName.empty())
		return std::string("__y_ck_") + op + "(" + L + ", " + R + ")";
	return std::string("__y_ckn_") + op + "(" + L + ", " + R + ", " + cppStr(g_ckName) + ")";
}

// --- optimistic int trees (+ - * may overflow into a BigInt in the VM) ---
// Every leaf is a native int (typed local / parameter, literal, const, loop counter), so the whole expression can be evaluated again
// by the boxed code. The native steps run in the VM's order; the first overflow abandons them and the boxed code gives the VM's value.
int CppTranspiler::optOpsTop(Expr *e, bool &ovf) {
	optBudget = 48;
	return optOps(e, ovf);
}
int CppTranspiler::optOps(Expr *e, bool &ovf) {
	if (!e || g_usesPos)
		return -1;
	if (e->type == ExprType::NUMBER || e->type == ExprType::VAR)
		return exprType(e, false) == "long long" ? 0 : -1;
	if (e->type != ExprType::BINARY)
		return -1;
	if (--optBudget < 0)
		return -1; // (a tree of hundreds of operators keeps the boxed code: one lambda that large costs the C++ compiler minutes, and the walk must stay cheap)
	auto b = static_cast<BinExpr *>(e);
	if (!b->left || !b->right || needsOrder(b))
		return -1;
	switch (b->op) {
	case TokenType::PLUS: case TokenType::MINUS: case TokenType::STAR:
		ovf = true;
		break;
	case TokenType::MOD: case TokenType::BITWISE_AND: case TokenType::BITWISE_OR: case TokenType::BITWISE_XOR: case TokenType::BITWISE_SHR:
		break;
	default:
		return -1;
	}
	int l = optOps(b->left, ovf), r = l < 0 ? -1 : optOps(b->right, ovf);
	return r < 0 ? -1 : 1 + l + r;
}

static bool isCmp(TokenType t) {
	return t == TokenType::LT || t == TokenType::LTE || t == TokenType::GT || t == TokenType::GTE || t == TokenType::EQ || t == TokenType::NEQ || t == TokenType::STRICT_EQ || t == TokenType::STRICT_NEQ;
}

// a comparison of two optimistic int trees, at least one of which can overflow (or `===` / `!==` of two native ints)
bool CppTranspiler::optCompare(Expr *e) {
	auto b = static_cast<BinExpr *>(e);
	if (!b->left || !b->right || !isCmp(b->op) || needsOrder(b))
		return false;
	bool ovf = false;
	if (optOpsTop(b->left, ovf) < 0 || optOpsTop(b->right, ovf) < 0)
		return false;
	bool strict = b->op == TokenType::STRICT_EQ || b->op == TokenType::STRICT_NEQ;
	return ovf ? !noOpt : strict;
}

std::string CppTranspiler::optEmit(Expr *e, std::string &steps, int &n, std::string &decls) {
	if (e->type != ExprType::BINARY)
		return emitNative(e, false);
	auto b = static_cast<BinExpr *>(e);
	std::string L = optEmit(b->left, steps, n, decls), R = optEmit(b->right, steps, n, decls);
	std::string t = "_o" + std::to_string(n++);
	switch (b->op) {
	case TokenType::PLUS: case TokenType::MINUS: case TokenType::STAR: {
		const char *nm = b->op == TokenType::PLUS ? "add" : b->op == TokenType::MINUS ? "sub" : "mul";
		steps += "if (__builtin_expect(__builtin_" + std::string(nm) + "_overflow(" + L + ", " + R + ", &" + t + "), 0)) goto _slow; ";
		decls += t + ", ";
		return t;
	}
	case TokenType::MOD: decls += t + ", "; steps += t + " = __y_imod(" + L + ", " + R + "); "; return t; // a step: errors are raised in the VM's order
	case TokenType::BITWISE_SHR: decls += t + ", "; steps += t + " = __y_shr(" + L + ", " + R + "); "; return t;
	case TokenType::BITWISE_AND: return "(" + L + " & " + R + ")";
	case TokenType::BITWISE_OR: return "(" + L + " | " + R + ")";
	default: return "(" + L + " ^ " + R + ")";
	}
}

// rtype "bool": a comparison; "Value": the value of an int tree
std::string CppTranspiler::optLambda(Expr *e, const char *rtype) {
	auto b = static_cast<BinExpr *>(e);
	std::string slow;
	bool anyOvf = false;
	if (std::string(rtype) == "bool") {
		optOpsTop(b->left, anyOvf);
		optOpsTop(b->right, anyOvf);
	} else
		optOpsTop(e, anyOvf);
	if (anyOvf) {
		bool old = noOpt;
		noOpt = true;
		slow = transpileExpr(e);
		noOpt = old;
	}
	const bool isBool = std::string(rtype) == "bool";
	std::string steps;
	int n = 0;
	std::string decls;
	if (isBool) {
		std::string L = optEmit(b->left, steps, n, decls), R = optEmit(b->right, steps, n, decls);
		const char *op = "==";
		switch (b->op) {
		case TokenType::LT: op = "<"; break;
		case TokenType::LTE: op = "<="; break;
		case TokenType::GT: op = ">"; break;
		case TokenType::GTE: op = ">="; break;
		case TokenType::NEQ: case TokenType::STRICT_NEQ: op = "!="; break;
		default: break;
		}
		std::string body;
		if (b->op == TokenType::EQ || b->op == TokenType::NEQ) // truthiness, like OP_EQ
			body = "(__y_is_truthy(" + L + ") " + op + " __y_is_truthy(" + R + "))";
		else
			body = "(" + L + " " + op + " " + R + ")";
		if (steps.empty())
			return body;
		decls = decls.empty() ? "" : "long long " + decls.substr(0, decls.size() - 2) + "; ";
		return "[&]() -> bool { " + decls + steps + "return " + body + ";" + (anyOvf ? " _slow: return __y_is_truthy(" + slow + ");" : "") + " }()";
	}
	std::string r = optEmit(e, steps, n, decls);
	decls = decls.empty() ? "" : "long long " + decls.substr(0, decls.size() - 2) + "; ";
	return "[&]() -> Value { " + decls + steps + "return Value::Int(" + r + "); _slow: return __y_val(" + slow + "); }()";
}

// C++ for an expression whose exprType is native
std::string CppTranspiler::emitNativeRaw(Expr *e, bool checked) {
	const bool inner = ckInner; // set by a +, -, * of a checked store for its operands only
	ckInner = false;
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
			if (t == "long long" && !g_ckName.empty()) { // a BigInt result is the typed store's / return's error, with its text
				const std::string nm = g_ckName;
				return "__y_to_int_n(" + transpileExpr(e) + ", " + cppStr(nm) + ")";
			}
			return conv + "(" + transpileExpr(e) + ")";
		}
		if (!checked && optCompare(e))
			return optLambda(e, "bool");
		std::string lt = exprType(b->left, checked), rt = exprType(b->right, checked);
bool ints = lt == "long long" && rt == "long long";
			// a checked store into an int lets the operands of + - * grow past 64 bits (the VM computes them as BigInts and checks the final value only)
			const bool pm = checked && ints && (b->op == TokenType::PLUS || b->op == TokenType::MINUS || b->op == TokenType::STAR);
			ckInner = pm;
			std::string L = emitNative(b->left, checked);
			ckInner = pm;
			std::string R = emitNative(b->right, checked);
			ckInner = false;
			const bool wideOp = L.rfind("__y_w_", 0) == 0 || R.rfind("__y_w_", 0) == 0;
			if (pm && (inner || wideOp)) {
				const char *nm = b->op == TokenType::PLUS ? "add" : b->op == TokenType::MINUS ? "sub" : "mul";
				if (inner)
					return std::string("__y_w_") + nm + "(" + L + ", " + R + (g_ckName.empty() ? "" : ", " + cppStr(g_ckName)) + ")";
				return std::string("__y_wf_") + nm + "(" + L + ", " + R + ", " + (g_ckName.empty() ? std::string("nullptr") : cppStr(g_ckName)) + ")";
			}
		bool mixed = (lt == "long long" && rt == "double") || (lt == "double" && rt == "long long"); // compared exactly beyond 2**53
		switch (b->op) {
		case TokenType::PLUS:
			return ints ? ckCall("add", L, R) : "(" + asDouble(L, lt) + " + " + asDouble(R, rt) + ")";
		case TokenType::MINUS:
			if (!ints && b->unary) // the VM negates a float as 0 - x (-0.0 stays 0.0); the C++ compiler folds `0.0 - x` into `-x`
				return "__y_negd(" + asDouble(R, rt) + ")";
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
	if (e && e->type == ExprType::NUMBER && !g_usesPos) { // an int literal is a `long long` operand: the helpers' native overloads, no Value::Int call
		auto n = static_cast<NumberExpr *>(e);
		if (!n->isFloat && intLiteral(n))
			return (n->raw.empty() ? std::to_string((long long)n->val) : n->raw) + "LL";
	}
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
NumberExpr g_loopInit(0, false, "0"); // the type a range loop variable starts with: a native int
bool rangeLoopShape(const ForEachStmt *f) {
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

	auto changedInPlace = [&](const std::string &name) {
		int id = resolve(name);
		if (id >= 0)
			decls[id].changed = true;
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
				if (!c->callee && c->args[i] && c->args[i]->type == ExprType::VAR) {
					int pd = resolve(static_cast<VarExpr *>(c->args[i])->name);
					if (pd >= 0)
						decls[pd].passed.push_back({c->name, (int)i});
				}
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
			if (m->object->type == ExprType::VAR && strInPlaceMethod(m->method))
				changedInPlace(static_cast<VarExpr *>(m->object)->name);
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
		case ExprType::LAMBDA: { // its body cannot see our locals, so it is not walked; its capture list reads them (`@` keeps a reference: the variable must live in the Env)
			auto l = static_cast<LambdaExpr *>(e);
			for (const auto &c : l->captures) {
				if (c.wildcard)
					continue; // refused by the emitter
				if (c.mode == CopyMode::REF)
					escape(c.name);
				VarExpr ve(c.name);
				walkE(&ve);
			}
			break;
		}
		default:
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
				d.type = (let->value && constFits(let->spec, let->value) && (let->value->type == ExprType::NUMBER || let->value->type == ExprType::BOOL)) ? exprType(let->value, false) : "Value";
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
			if (a->target->type == ExprType::INDEX && static_cast<IndexExpr *>(a->target)->base->type == ExprType::VAR)
				changedInPlace(static_cast<VarExpr *>(static_cast<IndexExpr *>(a->target)->base)->name);
			if (a->target->type == ExprType::VAR) {
				int id = resolve(static_cast<VarExpr *>(a->target)->name);
				if (id >= 0) {
					decls[id].stores.push_back(a);
					// `r = @x.f`: the variable becomes a reference (it also keeps the object alive): it needs its slot in the Env
					if (a->value && a->value->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(a->value)->mode == CopyMode::REF)
						decls[id].escapes = true;
				}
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
		case StmtType::FUNC: {
			auto *fs = static_cast<FuncStmt *>(s);
			for (const auto &c : fs->captures) { // a nested function's capture list reads the names at the place it is defined (`@` keeps a reference: the variable must live in the Env)
				if (c.wildcard)
					continue;
				if (c.mode == CopyMode::REF)
					escape(c.name);
				VarExpr ve(c.name);
				walkE(&ve);
			}
			g_fnNames.insert(fs->name);
			sc.back()[fs->name] = -1;
			break;
		}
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
	std::set<const LocalDecl *> poisoned; // once a typed local went to Value it stays there (the analysis must converge)
	auto isSpecNative = [&](const LocalDecl *d) {
		for (auto &sn : specNatives)
			if (&decls[sn.first] == d)
				return true;
		return false;
	};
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
				if (st.empty() && d.locked && !poisoned.count(&d) && isSpecNative(&d))
					continue; // a store the transpiler cannot type into a typed local: checked at run time by the store helper (__y_st_int...), the local stays native
				t = joinType(t, st.empty() ? "Value" : st);
			}
			// shortcut: x++ on an untyped int is treated as non-overflowing (2^63 steps), so it stays native
			if (d.incDec && t != "?" && t != "long long" && t != "double")
				t = "Value";
			for (auto &sn : specNatives) // `let f: float() = 1`: not exactly the declared type, so it lives in the Env: its type must not be believed by the expressions that read it
				if (&decls[sn.first] == &d && t != "?" && t != sn.second)
					t = "Value";
			// ... unless it starts next to the limit (a literal): then ++ must grow into a BigInt
			// any other init (a variable, a parameter, a field, a call) may hold a value at the limit as well: only a small literal (or a typed int, whose overflow is an error) stays native
			if (d.incDec && t == "long long" && !d.locked && d.init && !(d.init->type == ExprType::NUMBER && std::fabs(static_cast<NumberExpr *>(d.init)->val) < 4e18))
				t = "Value";
			if (t == "Value")
				poisoned.insert(&d);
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
