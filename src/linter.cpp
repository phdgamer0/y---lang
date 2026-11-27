#include "ylang/linter.hpp"
#include "ylang/vm.hpp"
#include <unordered_map>
#include <unordered_set>

namespace {
struct Linter {
	std::vector<Diagnostic> out;
	std::unordered_set<string> globals, builtins;
	std::unordered_map<string, std::vector<string>> classParent; // parents of each class in the program
	int funcDepth = 0;		// inside a function body: a `define function` here is a nested function
	bool methodNext = false; // the next statement is a class member
	std::unordered_map<string, int> funcLine;				// top-level functions: where each is defined
	std::unordered_set<string> letGlobals;				// top-level `let` names seen so far (for redeclarations)
	bool fileImport = false; // `import "f.ymm"`: its error classes are unknown to the linter
	bool dynamicNames = false;							// `import *`: names can appear from anywhere
	std::unordered_set<string> importedNames;		// `import X from "file.ymm"`: could be an error class the linter cannot see

	struct Decl {
		int line, col;
		bool used = false;
		bool report = true; // false for globals, parameters and loop variables
		bool isRef = false; // `let q = @x`: storing into q writes x, so a store counts as a use
		bool isFunc = false; // nested functions stay callable from other nested functions (and themselves)
		bool isLet = false;	// declared by a `let` statement (a second one in the same scope is a redeclaration)
	};
	std::vector<std::unordered_map<string, Decl>> scopes;

	void warn(const char *kind, const string &title, int line, int col, const string &help = "", const string &label = "", const string &focus = "") {
		Diagnostic d;
		d.focus = focus;
		d.severity = Severity::Warning;
		d.kind = kind;
		d.title = title;
		d.line = line;
		d.col = col;
		d.label = label;
		if (!help.empty())
			d.helps.push_back(help);
		out.push_back(std::move(d));
	}

	// shadow: also check names that are never reported as unused (functions, parameters, globals)
	void declare(const string &name, int line, int col, bool report, bool shadow = false, bool isLet = false) {
		if (name.find('.') != string::npos)
			return; // self.x / obj.x are fields
		if (builtins.count(name) && (report || shadow) && line > 0)
			warn("shadowed-builtin", "'" + name + "' hides the built-in of the same name", line, col,
				"rename it; while it exists, calls to the built-in '" + name + "' reach this variable instead", "", name);
		if (isLet && line > 0) {
			bool again = scopes.empty() ? !letGlobals.insert(name).second : scopes.back().count(name) && scopes.back()[name].isLet;
			if (again)
				warn("redeclared-variable", "'" + name + "' is declared again in the same scope", line, col,
					"the second `let` replaces the first; assign with `" + name + " = ...` instead, or use another name", "", name);
		}
		if (scopes.empty())
			globals.insert(name);
		else {
			scopes.back()[name] = {line, col, false, report && name[0] != '_'};
			scopes.back()[name].isLet = isLet;
		}
	}
	bool lookedUp(const string &name) {
		for (auto &s : scopes)
			if (s.count(name))
				return true;
		return false;
	}
	void pushScope() { scopes.emplace_back(); }
	void popScope() {
		for (auto &kv : scopes.back())
			if (kv.second.report && !kv.second.used)
				warn("unused-variable", "'" + kv.first + "' is never read", kv.second.line, kv.second.col,
					"remove it, or start its name with '_' if it is unused on purpose", "", kv.first);
		scopes.pop_back();
	}
	void use(const string &name, int line, int col) {
		for (auto it = scopes.rbegin(); it != scopes.rend(); ++it) {
			auto f = it->find(name);
			if (f != it->end()) {
				f->second.used = true;
				return;
			}
		}
		if (globals.count(name) || builtins.count(name) || dynamicNames || name == "self" || name == "obj" || name == "super")
			return;
		std::vector<string> candidates(globals.begin(), globals.end());
		candidates.insert(candidates.end(), builtins.begin(), builtins.end());
		for (auto &s : scopes)
			for (auto &kv : s)
				candidates.push_back(kv.first);
		string guess = foreignErrorName(name);
		if (guess.empty())
			guess = closestMatch(name, candidates);
		warn("undefined-name", "'" + name + "' is not defined", line, col,
			guess.empty() ? "define it with `let " + name + " = ...` before this line" : "did you mean '" + guess + "'?",
			"not found in this scope");
	}

	// ---- expressions ----
	bool sameVar(Expr *a, Expr *b) {
		return a && b && a->type == ExprType::VAR && b->type == ExprType::VAR &&
				 static_cast<VarExpr *>(a)->name == static_cast<VarExpr *>(b)->name;
	}
	// the same name, field or constant-indexed element written twice: x, self.x, b[0], d["k"]
	static bool sameTarget(Expr *a, Expr *b) {
		if (!a || !b || a->type != b->type)
			return false;
		switch (a->type) {
		case ExprType::VAR:
			return static_cast<VarExpr *>(a)->name == static_cast<VarExpr *>(b)->name;
		case ExprType::GET:
			return static_cast<GetExpr *>(a)->name == static_cast<GetExpr *>(b)->name && sameTarget(static_cast<GetExpr *>(a)->object, static_cast<GetExpr *>(b)->object);
		case ExprType::INDEX: {
			auto x = static_cast<IndexExpr *>(a), y = static_cast<IndexExpr *>(b);
			return sameTarget(x->base, y->base) && sameTarget(x->index, y->index);
		}
		case ExprType::NUMBER:
			return static_cast<NumberExpr *>(a)->val == static_cast<NumberExpr *>(b)->val;
		case ExprType::STRING:
			return static_cast<StringExpr *>(a)->val == static_cast<StringExpr *>(b)->val;
		default:
			return false;
		}
	}
	static string targetText(Expr *e) {
		switch (e->type) {
		case ExprType::VAR:
			return static_cast<VarExpr *>(e)->name;
		case ExprType::GET:
			return targetText(static_cast<GetExpr *>(e)->object) + "." + static_cast<GetExpr *>(e)->name;
		case ExprType::INDEX:
			return targetText(static_cast<IndexExpr *>(e)->base) + "[" + targetText(static_cast<IndexExpr *>(e)->index) + "]";
		case ExprType::NUMBER:
			return static_cast<NumberExpr *>(e)->raw.empty() ? "n" : static_cast<NumberExpr *>(e)->raw;
		case ExprType::STRING:
			return "\"" + static_cast<StringExpr *>(e)->val + "\"";
		default:
			return "?";
		}
	}
	// the leftmost token of an expression: where a statement visibly starts (`i--` starts at i, not at --)
	static void startOf(Expr *e, int &line, int &col) {
		while (e) {
			if (e->line > 0 && (e->line < line || (e->line == line && e->col < col))) {
				line = e->line;
				col = e->col;
			}
			switch (e->type) {
			case ExprType::BINARY: e = static_cast<BinExpr *>(e)->left; break;
			case ExprType::INC_DEC: e = static_cast<IncDecExpr *>(e)->expr; break;
			case ExprType::METHOD_CALL: e = static_cast<MethodCallExpr *>(e)->object; break;
			case ExprType::INDEX: e = static_cast<IndexExpr *>(e)->base; break;
			case ExprType::GET: e = static_cast<GetExpr *>(e)->object; break;
			default: return;
			}
		}
	}
	// an expression with no effect: evaluating it and dropping the result does nothing
	static bool pure(Expr *e) {
		if (!e)
			return true;
		switch (e->type) {
		case ExprType::VAR: case ExprType::NUMBER: case ExprType::STRING: case ExprType::BOOL:
			return true;
		case ExprType::BINARY:
			return pure(static_cast<BinExpr *>(e)->left) && pure(static_cast<BinExpr *>(e)->right);
		case ExprType::GET:
			return pure(static_cast<GetExpr *>(e)->object);
		case ExprType::INDEX:
			return pure(static_cast<IndexExpr *>(e)->base) && pure(static_cast<IndexExpr *>(e)->index);
		case ExprType::LIST:
			for (auto x : static_cast<ListExpr *>(e)->elements)
				if (!pure(x))
					return false;
			return true;
		default:
			return false;
		}
	}
	void expr(Expr *e) {
		if (!e)
			return;
		switch (e->type) {
		case ExprType::VAR:
			use(static_cast<VarExpr *>(e)->name, e->line, e->col);
			break;
		case ExprType::BINARY: {
			auto b = static_cast<BinExpr *>(e);
			switch (b->op) {
			case TokenType::EQ:
			case TokenType::STRICT_EQ:
			case TokenType::NEQ:
			case TokenType::STRICT_NEQ:
			case TokenType::LT:
			case TokenType::GT:
			case TokenType::LTE:
			case TokenType::GTE:
				if (sameVar(b->left, b->right))
					warn("self-comparison", "'" + static_cast<VarExpr *>(b->left)->name + "' is compared with itself", e->line, e->col,
						"the result never depends on the value; compare it with something else");
				break;
			default:
				break;
			}
			expr(b->left);
			expr(b->right);
			break;
		}
		case ExprType::CALL: {
			auto c = static_cast<CallExpr *>(e);
			if (scopes.empty() && !c->callee) { // a top-level initialiser runs before the functions further down exist
				auto f = funcLine.find(c->name);
				if (f != funcLine.end() && f->second > e->line)
					warn("use-before-definition", "'" + c->name + "' is called before it is defined", e->line, e->col,
						"functions are not hoisted: move `define function " + c->name + "` (line " + std::to_string(f->second) + ") above this line", "", c->name);
			}
			if (c->callee)
				expr(c->callee);
			else
				use(c->name, e->line, e->col);
			for (auto a : c->args)
				expr(a);
			break;
		}
		case ExprType::INC_DEC:
			expr(static_cast<IncDecExpr *>(e)->expr);
			break;
		case ExprType::SPREAD:
			expr(static_cast<SpreadExpr *>(e)->expr);
			break;
		case ExprType::OWNERSHIP:
			expr(static_cast<OwnershipExpr *>(e)->expr);
			break;
		case ExprType::TERNARY: {
			auto t = static_cast<TernaryExpr *>(e);
			expr(t->condition);
			expr(t->trueBranch);
			expr(t->falseBranch);
			break;
		}
		case ExprType::FSTRING:
			for (auto p : static_cast<FStringExpr *>(e)->parts)
				expr(p);
			break;
		case ExprType::COMPREHENSION: {
			auto c = static_cast<CompExpr *>(e);
			expr(c->iterable);
			pushScope();
			for (size_t b = 0, cm; b != string::npos; b = cm == string::npos ? cm : cm + 1) { // "k,v": two loop variables
				cm = c->varName.find(',', b);
				declare(c->varName.substr(b, cm == string::npos ? cm : cm - b), e->line, e->col, false);
			}
			expr(c->filter);
			for (auto &cl : c->rest) {
				if (cl.var.empty())
					expr(cl.cond);
				else {
					expr(cl.iterable);
					for (size_t b = 0, cm; b != string::npos; b = cm == string::npos ? cm : cm + 1) {
						cm = cl.var.find(',', b);
						declare(cl.var.substr(b, cm == string::npos ? cm : cm - b), e->line, e->col, false);
					}
				}
			}
			expr(c->expression);
			expr(c->valueExpr);
			popScope();
			break;
		}
		case ExprType::LIST:
			for (auto x : static_cast<ListExpr *>(e)->elements)
				expr(x);
			break;
		case ExprType::SET:
			for (auto x : static_cast<SetExpr *>(e)->elements)
				expr(x);
			break;
		case ExprType::TUPLE:
			for (auto x : static_cast<TupleExpr *>(e)->elements)
				expr(x);
			break;
		case ExprType::VECTOR:
			for (auto x : static_cast<VectorExpr *>(e)->elements)
				expr(x);
			break;
		case ExprType::DICT:
			for (auto &kv : static_cast<DictExpr *>(e)->items) {
				expr(kv.first);
				expr(kv.second);
			}
			break;
		case ExprType::INDEX:
			expr(static_cast<IndexExpr *>(e)->base);
			expr(static_cast<IndexExpr *>(e)->index);
			break;
		case ExprType::METHOD_CALL: {
			auto m = static_cast<MethodCallExpr *>(e);
			expr(m->object);
			for (auto a : m->args)
				expr(a);
			break;
		}
		case ExprType::RANGE: {
			auto r = static_cast<RangeExpr *>(e);
			expr(r->start);
			expr(r->end);
			expr(r->step);
			break;
		}
		case ExprType::SLICE: {
			auto s = static_cast<SliceExpr *>(e);
			expr(s->start);
			expr(s->end);
			expr(s->step);
			break;
		}
		case ExprType::GET:
			expr(static_cast<GetExpr *>(e)->object);
			break;
		case ExprType::LAMBDA: {
			auto l = static_cast<LambdaExpr *>(e);
			function(l->params, l->body, e->line, e->col);
			break;
		}
		default:
			break;
		}
	}

	// ---- statements ----
	// does control never reach the statement after this one? (return/break/continue/throw, or an if/else whose every branch does)
	static std::unordered_set<string> &warningClasses() { // classes of the program that inherit Warning
		static std::unordered_set<string> w;
		return w;
	}
	static bool endsFlow(Stmt *s) {
		if (s->type == StmtType::THROW) { // an uncaught Warning is printed and the code after it still runs
			auto t = static_cast<ThrowStmt *>(s);
			if (t->errorType.empty() && t->message && t->message->type == ExprType::CALL)
				return !warningClasses().count(static_cast<CallExpr *>(t->message)->name);
			return !errorTypeMatches(t->errorType, "Warning");
		}
		if (s->type == StmtType::IF) {
			auto i = static_cast<IfStmt *>(s);
			if (i->elseBody.empty() || !endsBlock(i->body) || !endsBlock(i->elseBody))
				return false;
			for (auto &el : i->elifs)
				if (!endsBlock(el.second))
					return false;
			return true;
		}
		return s->type == StmtType::RETURN || s->type == StmtType::BREAK || s->type == StmtType::CONTINUE;
	}
	static bool endsBlock(const std::vector<Stmt *> &body) {
		for (auto s : body)
			if (s && endsFlow(s))
				return true;
		return false;
	}
	void block(const std::vector<Stmt *> &body, bool scoped = true) {
		if (scoped)
			pushScope();
		if (!scopes.empty()) // nested functions can call each other whatever the order
			for (auto s : body)
				if (s && s->type == StmtType::FUNC && !scopes.back().count(static_cast<FuncStmt *>(s)->name)) {
					Decl d{s->line, s->col, true, false};
					d.isFunc = true;
					scopes.back()[static_cast<FuncStmt *>(s)->name] = d;
				}
		for (size_t i = 0; i < body.size(); i++) {
			if (!body[i])
				continue;
			stmt(body[i]);
			if (endsFlow(body[i]) && i + 1 < body.size() && body[i + 1]) {
				const char *what = body[i]->type == StmtType::RETURN ? "return" : body[i]->type == StmtType::THROW ? "throw"
																							  : body[i]->type == StmtType::BREAK	 ? "break"
																							  : body[i]->type == StmtType::IF		 ? "if"
																																				 : "continue";
				int ul = body[i + 1]->line, uc = body[i + 1]->col;
				if (body[i + 1]->type == StmtType::EXPR)
					startOf(static_cast<ExprStmt *>(body[i + 1])->expr, ul, uc);
				warn("unreachable-code", "this code never runs", ul, uc,
					body[i]->type == StmtType::IF ? "every branch of the if/else on line " + std::to_string(body[i]->line) + " returns, throws, breaks or continues"
															: string("the '") + what + "' on line " + std::to_string(body[i]->line) + " always leaves the block first");
				for (size_t j = i + 1; j < body.size(); j++)
					if (body[j])
						stmt(body[j]); // still check it, but report unreachability once
				break;
			}
		}
		if (scoped)
			popScope();
	}
	void function(const std::vector<ParamSpec> &params, const std::vector<Stmt *> &body, int line, int col) {
		// functions and lambdas see globals, not the locals of the function around them (no closures)
		auto outer = std::move(scopes);
		scopes.clear();
		pushScope();
		for (auto &s : outer)
			for (auto &kv : s)
				if (kv.second.isFunc)
					scopes.back()[kv.first] = {kv.second.line, kv.second.col, true, false, false, true};
		for (auto &p : params) {
			expr(p.defaultValue);
			declare(p.name, line, col, false, true);
		}
		funcDepth++;
		block(body, false);
		funcDepth--;
		popScope();
		scopes = std::move(outer);
	}
	void condition(Expr *c, const char *keyword, bool otherBranches = true) {
		if (c && (c->type == ExprType::BOOL || c->type == ExprType::NUMBER)) {
			bool truthy = c->type == ExprType::BOOL ? static_cast<BoolExpr *>(c)->value : static_cast<NumberExpr *>(c)->val != 0;
			warn("constant-condition", string("this ") + keyword + " condition is always " + (truthy ? "true" : "false"), c->line, c->col,
				truthy ? (otherBranches ? "the other branches never run; remove the condition or the dead branches" : "the condition does nothing; remove it and keep the body")
						 : "the body never runs; remove it or fix the condition");
		}
		expr(c);
	}
	bool catches(const string &earlier, const string &later) { // does `catch earlier` take everything `catch later` takes?
		if (earlier == "Error")
			return true;
		for (string cur = later; !cur.empty();) {
			if (cur == earlier)
				return true;
			auto p = classParent.find(cur);
			if (p != classParent.end()) {
				for (auto &parent : p->second)
					if (catches(earlier, parent))
						return true;
				return false;
			}
			const ErrorTypeInfo *info = findErrorType(cur);
			cur = info ? info->parent : "";
		}
		return false;
	}
	static string libShortName(string lib) {
		size_t slash = lib.find_last_of("/\\");
		if (slash != string::npos)
			lib = lib.substr(slash + 1);
		if (lib.size() > 4 && lib.compare(lib.size() - 4, 4, ".ymm") == 0)
			lib = lib.substr(0, lib.size() - 4);
		return lib;
	}
	// ---- switch: a case body re-evaluates the switch value, so it must leave or change that value ----
	static Expr *rootOf(Expr *e) {
		while (e) {
			if (e->type == ExprType::GET) e = static_cast<GetExpr *>(e)->object;
			else if (e->type == ExprType::INDEX) e = static_cast<IndexExpr *>(e)->base;
			else if (e->type == ExprType::OWNERSHIP) e = static_cast<OwnershipExpr *>(e)->expr;
			else break;
		}
		return e;
	}
	static void collectNames(Expr *e, std::unordered_set<string> &names, bool &hasCall) {
		if (!e)
			return;
		switch (e->type) {
		case ExprType::VAR: names.insert(static_cast<VarExpr *>(e)->name); break;
		case ExprType::CALL: hasCall = true; break;
		case ExprType::METHOD_CALL: {
			auto m = static_cast<MethodCallExpr *>(e);
			collectNames(m->object, names, hasCall);
			for (auto a : m->args) collectNames(a, names, hasCall);
			break;
		}
		case ExprType::BINARY:
			collectNames(static_cast<BinExpr *>(e)->left, names, hasCall);
			collectNames(static_cast<BinExpr *>(e)->right, names, hasCall);
			break;
		case ExprType::GET: collectNames(static_cast<GetExpr *>(e)->object, names, hasCall); break;
		case ExprType::INDEX:
			collectNames(static_cast<IndexExpr *>(e)->base, names, hasCall);
			collectNames(static_cast<IndexExpr *>(e)->index, names, hasCall);
			break;
		default: break;
		}
	}
	// does the body leave the switch, or touch a variable the switch value is made of?
	static bool exitsOrChanges(const std::vector<Stmt *> &body, const std::unordered_set<string> &names, bool callsChange) {
		auto touches = [&](Expr *t) { Expr *r = rootOf(t); return r && r->type == ExprType::VAR && names.count(static_cast<VarExpr *>(r)->name); };
		for (auto s : body) {
			if (!s)
				continue;
			switch (s->type) {
			case StmtType::RETURN: case StmtType::BREAK: case StmtType::THROW: case StmtType::CONTINUE: return true; // continue goes on with the enclosing loop
			case StmtType::LET: if (names.count(static_cast<LetStmt *>(s)->name)) return true; break;
			case StmtType::ASSIGN: if (touches(static_cast<AssignStmt *>(s)->target)) return true; break;
			case StmtType::MULTI_ASSIGN: for (auto t : static_cast<MultiAssignStmt *>(s)->targets) if (touches(t)) return true; break;
			case StmtType::DELETE: if (touches(static_cast<DeleteStmt *>(s)->target)) return true; break;
			case StmtType::EXPR: {
				Expr *x = static_cast<ExprStmt *>(s)->expr;
				if (x && x->type == ExprType::INC_DEC && touches(static_cast<IncDecExpr *>(x)->expr)) return true;
				if (x && x->type == ExprType::METHOD_CALL && touches(static_cast<MethodCallExpr *>(x)->object)) return true; // list.pop(), s.append(..) change it in place
				if (x && x->type == ExprType::CALL) { // a call changes the value only through its arguments (or when the value is global)
					if (callsChange) return true;
					std::unordered_set<string> used;
					bool inner = false;
					for (auto a : static_cast<CallExpr *>(x)->args) collectNames(a, used, inner);
					for (auto &n : used) if (names.count(n)) return true;
				}
				break;
			}
			case StmtType::IF: {
				auto i = static_cast<IfStmt *>(s);
				if (exitsOrChanges(i->body, names, callsChange) || exitsOrChanges(i->elseBody, names, callsChange)) return true;
				for (auto &el : i->elifs) if (exitsOrChanges(el.second, names, callsChange)) return true;
				break;
			}
			case StmtType::WHILE: if (exitsOrChanges(static_cast<WhileStmt *>(s)->body, names, callsChange)) return true; break;
			case StmtType::DO_WHILE: if (exitsOrChanges(static_cast<DoWhileStmt *>(s)->body, names, callsChange)) return true; break;
			case StmtType::FOR: if (exitsOrChanges(static_cast<ForStmt *>(s)->body, names, callsChange)) return true; break;
			case StmtType::FOR_EACH: if (exitsOrChanges(static_cast<ForEachStmt *>(s)->body, names, callsChange)) return true; break;
			case StmtType::TRY: {
				auto t = static_cast<TryStmt *>(s);
				if (exitsOrChanges(t->tryBlock, names, callsChange) || exitsOrChanges(t->elseBlock, names, callsChange) || exitsOrChanges(t->finallyBlock, names, callsChange)) return true;
				for (auto &c : t->catches) if (exitsOrChanges(c.body, names, callsChange)) return true;
				break;
			}
			default: break;
			}
		}
		return false;
	}
	void switchExit(SwitchStmt *sw, const std::vector<Stmt *> &body, int line, int col, const char *what) {
		std::unordered_set<string> names;
		bool hasCall = false;
		collectNames(sw->target, names, hasCall);
		bool global = false; // a global may be changed by any function that is called
		for (auto &n : names)
			global = global || !lookedUp(n);
		if (hasCall || names.empty() || exitsOrChanges(body, names, global))
			return;
		warn("switch-without-exit", string("this ") + what + " body never leaves the switch or changes its value, so it repeats forever", line, col,
			"a switch matches again after each body: end it with `break` or `return`, or change the variable being switched on");
	}
	static string signature(const FuncStmt *f) {
		string sig;
		for (auto &p : f->params)
			sig += p.name + (p.isVariadic ? "*" : "") + (p.isKwargs ? "**" : "") + ":" + std::to_string((int)p.type) + (p.spec ? p.spec->str() : string()) + ",";
		return sig;
	}
	// declarations that make the file's meaning unclear: no main, two mains, one name defined twice
	void checkTopLevel(const std::vector<Stmt *> &program) {
		bool hasMain = false;
		string wrongCase;
		Stmt *anchor = nullptr; // where the warning points: the misspelt main, else the first declaration
		std::unordered_map<string, int> seen; // name + signature -> first line
		for (Stmt *s : program) {
			if (!s)
				continue;
			string key;
			if (s->type == StmtType::FUNC) {
				auto f = static_cast<FuncStmt *>(s);
				if (f->name == "main")
					hasMain = true;
				else if (f->name == "Main" || f->name == "MAIN") {
					wrongCase = f->name;
					anchor = s;
				}
				funcLine.emplace(f->name, s->line);
				key = "f " + f->name + "(" + signature(f) + ")";
			} else if (s->type == StmtType::CLASS)
				key = "c " + static_cast<ClassStmt *>(s)->name;
			if (key.empty())
				continue;
			auto it = seen.find(key);
			if (it == seen.end()) {
				seen[key] = s->line;
				continue;
			}
			string name = s->type == StmtType::FUNC ? static_cast<FuncStmt *>(s)->name : static_cast<ClassStmt *>(s)->name;
			bool isFunc = s->type == StmtType::FUNC;
			warn("duplicate-definition", "'" + name + "' is defined twice" + (isFunc ? " with the same parameters" : ""), s->line, s->col,
				isFunc ? "the earlier definition is on line " + std::to_string(it->second) + (name == "main" ? "; a program has one main()" : "; remove one, or give the two different parameters (an overload)")
						 : "the earlier definition on line " + std::to_string(it->second) + " is silently replaced; remove one or rename it",
				"", name);
			if (isFunc) // the program would stop with a NameError on startup anyway
				out.back().severity = Severity::Error;
		}
		for (Stmt *s : program)
			if (s && !anchor)
				anchor = s;
		if (!hasMain)
			warn("missing-main", "this program has no main() function", anchor ? anchor->line : 1, anchor ? anchor->col : 1,
				wrongCase.empty() ? "the program runs `define function main(): { ... }`; without it only the top-level declarations are executed"
										: "'" + wrongCase + "' is not 'main': the name is lower case", "", wrongCase.empty() ? "" : wrongCase);
	}
	void stmt(Stmt *s) {
		switch (s->type) {
		case StmtType::LET: {
			auto l = static_cast<LetStmt *>(s);
			expr(l->value);
			declare(l->name, s->line, s->col, true, false, true);
			if (l->value && l->value->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(l->value)->mode == CopyMode::REF && !scopes.empty()) {
				auto d = scopes.back().find(l->name);
				if (d != scopes.back().end())
					d->second.isRef = true;
			}
			break;
		}
		case StmtType::MULTI_LET: {
			auto ml = static_cast<MultiLetStmt *>(s);
			for (auto v : ml->values)
				expr(v);
			for (auto &n : ml->names)
				declare(n, s->line, s->col, true, false, true);
			break;
		}
		case StmtType::ASSIGN: {
			auto a = static_cast<AssignStmt *>(s);
			if (a->op == TokenType::ASSIGN && sameTarget(a->target, a->value) && (a->target->type == ExprType::VAR || a->target->type == ExprType::GET || a->target->type == ExprType::INDEX))
				warn("self-assignment", "'" + targetText(a->target) + "' is assigned to itself", s->line, s->col,
					"this does nothing; remove it or assign the value you meant", "", a->target->type == ExprType::VAR ? targetText(a->target) : "");
			expr(a->value);
			if (a->target && a->target->type == ExprType::VAR) {
				// a plain store is not a read: x = 1 alone still leaves x unused
				if (a->op != TokenType::ASSIGN && a->op != TokenType::COLON_EQ)
					use(static_cast<VarExpr *>(a->target)->name, a->target->line, a->target->col);
				else {
					auto *v = static_cast<VarExpr *>(a->target);
					bool known = false;
					for (auto it = scopes.rbegin(); it != scopes.rend() && !known; ++it) {
						auto f = it->find(v->name);
						if (f != it->end()) {
							known = true;
							f->second.used |= f->second.isRef;
						}
					}
					if (!known && !globals.count(v->name) && a->op == TokenType::ASSIGN)
						use(v->name, v->line, v->col); // assigning a name that does not exist is still a typo
				}
			} else
				expr(a->target);
			break;
		}
		case StmtType::MULTI_ASSIGN: {
			auto ma = static_cast<MultiAssignStmt *>(s);
			for (auto v : ma->values)
				expr(v);
			for (auto t : ma->targets)
				expr(t);
			break;
		}
		case StmtType::FUNC: {
			auto f = static_cast<FuncStmt *>(s);
			bool isMethod = methodNext;
			methodNext = false;
			if (!isMethod && funcDepth > 0 && funcLine.count(f->name)) {
				warn("nested-function-clash", "nested function '" + f->name + "' has the same name as a global function", s->line, s->col,
					"rename the nested function; the global one on line " + std::to_string(funcLine[f->name]) + " would get an extra overload", "", f->name);
				out.back().severity = Severity::Error;
			}
			declare(f->name, s->line, s->col, false, true);
			if (!scopes.empty())
				scopes.back()[f->name].isFunc = true;
			function(f->params, f->body, s->line, s->col);
			break;
		}
		case StmtType::CLASS: {
			auto c = static_cast<ClassStmt *>(s);
			declare(c->name, s->line, s->col, false, true);
			for (auto &p : c->parents)
				use(p, s->line, s->col);
			pushScope();
			for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody})
				for (auto *st : *body)
					if (st && st->type == StmtType::LET) // static fields are read as Class.name, never bare
						expr(static_cast<LetStmt *>(st)->value);
					else if (st) {
						methodNext = true; // a method may share a global function's name
						stmt(st);
						methodNext = false;
					}
			popScope();
			break;
		}
		case StmtType::IF: {
			auto i = static_cast<IfStmt *>(s);
			condition(i->condition, "if", !i->elifs.empty() || !i->elseBody.empty());
			block(i->body);
			for (auto &el : i->elifs) {
				condition(el.first, "elif", true);
				block(el.second);
			}
			block(i->elseBody);
			break;
		}
		case StmtType::WHILE: {
			auto w = static_cast<WhileStmt *>(s);
			Expr *c = w->condition;
			if (c && ((c->type == ExprType::BOOL && !static_cast<BoolExpr *>(c)->value) || (c->type == ExprType::NUMBER && static_cast<NumberExpr *>(c)->val == 0)))
				condition(c, "while");
			else
				expr(c);
			block(w->body);
			break;
		}
		case StmtType::DO_WHILE: {
			auto w = static_cast<DoWhileStmt *>(s);
			block(w->body);
			expr(w->condition);
			break;
		}
		case StmtType::FOR: {
			auto f = static_cast<ForStmt *>(s);
			pushScope();
			for (auto st : f->inits)
				if (st && st->type == StmtType::EXPR) // `for i if ...` reuses an existing variable: not a useless statement
					expr(static_cast<ExprStmt *>(st)->expr);
				else if (st) {
					stmt(st);
					if (st->type == StmtType::LET)
						scopes.back()[static_cast<LetStmt *>(st)->name].report = false;
				}
			expr(f->condition);
			for (auto st : f->steps)
				if (st)
					stmt(st);
			block(f->body);
			popScope();
			break;
		}
		case StmtType::FOR_EACH: {
			auto f = static_cast<ForEachStmt *>(s);
			for (auto c : f->collections)
				expr(c);
			pushScope();
			for (auto &v : f->loopVars)
				declare(v, s->line, s->col, false);
			block(f->body);
			popScope();
			break;
		}
		case StmtType::SWITCH: {
			auto sw = static_cast<SwitchStmt *>(s);
			expr(sw->target);
			{ // two arms with the same literal: the second can never run
				std::vector<std::pair<int, string>> seenVals;
				for (auto &c : sw->cases) {
					string key;
					if (c.value && c.value->type == ExprType::NUMBER)
						key = "n" + std::to_string(static_cast<NumberExpr *>(c.value)->val);
					else if (c.value && c.value->type == ExprType::STRING)
						key = "s" + static_cast<StringExpr *>(c.value)->val;
					else if (c.value && c.value->type == ExprType::BOOL)
						key = static_cast<BoolExpr *>(c.value)->value ? "bt" : "bf";
					if (key.empty())
						continue;
					bool dup = false;
					for (auto &sv : seenVals)
						if (sv.second == key) {
							warn("duplicate-case", "this case value already appears on line " + std::to_string(sv.first), c.value->line, c.value->col,
								"the first matching case wins, so this body never runs; remove it or change the value");
							dup = true;
							break;
						}
					if (!dup)
						seenVals.push_back({c.value->line, key});
				}
			}
			std::unordered_set<string> tn;
			bool targetCall = false;
			collectNames(sw->target, tn, targetCall);
			if (targetCall && !sw->cases.empty()) { // a call is evaluated again each time: only leaving the switch stops it
				bool leaves = exitsOrChanges(sw->defaultBody, {}, false);
				for (auto &c : sw->cases)
					leaves = leaves || exitsOrChanges(c.body, {}, false);
				if (!leaves)
					warn("switch-without-exit", "no case or default body leaves this switch, so it repeats while a case matches", s->line, s->col,
						"a switch matches again after each body: end a body with `break` or `return`");
			}
			for (auto &c : sw->cases) {
				expr(c.value);
				block(c.body);
				switchExit(sw, c.body, c.value ? c.value->line : s->line, c.value ? c.value->col : s->col, "case");
			}
			block(sw->defaultBody);
			if (!sw->defaultBody.empty())
				switchExit(sw, sw->defaultBody, sw->defaultBody[0]->line, sw->defaultBody[0]->col, "default");
			break;
		}
		case StmtType::TRY: {
			auto t = static_cast<TryStmt *>(s);
			block(t->tryBlock);
			std::vector<string> seen;
			for (auto &c : t->catches) {
				for (auto &type : c.types) {
					if (!findErrorType(type) && !classParent.count(type) && !dynamicNames && !fileImport && !importedNames.count(type) && !globals.count(type) && !lookedUp(type)) {
						std::vector<string> names;
						for (auto &info : builtinErrorTypes())
							names.push_back(info.name);
						for (auto &kv : classParent)
							names.push_back(kv.first);
						string guess = foreignErrorName(type);
						if (guess.empty())
							guess = closestMatch(type, names);
						warn("unknown-error-type", "'" + type + "' is not an error type, so this catch never matches it", c.line, c.col,
							guess.empty() ? "catch one of the built-in errors (RuntimeError, ValueError, ...) or a class that inherits Error"
											  : "did you mean '" + guess + "'?", "", type);
					}
					for (auto &prev : seen)
						if (catches(prev, type)) {
							warn("unreachable-catch", "'catch " + type + "' can never run", c.line, c.col,
								"an earlier 'catch " + prev + "' already takes every " + type + "; move this catch above it", "", type);
							break;
						}
				}
				if (c.body.empty())
					warn("empty-catch", "errors caught here are silently ignored", c.line, c.col,
						"handle the error, or at least print it: catch " + c.types[0] + " as e do: { print(e) }");
				pushScope();
				if (!c.binding.empty())
					declare(c.binding, c.line, c.col, true);
				block(c.body, false);
				popScope();
				seen.insert(seen.end(), c.types.begin(), c.types.end());
			}
			block(t->elseBlock);
			block(t->finallyBlock);
			break;
		}
		case StmtType::RETURN:
			expr(static_cast<ReturnStmt *>(s)->value);
			break;
		case StmtType::EXPR: {
			Expr *x = static_cast<ExprStmt *>(s)->expr;
			if (x && pure(x)) {
				int ul = x->line, uc = x->col;
				startOf(x, ul, uc);
				string help = "an expression statement is evaluated and thrown away; use its value, or remove it";
				if (x->type == ExprType::VAR) {
					const string &n = static_cast<VarExpr *>(x)->name;
					string kw = n == "retrun" || n == "reutrn" ? "return" : "";
					help = kw.empty() ? "naming a variable alone does nothing; did you mean to call it, or to assign it?" : "'" + n + "' is not a keyword; did you mean 'return'?";
				} else if (x->type == ExprType::BINARY)
					help = "the result of this operation is never used; did you mean to assign it, or to compare in an if?";
				warn("useless-expression", "this expression has no effect", ul, uc, help);
			}
			expr(x);
			break;
		}
		case StmtType::IMPORT: {
			auto im = static_cast<ImportStmt *>(s);
			if (scopes.empty())
				break; // top-level imports were collected up front
			for (auto &sym : im->symbols) {
				if (sym == "*")
					dynamicNames = true;
				importedNames.insert(sym);
				declare(sym, s->line, s->col, false);
			}
			if (im->symbols.empty() && im->libName.size() > 4 && im->libName.compare(im->libName.size() - 4, 4, ".ymm") == 0)
				fileImport = true; // `import "f.ymm"`: its error classes can be caught by name
			string lib = libShortName(im->libName);
			declare(lib, s->line, s->col, false);
			if (lib == "Vector")
				declare("vector", s->line, s->col, false);
			break;
		}
		case StmtType::ASSERT: {
			auto a = static_cast<AssertStmt *>(s);
			expr(a->condition);
			expr(a->message);
			break;
		}
		case StmtType::THROW: {
			auto t = static_cast<ThrowStmt *>(s);
			expr(t->message);
			break;
		}
		case StmtType::SKIP:
			expr(static_cast<SkipStmt *>(s)->count);
			break;
		case StmtType::DELETE:
			expr(static_cast<DeleteStmt *>(s)->target);
			break;
		default:
			break;
		}
	}
};
} // namespace

std::vector<Diagnostic> lintProgram(const std::vector<Stmt *> &program, const std::vector<string> &knownNames) {
	Linter l;
	l.builtins.insert(knownNames.begin(), knownNames.end());
	// top-level names exist before any code runs (functions may call ones defined further down)
	for (Stmt *s : program) {
		if (!s)
			continue;
		if (s->type == StmtType::FUNC)
			l.globals.insert(static_cast<FuncStmt *>(s)->name);
		else if (s->type == StmtType::LET)
			l.globals.insert(static_cast<LetStmt *>(s)->name);
		else if (s->type == StmtType::MULTI_LET)
			for (auto &n : static_cast<MultiLetStmt *>(s)->names)
				l.globals.insert(n);
		else if (s->type == StmtType::CLASS) {
			auto c = static_cast<ClassStmt *>(s);
			l.globals.insert(c->name);
			if (!c->parents.empty())
				l.classParent[c->name] = c->parents;
		} else if (s->type == StmtType::IMPORT) {
			auto im = static_cast<ImportStmt *>(s);
			for (auto &sym : im->symbols) {
				if (sym == "*")
					l.dynamicNames = true;
				l.importedNames.insert(sym);
				l.globals.insert(sym);
			}
			if (im->symbols.empty() && im->libName.size() > 4 && im->libName.compare(im->libName.size() - 4, 4, ".ymm") == 0)
				l.fileImport = true;
			string lib = Linter::libShortName(im->libName);
			if (lib == "Vector")
				l.globals.insert("vector"); // `import Vector` also brings the vector() constructor
			l.globals.insert(lib);
			l.globals.insert(im->libName);
		}
	}
	l.checkTopLevel(program);
	Linter::warningClasses().clear();
	for (auto &kv : l.classParent)
		if (l.catches("Warning", kv.first))
			Linter::warningClasses().insert(kv.first);
	l.block(program, false);
	return l.out;
}
