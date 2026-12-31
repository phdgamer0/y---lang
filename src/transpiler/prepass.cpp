#include "internal.hpp"
#include "../strict_walk.hpp"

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
		if (g_constToRef && !isConst)
			return "Value&"; // a `long long&` carries no const flag: a write to it would change the caller's const
		if (type == ValueType::INT)
			return isConst ? "const long long&" : "long long&";
		if (type == ValueType::FLOAT)
			return isConst ? "const double&" : "double&";
		if (type == ValueType::BOOL)
			return isConst ? "const bool&" : "bool&";
		// a `@s: string` parameter is a Value&: the caller's variable lives in an Env slot (a Value), which a std::string& cannot alias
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
		locals = std::move(saved);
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
				locals = std::move(saved);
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

// A typed scalar parameter (`a: int`) is a C++ `long long`, which cannot carry the const flag or the lock of the caller's value: a VM callee that
// stores to it raises `Cannot assign to const variable` / the lock error. A parameter that the body stores to (assignment, `++`, aliased), or passes
// on by name to a parameter that is stored to, therefore stays a Value (bound in the Env, locked), like every other typed parameter that the C++
// signature does not carry. Not covered: a parameter passed on to a method, a lambda or a function value.
void CppTranspiler::paramUses(FuncStmt *func, const UserFunctionInfo &info, std::vector<bool> &direct, std::vector<std::vector<std::pair<std::string, int>>> &passed) {
	auto savedDecls = decls;
	auto savedFnNames = g_fnNames;
	auto savedLetDecl = letDecl;
	auto savedVarDecl = varDecl;
	auto savedParamDecl = paramDecl;
	(void)info;
	analyzeFunction(func);
	direct.assign(func->params.size(), false);
	passed.assign(func->params.size(), {});
	for (size_t i = 0; i < func->params.size(); i++) {
		const LocalDecl &d = decls[paramDecl[i]];
		direct[i] = !d.stores.empty() || d.incDec || d.escapes || d.changed;
		passed[i] = d.passed;
	}
	decls = std::move(savedDecls);
	g_fnNames = std::move(savedFnNames);
	letDecl = std::move(savedLetDecl);
	varDecl = std::move(savedVarDecl);
	paramDecl = std::move(savedParamDecl);
}

static bool isScalarParamType(const std::string &t) { return t == "long long" || t == "double" || t == "bool" || t == "std::string"; }

void CppTranspiler::demoteWrittenParams(FuncStmt *func, UserFunctionInfo &info, size_t first) {
	bool any = false;
	for (size_t i = first; i < info.params.size(); i++)
		any = any || isScalarParamType(info.paramTypeStrs[i]);
	std::vector<bool> direct;
	std::vector<std::vector<std::pair<std::string, int>>> passed;
	if (any)
		paramUses(func, info, direct, passed);
	info.paramWrites.assign(info.params.size(), false);
	for (size_t i = first; any && i < info.params.size(); i++) {
		bool w = direct[i];
		for (auto &pr : passed[i]) {
			auto callee = findUserFn(pr.first);
			if (callee != userFunctions.end() && pr.second < (int)callee->second.paramWrites.size() && callee->second.paramWrites[pr.second])
				w = true;
		}
		info.paramWrites[i] = w;
		if (w && isScalarParamType(info.paramTypeStrs[i]))
			info.paramTypeStrs[i] = "Value";
	}
}


// Can the reference bound to the `@p` parameter outlive the call? Conservative, a whitelist: `p` may only be read as an operand, indexed, have a
// field read / written, be assigned to or `++`ed, or be passed on (with or without `@`) to a user function whose parameter provably does not escape.
// Anything else (stored in a variable, list, dict, field, returned, `@p`, captured by a lambda / nested function / comprehension, passed to an
// unknown callee, a method call on it, ...) is an escape. Calls to the listed built-ins only read their arguments (a name the program binds is not one).
struct EscWalk {
	CppTranspiler &T;
	const std::string &p;
	const std::set<std::string> &bound;
	bool esc = false, retRaw = false; // retRaw: the function returns a reference (`-> @`)
	int cap = 0; // > 0 inside a lambda, nested function or comprehension: any mention of p is an escape
	EscWalk(CppTranspiler &t, const std::string &name, const std::set<std::string> &b) : T(t), p(name), bound(b) {}
	static bool pureBuiltin(const std::string &n) {
		static const std::set<std::string> names = {"print", "println", "eprint", "eprintln", "len", "length", "str", "int", "float", "bool", "abs", "min", "max", "typeof", "sqrt", "floor", "ceil", "round", "pow"};
		return names.count(n) > 0;
	}
	void expr(Expr *e, bool raw) {
		if (!e || esc)
			return;
		switch (e->type) {
		case ExprType::NUMBER: case ExprType::STRING: case ExprType::BOOL: case ExprType::OMIT_MARKER_EXPR:
			return;
		case ExprType::VAR:
			if (static_cast<VarExpr *>(e)->name == p && (raw || cap))
				esc = true;
			return;
		case ExprType::BINARY: {
			auto b = static_cast<BinExpr *>(e);
			bool pass = b->op == TokenType::AND || b->op == TokenType::OR; // `a or p` gives an operand
			expr(b->left, pass && raw);
			expr(b->right, pass && raw);
			return;
		}
		case ExprType::TERNARY: {
			auto t = static_cast<TernaryExpr *>(e);
			expr(t->condition, false);
			expr(t->trueBranch, raw);
			expr(t->falseBranch, raw);
			return;
		}
		case ExprType::INC_DEC: expr(static_cast<IncDecExpr *>(e)->expr, false); return;
		case ExprType::FSTRING: for (auto x : static_cast<FStringExpr *>(e)->parts) expr(x, false); return;
		case ExprType::INDEX: expr(static_cast<IndexExpr *>(e)->base, false); expr(static_cast<IndexExpr *>(e)->index, false); return;
		case ExprType::GET: expr(static_cast<GetExpr *>(e)->object, false); return;
		case ExprType::SLICE: {
			auto s = static_cast<SliceExpr *>(e);
			expr(s->start, false); expr(s->end, false); expr(s->step, false);
			return;
		}
		case ExprType::RANGE: {
			auto r = static_cast<RangeExpr *>(e);
			expr(r->start, false); expr(r->end, false); expr(r->step, false);
			return;
		}
		case ExprType::OWNERSHIP: {
			auto o = static_cast<OwnershipExpr *>(e);
			expr(o->expr, o->mode != CopyMode::DEEP);
			return;
		}
		case ExprType::LIST: for (auto x : static_cast<ListExpr *>(e)->elements) expr(x, false); return;
		case ExprType::SET: for (auto x : static_cast<SetExpr *>(e)->elements) expr(x, false); return;
		case ExprType::TUPLE: for (auto x : static_cast<TupleExpr *>(e)->elements) expr(x, false); return;
		case ExprType::VECTOR: for (auto x : static_cast<VectorExpr *>(e)->elements) expr(x, false); return;
		case ExprType::DICT: for (auto &kv : static_cast<DictExpr *>(e)->items) { expr(kv.first, false); expr(kv.second, false); } return;
		case ExprType::SPREAD: expr(static_cast<SpreadExpr *>(e)->expr, true); return;
		case ExprType::METHOD_CALL: {
			auto m = static_cast<MethodCallExpr *>(e);
			expr(m->object, true); // `p.m()`: the method may keep `self`
			for (auto a : m->args) expr(a, true);
			return;
		}
		case ExprType::COMPREHENSION: {
			auto c = static_cast<CompExpr *>(e);
			cap++;
			expr(c->expression, true); expr(c->valueExpr, true); expr(c->iterable, true); expr(c->filter, true);
			for (auto &cl : c->rest) { expr(cl.iterable, true); expr(cl.cond, true); }
			cap--;
			return;
		}
		case ExprType::LAMBDA: {
			auto l = static_cast<LambdaExpr *>(e);
			cap++;
			for (auto &pr : l->params) expr(pr.defaultValue, true);
			stmts(l->body);
			cap--;
			return;
		}
		case ExprType::CALL: call(static_cast<CallExpr *>(e)); return;
		default: esc = true; return;
		}
	}
	void call(CallExpr *c) {
		if (c->callee) { // a call on an expression: unknown target
			expr(c->callee, true);
			for (auto a : c->args) expr(a, true);
			return;
		}
		auto it = T.findUserFn(c->name);
		if (it == T.userFunctions.end()) {
			bool pure = pureBuiltin(c->name) && !bound.count(c->name) && !T.userFunctions.count(c->name);
			for (size_t i = 0; i < c->args.size(); i++) {
				bool refMode = i < c->modes.size() && c->modes[i] != CopyMode::SHALLOW;
				expr(c->args[i], !pure || refMode);
			}
			return;
		}
		const auto &info = it->second;
		bool plain = info.variadicIdx < 0 && info.kwargsIdx < 0 && c->args.size() <= info.params.size();
		for (size_t i = 0; i < c->args.size(); i++) {
			Expr *a = c->args[i];
			CopyMode m = i < c->modes.size() ? c->modes[i] : CopyMode::SHALLOW;
			bool kw = a && a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON;
			if (a && a->type == ExprType::VAR && static_cast<VarExpr *>(a)->name == p) {
				if (cap || !plain || kw) { esc = true; return; }
				bool calleeRef = info.params[i].mode == CopyMode::REF;
				if (calleeRef ? (i >= info.refEscapes.size() || info.refEscapes[i]) : m != CopyMode::SHALLOW) { esc = true; return; }
			} else
				expr(a, kw || m != CopyMode::SHALLOW || !plain);
		}
	}
	void stmts(const std::vector<Stmt *> &b) {
		for (Stmt *s : b) stmt(s);
	}
	void stmt(Stmt *st) {
		if (!st || esc)
			return;
		switch (st->type) {
		case StmtType::BREAK: case StmtType::CONTINUE: return;
		case StmtType::SKIP: expr(static_cast<SkipStmt *>(st)->count, false); return;
		case StmtType::EXPR: expr(static_cast<ExprStmt *>(st)->expr, false); return;
		case StmtType::RETURN: expr(static_cast<ReturnStmt *>(st)->value, retRaw); return;
		case StmtType::LET: {
			auto l = static_cast<LetStmt *>(st);
			if (l->name == p) esc = true;
			if (l->spec) for (auto d : l->spec->defaults) expr(d, true);
			expr(l->value, false);
			return;
		}
		case StmtType::MULTI_LET: {
			auto l = static_cast<MultiLetStmt *>(st);
			for (auto &n : l->names) if (n == p) esc = true;
			for (auto v : l->values) expr(v, false);
			return;
		}
		case StmtType::ASSIGN: {
			auto a = static_cast<AssignStmt *>(st);
			expr(a->target, false);
			expr(a->value, false);
			return;
		}
		case StmtType::MULTI_ASSIGN: {
			auto a = static_cast<MultiAssignStmt *>(st);
			for (auto t : a->targets) expr(t, false);
			for (auto v : a->values) expr(v, false);
			return;
		}
		case StmtType::DELETE: expr(static_cast<DeleteStmt *>(st)->target, true); return;
		case StmtType::THROW: expr(static_cast<ThrowStmt *>(st)->message, false); return;
		case StmtType::ASSERT: expr(static_cast<AssertStmt *>(st)->condition, false); expr(static_cast<AssertStmt *>(st)->message, false); return;
		case StmtType::IF: {
			auto i = static_cast<IfStmt *>(st);
			expr(i->condition, false); stmts(i->body);
			for (auto &el : i->elifs) { expr(el.first, false); stmts(el.second); }
			stmts(i->elseBody);
			return;
		}
		case StmtType::WHILE: expr(static_cast<WhileStmt *>(st)->condition, false); stmts(static_cast<WhileStmt *>(st)->body); return;
		case StmtType::DO_WHILE: expr(static_cast<DoWhileStmt *>(st)->condition, false); stmts(static_cast<DoWhileStmt *>(st)->body); return;
		case StmtType::FOR: {
			auto f = static_cast<ForStmt *>(st);
			stmts(f->inits); expr(f->condition, false); stmts(f->steps); stmts(f->body);
			return;
		}
		case StmtType::FOR_EACH: {
			auto f = static_cast<ForEachStmt *>(st);
			for (auto &v : f->loopVars) if (v == p) esc = true;
			bool anyRef = false;
			for (bool r : f->isRef) anyRef = anyRef || r;
			for (auto c : f->collections) expr(c, anyRef);
			stmts(f->body);
			return;
		}
		case StmtType::SWITCH: {
			auto sw = static_cast<SwitchStmt *>(st);
			expr(sw->target, false);
			for (auto &c : sw->cases) { expr(c.value, false); stmts(c.body); }
			stmts(sw->defaultBody);
			return;
		}
		case StmtType::TRY: {
			auto t = static_cast<TryStmt *>(st);
			stmts(t->tryBlock); stmts(t->elseBlock); stmts(t->finallyBlock);
			for (auto &c : t->catches) { if (c.binding == p) esc = true; stmts(c.body); }
			return;
		}
		case StmtType::FUNC: { // a nested function sees the enclosing locals
			auto f = static_cast<FuncStmt *>(st);
			cap++;
			for (auto &pr : f->params) expr(pr.defaultValue, true);
			stmts(f->body);
			cap--;
			return;
		}
		default: esc = true; return; // CLASS, IMPORT, ...
		}
	}
};

// does the program hand a const (`let const`, a const parameter or loop variable) or a place inside something (`@l[i]`, `@o.f`) to an `@` parameter? By name: a shared name only costs the native parameter type
static bool handsConstToRef(const std::vector<Stmt *> &program) {
	std::set<std::string> consts, refFns, refs; // functions with an `@` parameter; names passed as `@x`
	std::vector<std::pair<std::string, std::string>> plain; // function, name of a plain argument
	bool place = false; // `@l[i]` or `@o.f`: whether the container or object is const shows only at run time
	auto isPlace = [](const Expr *e) { return e && (e->type == ExprType::INDEX || e->type == ExprType::GET); };
	auto params = [&](const std::string &fn, const std::vector<ParamSpec> &ps) {
		for (auto &p : ps) {
			if (p.isConst) consts.insert(p.name);
			else if (p.mode == CopyMode::REF) refFns.insert(fn);
		}
	};
	std::function<void(const std::vector<Stmt *> &)> body;
	auto onStmt = [&](Stmt *s) {
		if (s->type == StmtType::LET && static_cast<LetStmt *>(s)->isConst)
			consts.insert(static_cast<LetStmt *>(s)->name);
		else if (s->type == StmtType::FOR_EACH) {
			auto f = static_cast<ForEachStmt *>(s);
			for (size_t i = 0; i < f->loopVars.size(); i++)
				if (i < f->isConst.size() && f->isConst[i]) consts.insert(f->loopVars[i]);
		} else if (s->type == StmtType::FUNC) {
			auto f = static_cast<FuncStmt *>(s);
			params(f->name, f->params);
			body(f->body);
		} else if (s->type == StmtType::CLASS)
			for (auto *b : {&static_cast<ClassStmt *>(s)->publicBody, &static_cast<ClassStmt *>(s)->protectedBody, &static_cast<ClassStmt *>(s)->privateBody})
				body(*b);
	};
	auto onExpr = [&](Expr *e) {
		if (e->type == ExprType::OWNERSHIP) {
			auto o = static_cast<OwnershipExpr *>(e);
			if (o->mode == CopyMode::REF && o->expr && o->expr->type == ExprType::VAR)
				refs.insert(static_cast<VarExpr *>(o->expr)->name);
			place = place || (o->mode == CopyMode::REF && isPlace(o->expr));
		} else if (e->type == ExprType::LAMBDA) {
			params("", static_cast<LambdaExpr *>(e)->params);
			body(static_cast<LambdaExpr *>(e)->body);
		} else if (e->type == ExprType::CALL) {
			auto c = static_cast<CallExpr *>(e);
			for (size_t i = 0; i < c->args.size(); i++)
				if (isPlace(c->args[i])) {
					if (i < c->modes.size() && c->modes[i] == CopyMode::REF) place = true;
					else plain.push_back({c->name, ""});
				} else if (c->args[i] && c->args[i]->type == ExprType::VAR) {
					const std::string &n = static_cast<VarExpr *>(c->args[i])->name;
					if (i < c->modes.size() && c->modes[i] == CopyMode::REF) refs.insert(n);
					else plain.push_back({c->name, n});
				}
		}
	};
	body = [&](const std::vector<Stmt *> &b) { sw::visitStmts(b, onStmt, onExpr); };
	body(program);
	for (auto &n : refs)
		if (consts.count(n)) return true;
	for (auto &[fn, n] : plain)
		if (refFns.count(fn) && (n.empty() || consts.count(n))) return true;
	return place && !refFns.empty();
}

// per `@` parameter of every top-level function: can the reference escape? (greatest fixed point: all start as "no", an escape only ever turns one to "yes")
void CppTranspiler::computeRefEscapes(const std::vector<Stmt *> &program) {
	std::set<std::string> bound;
	collectBoundNames(program, bound);
	std::vector<FuncStmt *> fns;
	for (Stmt *s : program)
		if (s && s->type == StmtType::FUNC)
			fns.push_back(static_cast<FuncStmt *>(s));
	for (auto f : fns) {
		auto &info = userFunctions[g_funcKey[f]];
		info.refEscapes.assign(f->params.size(), true);
		bool defaults = false; // a default expression receives earlier parameters by reference (refMaskStr)
		for (auto &p : f->params) defaults = defaults || p.defaultValue || p.defaultChunk;
		if (f->isCached || defaults) continue;
		for (size_t i = 0; i < f->params.size(); i++) {
			auto &p = f->params[i];
			if (p.mode == CopyMode::REF && !p.isVariadic && !p.isKwargs)
				info.refEscapes[i] = false;
		}
	}
	for (bool changed = true; changed;) {
		changed = false;
		for (auto f : fns) {
			auto &info = userFunctions[g_funcKey[f]];
			for (size_t i = 0; i < f->params.size(); i++) {
				if (info.refEscapes[i]) continue;
				EscWalk w(*this, f->params[i].name, bound);
				w.retRaw = f->returnsRef;
				w.stmts(f->body);
				if (w.esc) info.refEscapes[i] = changed = true;
			}
		}
	}
}

void CppTranspiler::prePass(const std::vector<Stmt *> &program) {
	programHasDelete = containsDelete(program);
	// every per-program static starts empty: `-t` may transpile twice in one process (g_funcKey is keyed by AST pointers a new program can reuse)
	g_globalNames.clear();
	g_constToRef = handsConstToRef(program);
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
		static const Interpreter builtins;
		for (Stmt *s : program) {
			if (!s || s->type != StmtType::FUNC || static_cast<FuncStmt *>(s)->name == "main")
				continue;
			auto *f = static_cast<FuncStmt *>(s);
			// one named like a built-in is an overload of it: a call that does not fit reaches the built-in
			// shortcut: not with an `@` parameter (`swap(l[0], l[1])` binds by reference only in a direct call); such a call that does not fit raises
			const bool overload = builtins.env->vars.count(f->name) && std::none_of(f->params.begin(), f->params.end(), [](const ParamSpec &q) { return q.mode == CopyMode::REF; });
			if (bound.count(f->name) || overload)
				reassignedFuncs.insert(f->name);
		}
	}
	const std::set<std::string> heldText = sw::heldTextFns(program, false);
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
			if (info.returnTypeStr == "std::string" && heldText.count(func->name))
				info.returnTypeStr = "Value";
		}

		if (func->name == "main") {
			hasUserMain = true;
		}

		std::string paramsStr;
		for (size_t i = 0; i < func->params.size(); i++) {
			const auto &p = func->params[i];
			std::string pType;
			if (p.isVariadic || p.isKwargs) {
				pType = "Value";
			} else {
				pType = getCppType(p.type, p.mode, p.isConst, false, p.mode == CopyMode::REF);
				if (pType == "const Value&" && p.mode != CopyMode::REF && p.spec) { // `const p: float | str`: an int becomes a float in the callee, so it needs a value of its own
					bool hasInt = false, hasFloat = false;
					for (const auto &t : p.spec->alts) hasInt = hasInt || t->base == ValueType::INT, hasFloat = hasFloat || t->base == ValueType::FLOAT;
					if (hasFloat && !hasInt) pType = "Value";
				}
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
			bool ro = !func->isCached && p.mode == CopyMode::SHALLOW && !p.isVariadic && !p.isKwargs && !p.spec && (info.paramTypeStrs[i] == "Value" || info.paramTypeStrs[i] == "const Value&");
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
	// the analysis reads every function's signature (call modes), so it runs once all are known; `paramWrites` of a callee decides for its callers
	std::vector<std::pair<FuncStmt *, std::string>> fns;
	for (Stmt *s : program)
		if (s && s->type == StmtType::FUNC)
			fns.push_back({static_cast<FuncStmt *>(s), g_funcKey[s]});
	std::vector<std::vector<bool>> direct(fns.size());
	std::vector<std::vector<std::vector<std::pair<std::string, int>>>> passed(fns.size());
	std::vector<std::vector<std::string>> before(fns.size());
	for (size_t k = 0; k < fns.size(); k++) {
		auto &info = userFunctions[fns[k].second];
		before[k] = info.paramTypeStrs;
		paramUses(fns[k].first, info, direct[k], passed[k]);
		info.paramWrites = direct[k];
	}
	for (bool changed = true; changed;) {
		changed = false;
		for (size_t k = 0; k < fns.size(); k++) {
			auto &info = userFunctions[fns[k].second];
			for (size_t i = 0; i < info.params.size(); i++) {
				if (info.paramWrites[i])
					continue;
				for (auto &pr : passed[k][i]) {
					auto callee = findUserFn(pr.first);
					if (callee != userFunctions.end() && pr.second < (int)callee->second.paramWrites.size() && callee->second.paramWrites[pr.second]) {
						info.paramWrites[i] = changed = true;
						break;
					}
				}
			}
		}
	}
	for (size_t k = 0; k < fns.size(); k++) {
		auto &info = userFunctions[fns[k].second];
		FuncStmt *func = fns[k].first;
		for (size_t i = 0; i < info.params.size(); i++)
			if (info.paramWrites[i] && isScalarParamType(info.paramTypeStrs[i]))
				info.paramTypeStrs[i] = "Value";
		if (before[k] == info.paramTypeStrs)
			continue;
		auto declOf = [&](const std::vector<std::string> &ts) {
			std::string ps;
			for (size_t i = 0; i < ts.size(); i++)
				ps += (i ? ", " : "") + ts[i] + " " + cppParam(func->params[i]) + (func->params[i].isVariadic ? " = Value::Tuple({})" : func->params[i].isKwargs ? " = Value::Dict({})" : "");
			return std::string(info.ntThrow ? "template <bool NT = false> " : "") + "inline auto " + info.cppName + "(" + ps + ") -> " + info.returnTypeStr + ";\n";
		};
		const std::string oldDecl = declOf(before[k]);
		size_t at = userFunctionDecls.find(oldDecl);
		if (at != std::string::npos)
			userFunctionDecls.replace(at, oldDecl.size(), declOf(info.paramTypeStrs));
	}
	computeRefEscapes(program);
}
