#include "ylang/linter.hpp"
#include "ylang/vm.hpp"
#include <unordered_map>
#include <unordered_set>

namespace {
struct Linter {
	std::vector<Diagnostic> out;
	std::unordered_set<string> globals, builtins;
	std::unordered_map<string, string> classParent; // first parent of each class in the program
	bool dynamicNames = false;							// `import *`: names can appear from anywhere
	std::unordered_set<string> importedNames;		// `import X from "file.ymm"`: could be an error class the linter cannot see

	struct Decl {
		int line, col;
		bool used = false;
		bool report = true; // false for globals, parameters and loop variables
		bool isRef = false; // `let q = @x`: storing into q writes x, so a store counts as a use
		bool isFunc = false; // nested functions stay callable from other nested functions (and themselves)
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

	void declare(const string &name, int line, int col, bool report) {
		if (name.find('.') != string::npos)
			return; // self.x / obj.x are fields
		if (!scopes.empty() && builtins.count(name) && report)
			warn("shadowed-builtin", "'" + name + "' hides the built-in of the same name", line, col,
				"rename it; while it exists, calls to the built-in '" + name + "' reach this variable instead", "", name);
		if (scopes.empty())
			globals.insert(name);
		else
			scopes.back()[name] = {line, col, false, report && name[0] != '_'};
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
			use(c->name, e->line, e->col);
			for (auto a : c->args)
				expr(a);
			break;
		}
		case ExprType::INC_DEC:
			expr(static_cast<IncDecExpr *>(e)->expr);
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
			declare(c->varName, e->line, e->col, false);
			expr(c->expression);
			expr(c->valueExpr);
			expr(c->filter);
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
			function(l->params, l->body);
			break;
		}
		default:
			break;
		}
	}

	// ---- statements ----
	static bool endsFlow(Stmt *s) {
		if (s->type == StmtType::THROW) // a thrown Warning is printed and the code after it still runs
			return !errorTypeMatches(static_cast<ThrowStmt *>(s)->errorType, "Warning");
		return s->type == StmtType::RETURN || s->type == StmtType::BREAK || s->type == StmtType::CONTINUE;
	}
	void block(const std::vector<Stmt *> &body, bool scoped = true) {
		if (scoped)
			pushScope();
		for (size_t i = 0; i < body.size(); i++) {
			if (!body[i])
				continue;
			stmt(body[i]);
			if (endsFlow(body[i]) && i + 1 < body.size() && body[i + 1]) {
				const char *what = body[i]->type == StmtType::RETURN ? "return" : body[i]->type == StmtType::THROW ? "throw"
																							  : body[i]->type == StmtType::BREAK	 ? "break"
																																				 : "continue";
				warn("unreachable-code", "this code never runs", body[i + 1]->line, body[i + 1]->col,
					string("the '") + what + "' on line " + std::to_string(body[i]->line) + " always leaves the block first");
				for (size_t j = i + 1; j < body.size(); j++)
					if (body[j])
						stmt(body[j]); // still check it, but report unreachability once
				break;
			}
		}
		if (scoped)
			popScope();
	}
	void function(const std::vector<ParamSpec> &params, const std::vector<Stmt *> &body) {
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
			declare(p.name, 0, 0, false);
		}
		block(body, false);
		popScope();
		scopes = std::move(outer);
	}
	void condition(Expr *c, const char *keyword) {
		if (c && (c->type == ExprType::BOOL || c->type == ExprType::NUMBER)) {
			bool truthy = c->type == ExprType::BOOL ? static_cast<BoolExpr *>(c)->value : static_cast<NumberExpr *>(c)->val != 0;
			warn("constant-condition", string("this ") + keyword + " condition is always " + (truthy ? "true" : "false"), c->line, c->col,
				truthy ? "the other branches never run; remove the condition or the dead branches" : "the body never runs; remove it or fix the condition");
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
				cur = p->second;
				continue;
			}
			const ErrorTypeInfo *info = findErrorType(cur);
			cur = info ? info->parent : "";
		}
		return false;
	}
	void stmt(Stmt *s) {
		switch (s->type) {
		case StmtType::LET: {
			auto l = static_cast<LetStmt *>(s);
			expr(l->value);
			declare(l->name, s->line, s->col, true);
			if (l->value && l->value->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(l->value)->mode == CopyMode::REF && !scopes.empty()) {
				auto d = scopes.back().find(l->name);
				if (d != scopes.back().end())
					d->second.isRef = true;
			}
			break;
		}
		case StmtType::IMPORT: { // inside a function: the names exist from here on
			auto im = static_cast<ImportStmt *>(s);
			for (auto &sym : im->symbols) {
				if (sym == "*")
					dynamicNames = true;
				importedNames.insert(sym);
				declare(sym, s->line, s->col, false);
			}
			if (im->symbols.empty() && im->libName == "Vector")
				declare("vector", s->line, s->col, false); // `import Vector` brings in vector()
			if (im->symbols.empty()) {
				string lib = im->libName;
				size_t slash = lib.find_last_of("/\\");
				if (slash != string::npos)
					lib = lib.substr(slash + 1);
				if (lib.size() > 4 && lib.compare(lib.size() - 4, 4, ".ymm") == 0)
					lib = lib.substr(0, lib.size() - 4);
				declare(lib, s->line, s->col, false);
			}
			break;
		}
		case StmtType::MULTI_LET: {
			auto ml = static_cast<MultiLetStmt *>(s);
			for (auto v : ml->values)
				expr(v);
			for (auto &n : ml->names)
				declare(n, s->line, s->col, true);
			break;
		}
		case StmtType::ASSIGN: {
			auto a = static_cast<AssignStmt *>(s);
			if (a->op == TokenType::ASSIGN && sameVar(a->target, a->value))
				warn("self-assignment", "'" + static_cast<VarExpr *>(a->target)->name + "' is assigned to itself", s->line, s->col,
					"this does nothing; remove it or assign the value you meant", "", static_cast<VarExpr *>(a->target)->name);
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
			declare(f->name, s->line, s->col, false);
			if (!scopes.empty())
				scopes.back()[f->name].isFunc = true;
			function(f->params, f->body);
			break;
		}
		case StmtType::CLASS: {
			auto c = static_cast<ClassStmt *>(s);
			declare(c->name, s->line, s->col, false);
			for (auto &p : c->parents)
				use(p, s->line, s->col);
			pushScope();
			for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody})
				for (auto *st : *body)
					if (st && st->type == StmtType::LET) // static fields are read as Class.name, never bare
						expr(static_cast<LetStmt *>(st)->value);
					else if (st)
						stmt(st);
			popScope();
			break;
		}
		case StmtType::IF: {
			auto i = static_cast<IfStmt *>(s);
			condition(i->condition, "if");
			block(i->body);
			for (auto &el : i->elifs) {
				condition(el.first, "elif");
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
				if (st) {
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
			for (auto &c : sw->cases) {
				expr(c.value);
				block(c.body);
			}
			block(sw->defaultBody);
			break;
		}
		case StmtType::TRY: {
			auto t = static_cast<TryStmt *>(s);
			block(t->tryBlock);
			std::vector<string> seen;
			for (auto &c : t->catches) {
				for (auto &type : c.types) {
					if (!findErrorType(type) && !classParent.count(type) && !dynamicNames && !importedNames.count(type)) {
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
		case StmtType::EXPR:
			expr(static_cast<ExprStmt *>(s)->expr);
			break;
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
				l.classParent[c->name] = c->parents[0];
		} else if (s->type == StmtType::IMPORT) {
			auto im = static_cast<ImportStmt *>(s);
			for (auto &sym : im->symbols) {
				if (sym == "*")
					l.dynamicNames = true;
				l.importedNames.insert(sym);
				l.globals.insert(sym);
			}
			if (im->symbols.empty() && im->libName == "Vector")
				l.globals.insert("vector");
			string lib = im->libName;
			size_t slash = lib.find_last_of("/\\");
			if (slash != string::npos)
				lib = lib.substr(slash + 1);
			if (lib.size() > 4 && lib.compare(lib.size() - 4, 4, ".ymm") == 0)
				lib = lib.substr(0, lib.size() - 4);
			l.globals.insert(lib);
			l.globals.insert(im->libName);
		}
	}
	l.block(program, false);
	return l.out;
}
