#include "internal.hpp"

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

bool containsReturn(const std::vector<Stmt *> &stmts) {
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

// a `throw Type, msg` that no try of the function surrounds (reached through blocks, branches, loops and switches only)
bool hasPlainThrow(const std::vector<Stmt *> &stmts) {
	for (Stmt *st : stmts) {
		if (!st)
			continue;
		switch (st->type) {
		case StmtType::THROW:
			if (!static_cast<ThrowStmt *>(st)->errorType.empty())
				return true;
			break;
		case StmtType::IF: {
			auto i = static_cast<IfStmt *>(st);
			if (hasPlainThrow(i->body) || hasPlainThrow(i->elseBody))
				return true;
			for (auto &el : i->elifs)
				if (hasPlainThrow(el.second))
					return true;
			break;
		}
		case StmtType::WHILE:
			if (hasPlainThrow(static_cast<WhileStmt *>(st)->body))
				return true;
			break;
		case StmtType::DO_WHILE:
			if (hasPlainThrow(static_cast<DoWhileStmt *>(st)->body))
				return true;
			break;
		case StmtType::FOR:
			if (hasPlainThrow(static_cast<ForStmt *>(st)->body))
				return true;
			break;
		case StmtType::FOR_EACH:
			if (hasPlainThrow(static_cast<ForEachStmt *>(st)->body))
				return true;
			break;
		default:
			break;
		}
	}
	return false;
}

// does the program contain a `delete` statement or a `__destruct__` anywhere (function, class method, nested block)?
bool containsDelete(const std::vector<Stmt *> &stmts) {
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
void collectBoundNames(const std::vector<Stmt *> &stmts, std::set<std::string> &out) {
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

// Is the by-value parameter `p` of a function only READ, as `p[i]`? Then a call may hand the callee the caller's list without the copy
// a by-value call makes: the callee cannot write it, keep it, return it or pass it on, and (checked at the call site) cannot run
// user code that writes it. Since the elements of the list may be objects with operator methods, the call also checks at run time that
// the list holds only scalars (__y_shallow_ro), and the walk reads no variable but `p` and its own locals (a global or another parameter may
// hold an object whose `__plus__` writes the list), and writes only its own locals (dropping a global's object may run a destructor). The walk knows a small set of statements and expressions; anything else (a lambda, a nested function,
// a try, a method call, `p` anywhere but as the base of an index, an `@` argument, an assignment to an index or a field, ...) makes the
// answer false, and the caller copies as before. `calls` collects the names the body calls: only the built-ins `abs` and `length`
// are accepted (a call of anything else could run code that writes the caller's list).
struct RoWalk {
	const std::string &p;
	std::set<std::string> calls;
	std::set<std::string> locals; // names this body declared so far (block scoped): they only ever hold values computed from scalars
	bool ok = true;
	explicit RoWalk(const std::string &name) : p(name) {}
	void expr(Expr *e, bool indexBase = false) {
		if (!e || !ok)
			return;
		switch (e->type) {
		case ExprType::NUMBER:
		case ExprType::STRING:
		case ExprType::BOOL:
			return;
		case ExprType::VAR:
			if (static_cast<VarExpr *>(e)->name == p ? !indexBase : !locals.count(static_cast<VarExpr *>(e)->name))
				ok = false;
			return;
		case ExprType::BINARY: {
			auto b = static_cast<BinExpr *>(e);
			expr(b->left);
			expr(b->right);
			return;
		}
		case ExprType::TERNARY: {
			auto t = static_cast<TernaryExpr *>(e);
			expr(t->condition);
			expr(t->trueBranch);
			expr(t->falseBranch);
			return;
		}
		case ExprType::RANGE: {
			auto r = static_cast<RangeExpr *>(e);
			expr(r->start);
			expr(r->end);
			expr(r->step);
			return;
		}
		case ExprType::INDEX: { // p[i], p[i][j]: a read (writes are assignments, and those are refused below)
			auto i = static_cast<IndexExpr *>(e);
			expr(i->base, true);
			expr(i->index);
			return;
		}
		case ExprType::CALL: {
			auto c = static_cast<CallExpr *>(e);
			if (c->callee || (c->name != "abs" && c->name != "length")) {
				ok = false;
				return;
			}
			for (auto m : c->modes)
				if (m != CopyMode::SHALLOW)
					ok = false;
			calls.insert(c->name);
			for (auto a : c->args)
				expr(a);
			return;
		}
		default:
			ok = false;
			return;
		}
	}
	void stmts(const std::vector<Stmt *> &body) {
		std::set<std::string> saved = locals;
		for (Stmt *st : body)
			stmt(st);
		locals = saved;
	}
	void stmt(Stmt *st) {
		if (!st || !ok)
			return;
		switch (st->type) {
		case StmtType::LET: {
			auto l = static_cast<LetStmt *>(st);
			if (l->name == p || l->spec)
				ok = false;
			expr(l->value);
			locals.insert(l->name);
			return;
		}
		case StmtType::ASSIGN: {
			auto a = static_cast<AssignStmt *>(st);
			if (!a->target || a->target->type != ExprType::VAR || static_cast<VarExpr *>(a->target)->name == p || !locals.count(static_cast<VarExpr *>(a->target)->name)) {
				ok = false;
				return;
			}
			expr(a->value);
			return;
		}
		case StmtType::RETURN:
			expr(static_cast<ReturnStmt *>(st)->value);
			return;
		case StmtType::EXPR:
			expr(static_cast<ExprStmt *>(st)->expr);
			return;
		case StmtType::IF: {
			auto i = static_cast<IfStmt *>(st);
			expr(i->condition);
			stmts(i->body);
			for (auto &el : i->elifs) {
				expr(el.first);
				stmts(el.second);
			}
			stmts(i->elseBody);
			return;
		}
		case StmtType::WHILE: {
			auto w = static_cast<WhileStmt *>(st);
			expr(w->condition);
			stmts(w->body);
			return;
		}
		case StmtType::FOR_EACH: {
			auto f = static_cast<ForEachStmt *>(st);
			for (auto &v : f->loopVars)
				if (v == p)
					ok = false;
			for (bool r : f->isRef)
				if (r)
					ok = false;
			for (auto c : f->collections)
				expr(c);
			{
				std::set<std::string> saved = locals;
				for (auto &v : f->loopVars)
					locals.insert(v);
				stmts(f->body);
				locals = saved;
			}
			return;
		}
		case StmtType::BREAK:
		case StmtType::CONTINUE:
			return;
		default:
			ok = false;
			return;
		}
	}
};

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
	g_usesPos = posTracking;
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

		for (size_t i = 0; i < func->params.size(); i++) { // read-only by-value parameters (see RoWalk)
			const auto &p = func->params[i];
			bool ro = !func->isCached && p.mode == CopyMode::SHALLOW && !p.isVariadic && !p.isKwargs && !p.spec && !p.isConst && info.paramTypeStrs[i] == "Value";
			if (ro) {
				RoWalk w(p.name);
				w.stmts(func->body);
				ro = w.ok;
				if (ro)
					info.roCalls.insert(w.calls.begin(), w.calls.end());
			}
			info.roParam.push_back(ro);
		}

		info.ntThrow = !programHasDelete && func->name != "main" && info.returnTypeStr == "Value" && !func->isCached && !func->returnSpec && !func->returnsConst && !func->returnsRef &&
						   func->defaultRetArgs.empty() && hasPlainThrow(func->body);
		userFunctions[fkey] = info;

		userFunctionDecls += std::string(info.ntThrow ? "template <bool NT = false> " : "") + "inline auto " + info.cppName + "(" + paramsStr + ") -> " + info.returnTypeStr + ";\n";
	}
}
