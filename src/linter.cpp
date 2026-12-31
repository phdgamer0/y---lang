#include "ylang/linter.hpp"
#include "ylang/vm.hpp"
#include "ylang/type_test.hpp"
#include "ylang/strict_check.hpp"
#include <algorithm>
#include <deque>
#include <set>
#include "strict_walk.hpp"
#include "ylang/ffi.hpp"
#include "ylang/str_twins.hpp"
#include <functional>
#include <unordered_map>
#include <unordered_set>
std::string removedFileName(const std::string &name); // stdlib/filestream.cpp

namespace {
struct Linter {
	std::vector<Diagnostic> out;
	std::unordered_set<string> globals, builtins;
	std::unordered_map<string, std::vector<string>> classParent; // parents of each class in the program
	std::unordered_set<string> classCtor; // classes that define their own __construct__
	int funcDepth = 0;		// inside a function body: a `define function` here is a nested function
	bool methodNext = false; // the next statement is a class member
	std::unordered_map<string, int> funcLine;				// top-level functions: where each is defined
	std::unordered_set<string> letGlobals;				// top-level `let` names seen so far (for redeclarations)
	bool fileImport = false; // `import "f.ymm"`: its error classes are unknown to the linter
	bool dynamicNames = false;							// `import *`: names can appear from anywhere
	std::unordered_set<string> importedNames;		// `import X from "file.ymm"`: could be an error class the linter cannot see
	bool typed = false; // the strict type checker ran over the file without finding a type problem: Expr::sty is trustworthy (removed-file-name)
	std::unordered_set<string> topClasses;				// classes of the program (Class.sort() is not a collection method)
	std::unordered_set<string> constGlobals;			// top-level `let const` names
	std::unordered_map<string, std::vector<const FuncStmt *>> topFuncs; // top-level functions, every overload
	struct ImportUse {
		int line, col;
		bool used = false;
	};
	std::unordered_map<string, ImportUse> importUse; // names brought by top-level imports of built-in modules
	bool reportParams = false;						// the function being entered is a top-level one: report unused parameters

	struct Decl {
		int line, col;
		bool used = false;
		bool report = true; // false for globals, parameters and loop variables
		bool stored = false; // assigned after its declaration: renaming only the declaration would break those stores
		bool isRef = false; // `let q = @x`: storing into q writes x, so a store counts as a use
		bool isFunc = false; // nested functions stay callable from other nested functions (and themselves)
		bool isLet = false;	// declared by a `let` statement (a second one in the same scope is a redeclaration)
		bool isParam = false, isConst = false, isLoopVar = false;
		bool isArg = false; // a parameter of the function being checked (isParam is only set when unused parameters are reported)
		int seq = 0; // declaration order, for deterministic reports
	};
	int declSeq = 0;
	std::vector<std::unordered_map<string, Decl>> scopes;

	Diagnostic &warn(const char *kind, const string &title, int line, int col, const string &help = "", const string &label = "", const string &focus = "") {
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
		return out.back();
	}
	static void addFix(Diagnostic &d, int line, int col, const string &oldText, const string &newText, const string &what) {
		d.fixes.push_back({line, col, oldText, newText, what});
	}

	// shadow: also check names that are never reported as unused (functions, parameters, globals)
	void declare(const string &name, int line, int col, bool report, bool shadow = false, bool isLet = false, bool isFunc = false) {
		if (name.find('.') != string::npos)
			return; // self.x / obj.x are fields
		if (builtins.count(name) && (report || shadow) && line > 0)
			warn("shadowed-builtin", "'" + name + "' hides the built-in of the same name", line, col,
				isFunc ? "rename it; while it exists, calls to '" + name + "' that fit its parameters reach this function, only the others reach the built-in"
						 : "rename it; while it exists, calls to the built-in '" + name + "' reach this variable instead", "", name);
		if (isLet && line > 0) {
			bool again = scopes.empty() ? !letGlobals.insert(name).second : scopes.back().count(name) && (scopes.back()[name].isLet || scopes.back()[name].isArg);
			if (again && !scopes.empty() && scopes.back()[name].isArg)
				warn("redeclared-variable", "'" + name + "' is declared again in the same scope", line, col,
					"'" + name + "' is already a parameter; assign with `" + name + " = ...` instead, or use another name", "", name);
			else if (again)
				warn("redeclared-variable", "'" + name + "' is declared again in the same scope", line, col,
					"the second `let` replaces the first; assign with `" + name + " = ...` instead, or use another name", "", name);
		}
		if (isLet && line > 0 && scopes.size() > 1 && name[0] != '_')
			for (size_t i = 0; i + 1 < scopes.size(); i++) {
				auto f = scopes[i].find(name);
				if (f != scopes[i].end() && (f->second.isLet || f->second.isParam) && f->second.line != line) {
					warn("shadowed-variable", "'" + name + "' hides the " + (f->second.isParam ? "parameter" : "variable") + " of the same name", line, col,
						"the outer '" + name + "' (line " + std::to_string(f->second.line) + ") is untouched and comes back when this block ends; assign with `" + name + " = ...` to change it, or pick another name", "", name);
					break;
				}
			}
		if (scopes.empty())
			globals.insert(name);
		else {
			scopes.back()[name] = {line, col, false, report && name[0] != '_'};
			scopes.back()[name].isLet = isLet;
			scopes.back()[name].seq = ++declSeq;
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
		std::vector<std::pair<const string, Decl> *> ordered; // declaration order, not hash order
		for (auto &kv : scopes.back())
			ordered.push_back(&kv);
		std::stable_sort(ordered.begin(), ordered.end(), [](auto *x, auto *y) { return x->second.seq < y->second.seq; });
		for (auto *pkv : ordered) {
			auto &kv = *pkv;
			if (kv.second.report && !kv.second.used) {
				Diagnostic &d = warn("unused-variable", "'" + kv.first + "' is never read", kv.second.line, kv.second.col,
					"remove it, or start its name with '_' if it is unused on purpose", "", kv.first);
				// no rename when it is assigned later (`let r = 1  r = 2`): `ymm fix` renames the declaration only, and the store would then name an undefined variable
				if (!kv.second.stored && !scopes.back().count("_" + kv.first)) // renaming onto an existing name would redeclare it
					addFix(d, kv.second.line, kv.second.col, kv.first, "_" + kv.first, "mark it as unused on purpose: `_" + kv.first + "`");
			}
			else if (kv.second.isParam && !kv.second.used && kv.first[0] != '_' && kv.second.line > 0)
				warn("unused-parameter", "parameter '" + kv.first + "' is never read", kv.second.line, kv.second.col,
					"remove it (and the argument at every call), or start its name with '_' if the signature must stay", "", kv.first);
		}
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
		auto imp = importUse.find(name);
		if (imp == importUse.end() && name == "vector")
			imp = importUse.find("Vector");
		if (imp != importUse.end())
			imp->second.used = true;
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
		Diagnostic &d = warn("undefined-name", "'" + name + "' is not defined", line, col,
			guess.empty() ? "define it with `let " + name + " = ...` before this line" : "did you mean '" + guess + "'?",
			"not found in this scope");
		if (!guess.empty())
			addFix(d, line, col, name, guess, "rename it to `" + guess + "`");
	}

	// ---- expressions ----
	bool sameVar(Expr *a, Expr *b) {
		return a && b && a->type == ExprType::VAR && b->type == ExprType::VAR &&
				 static_cast<VarExpr *>(a)->name == static_cast<VarExpr *>(b)->name;
	}
	// two literals of one value and kind (1 and 1.0 differ); whole numbers a double cannot tell apart are compared by their digits
	static bool sameNumber(const NumberExpr *a, const NumberExpr *b) {
		return a->isFloat == b->isFloat && a->val == b->val && (a->isFloat || std::fabs(a->val) < 9007199254740992.0 || a->raw == b->raw);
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
			return sameNumber(static_cast<NumberExpr *>(a), static_cast<NumberExpr *>(b));
		case ExprType::STRING:
			return static_cast<StringExpr *>(a)->val == static_cast<StringExpr *>(b)->val;
		case ExprType::BOOL:
			return static_cast<BoolExpr *>(a)->value == static_cast<BoolExpr *>(b)->value;
		case ExprType::BINARY: {
			auto x = static_cast<BinExpr *>(a), y = static_cast<BinExpr *>(b);
			return x->op == y->op && sameTarget(x->left, y->left) && sameTarget(x->right, y->right);
		}
		default:
			return false;
		}
	}
	static bool isComparison(TokenType t) {
		return t == TokenType::LT || t == TokenType::GT || t == TokenType::LTE || t == TokenType::GTE;
	}
	static bool isEquality(TokenType t) {
		return t == TokenType::EQ || t == TokenType::NEQ || t == TokenType::STRICT_EQ || t == TokenType::STRICT_NEQ;
	}
	// a literal with a value worth comparing against: 5, "a", None (true/false have their own lint)
	static bool valueLiteral(Expr *e) {
		return e && (e->type == ExprType::NUMBER || e->type == ExprType::STRING || (e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == "None"));
	}
	static bool isCondition(Expr *e) {
		if (!e)
			return false;
		if (e->type == ExprType::BOOL)
			return true;
		if (e->type != ExprType::BINARY)
			return false;
		TokenType t = static_cast<BinExpr *>(e)->op;
		return isComparison(t) || isEquality(t) || t == TokenType::AND || t == TokenType::OR || t == TokenType::IS_IN || t == TokenType::IS_NOT_IN || t == TokenType::IS || t == TokenType::IS_NOT;
	}
	// every statement of a body and of the blocks nested in it (not of nested functions or classes)
	static void eachStmt(const std::vector<Stmt *> &body, const std::function<void(Stmt *)> &fn) {
		for (auto s : body) {
			if (!s)
				continue;
			fn(s);
			switch (s->type) {
			case StmtType::IF: {
				auto i = static_cast<IfStmt *>(s);
				eachStmt(i->body, fn);
				for (auto &el : i->elifs)
					eachStmt(el.second, fn);
				eachStmt(i->elseBody, fn);
				break;
			}
			case StmtType::WHILE: eachStmt(static_cast<WhileStmt *>(s)->body, fn); break;
			case StmtType::DO_WHILE: eachStmt(static_cast<DoWhileStmt *>(s)->body, fn); break;
			case StmtType::FOR: eachStmt(static_cast<ForStmt *>(s)->body, fn); break;
			case StmtType::FOR_EACH: eachStmt(static_cast<ForEachStmt *>(s)->body, fn); break;
			case StmtType::SWITCH: {
				auto sw = static_cast<SwitchStmt *>(s);
				for (auto &c : sw->cases)
					eachStmt(c.body, fn);
				eachStmt(sw->defaultBody, fn);
				break;
			}
			case StmtType::TRY: {
				auto t = static_cast<TryStmt *>(s);
				eachStmt(t->tryBlock, fn);
				for (auto &c : t->catches)
					eachStmt(c.body, fn);
				eachStmt(t->elseBlock, fn);
				eachStmt(t->finallyBlock, fn);
				break;
			}
			default: break;
			}
		}
	}
	// can a `while true` body end the loop? a `break` of an inner loop only ends that loop
	static bool loopLeaves(const std::vector<Stmt *> &body) {
		std::unordered_set<Stmt *> innerBreaks;
		eachStmt(body, [&](Stmt *x) {
			const std::vector<Stmt *> *b = x->type == StmtType::WHILE ? &static_cast<WhileStmt *>(x)->body : x->type == StmtType::DO_WHILE ? &static_cast<DoWhileStmt *>(x)->body : x->type == StmtType::FOR ? &static_cast<ForStmt *>(x)->body : x->type == StmtType::FOR_EACH ? &static_cast<ForEachStmt *>(x)->body : nullptr;
			if (b)
				eachStmt(*b, [&](Stmt *y) { innerBreaks.insert(y); });
		});
		bool leaves = false;
		eachStmt(body, [&](Stmt *x) {
			if ((x->type == StmtType::BREAK && !innerBreaks.count(x)) || x->type == StmtType::RETURN || x->type == StmtType::THROW)
				leaves = true;
			if (x->type == StmtType::EXPR) { // System.Exit(), exit()
				Expr *ex = static_cast<ExprStmt *>(x)->expr;
				string callee = !ex ? "" : ex->type == ExprType::CALL ? static_cast<CallExpr *>(ex)->name : ex->type == ExprType::METHOD_CALL ? static_cast<MethodCallExpr *>(ex)->method : "";
				leaves = leaves || callee == "Exit" || callee == "exit" || callee == "Quit";
			}
		});
		return leaves;
	}
	template <class Elements, class Key>
	void duplicateKeys(const Elements &items, Key key, const char *what) {
		for (size_t i = 0; i < items.size(); i++) {
			Expr *k = key(items[i]);
			if (!k || (k->type != ExprType::NUMBER && k->type != ExprType::STRING))
				continue;
			for (size_t j = 0; j < i; j++)
				if (sameTarget(key(items[j]), k) && !(k->type == ExprType::NUMBER && static_cast<NumberExpr *>(key(items[j]))->isFloat != static_cast<NumberExpr *>(k)->isFloat)) { // 1 and 1.0 are different keys
					warn("duplicate-key", string(what) + " " + targetText(k) + " appears twice in this literal", k->line, k->col,
						string(what) == "key" ? "the later value replaces the earlier one; remove one of the two entries" : "a set keeps one copy; remove the repeat");
					break;
				}
		}
	}
	void callCheck(CallExpr *c, int line, int col) {
		auto f = topFuncs.find(c->name);
		if (c->callee || f == topFuncs.end() || lookedUp(c->name) || builtins.count(c->name)) // (a function named like a built-in is an overload of it)
			return;
		size_t positional = 0, keywords = 0;
		for (auto a : c->args) {
			if (a && a->type == ExprType::SPREAD)
				return; // `f(*xs)`: the count is only known when the program runs
			if (a && a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON) {
				for (auto b : c->args)
					if (b && b != a && b->type == ExprType::BINARY && static_cast<BinExpr *>(b)->op == TokenType::COLON &&
						 sameTarget(static_cast<BinExpr *>(b)->left, static_cast<BinExpr *>(a)->left))
						return; // `f(x = 1, x = 2)`: the run-time error "given twice" says it better than a count
				keywords++;
			} else
				positional++;
		}
		string takes;
		for (const FuncStmt *fn : f->second) {
			size_t required = 0, most = 0;
			bool variadic = false, kwargs = false;
			for (auto &p : fn->params) {
				if (p.isVariadic) variadic = true;
				else if (p.isKwargs) kwargs = true;
				else {
					most++;
					if (!p.defaultValue) required++;
				}
			}
			bool tooMany = !variadic && positional > most;
			bool tooFew = keywords == 0 && positional < required;
			if (!tooMany && !tooFew && (kwargs || positional + keywords <= most || variadic))
				return;
			string one = required == most && !variadic ? std::to_string(most) : std::to_string(required) + (variadic ? " or more" : " to " + std::to_string(most));
			if ((" or " + takes + " or ").find(" or " + one + " or ") == string::npos) // overloads with the same count are listed once
				takes += (takes.empty() ? "" : " or ") + one;
		}
		warn("argument-count", "'" + c->name + "' is called with " + std::to_string(positional + keywords) + " argument" + (positional + keywords == 1 ? "" : "s") + ", but it takes " + takes, line, col,
			"the definition is on line " + std::to_string(f->second[0]->line) + "; this call raises an argument error when it runs", "", c->name);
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
	void binaryLints(BinExpr *b) {
		int line = b->line, col = b->col;
		bool loose = b->op == TokenType::EQ || b->op == TokenType::NEQ;
		string opText = b->op == TokenType::EQ ? "==" : "!=";
		if (loose && ((b->left && b->left->type == ExprType::BOOL) || (b->right && b->right->type == ExprType::BOOL)))
			warn("redundant-bool-comparison", "comparing with a boolean literal adds nothing", line, col,
				"`" + opText + "` already compares truthiness: write the condition alone (or `not ...` for the opposite); use `" + opText + "=` to compare the boolean value itself");
		else if (loose && (valueLiteral(b->left) || valueLiteral(b->right))) {
			Expr *lit = valueLiteral(b->right) ? b->right : b->left;
			addFix(warn("truthiness-comparison", "`" + opText + "` compares truthiness, not values", line, col,
						 "`x " + opText + " " + targetText(lit) + "` only asks whether both sides are truthy or both falsy (`2 " + opText + " 5` is " + (b->op == TokenType::EQ ? "true" : "false") + "); `" + opText + "=` compares the values",
						 "", ""),
				line, col, opText, opText + "=", "compare the values with `" + opText + "=`");
		}
		if (b->op == TokenType::STRICT_EQ || b->op == TokenType::STRICT_NEQ)
			for (Expr *side : {b->left, b->right})
				if (side && side->type == ExprType::NUMBER && static_cast<NumberExpr *>(side)->isFloat && static_cast<NumberExpr *>(side)->val != (double)(long long)static_cast<NumberExpr *>(side)->val) {
					warn("float-comparison", "exact comparison with the float " + targetText(side), line, col,
						"floats carry rounding error (`0.1 + 0.2 === 0.3` is false); compare with a tolerance: `abs(a - b) < 1e-9`");
					break;
				}
		if (isComparison(b->op) && b->left && b->left->type == ExprType::BINARY && isComparison(static_cast<BinExpr *>(b->left)->op))
			warn("chained-comparison", "a chained comparison does not test a range", line, col,
				"`a < b < c` is `(a < b) < c`: the true/false result of the first comparison is compared with c; write `a < b & b < c`");
		if (b->op == TokenType::BITWISE_AND || b->op == TokenType::BITWISE_OR || b->op == TokenType::BITWISE_XOR) {
			if (isCondition(b->left) || isCondition(b->right)) {
				string bit = b->op == TokenType::BITWISE_AND ? "&&" : b->op == TokenType::BITWISE_OR ? "||" : "^^";
				string logical = bit.substr(0, 1), word = b->op == TokenType::BITWISE_AND ? "and" : b->op == TokenType::BITWISE_OR ? "or" : "xor";
				addFix(warn("bitwise-on-conditions", "`" + bit + "` is the bitwise operator", line, col,
							 "in y-- `" + bit + "` works on the bits of integers and does not short-circuit; the logical operator is `" + logical + "` (or `" + word + "`)"),
					line, col, bit, logical, "use the logical operator `" + logical + "`");
			}
		}
		if ((b->op == TokenType::SLASH || b->op == TokenType::FLOOR_DIV || b->op == TokenType::MOD) && b->right && b->right->type == ExprType::NUMBER && static_cast<NumberExpr *>(b->right)->val == 0)
			warn("division-by-zero", "division by zero", line, col, "this raises DivisionByZeroError every time it runs");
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
			if ((b->op == TokenType::IS_IN || b->op == TokenType::IS_NOT_IN) && typed && lintStrictFile && b->left && b->right && b->right->sty)
				floatLookup(b->right->sty, b->left, b->op == TokenType::IS_IN ? "is in" : "is not in", e->line, e->col, "`x is in` / `x is not in`");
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
			binaryLints(b);
			expr(b->left);
			if ((b->op == TokenType::IS || b->op == TokenType::IS_NOT) && b->right && b->right->type == ExprType::VAR && ylang_tt::isTypeName(static_cast<VarExpr *>(b->right)->name))
				break; // `x is int`: a type, never looked up as a name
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
			else if (c->nativeSpec) { // `bitset[N]()`: the constructor of a native type; its class is the VM's business
			} else {
				use(c->name, e->line, e->col);
				callCheck(c, e->line, e->col);
			}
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
			if (sameTarget(t->trueBranch, t->falseBranch))
				warn("identical-branches", "both results of this conditional expression are the same", e->line, e->col,
					"the condition changes nothing; write the value alone, or fix one of the two results");
			expr(t->condition);
			expr(t->trueBranch);
			expr(t->falseBranch);
			break;
		}
		case ExprType::FSTRING: {
			bool fields = false;
			for (auto p : static_cast<FStringExpr *>(e)->parts) {
				fields = fields || (p && (p->type != ExprType::STRING || p->line != e->line || p->col != e->col)); // literal text carries the f-string position, a `{"a"}` field its own
				expr(p);
			}
			if (!fields)
				addFix(warn("useless-fstring", "this f-string has no `{...}` field", e->line, e->col,
							 "the `f` prefix does nothing here; remove it, or add the value you meant to insert: f\"total: {n}\""),
					e->line, e->col, "f\"", "\"", "remove the `f` prefix");
			break;
		}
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
			duplicateKeys(static_cast<SetExpr *>(e)->elements, [](Expr *x) { return x; }, "element");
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
			duplicateKeys(static_cast<DictExpr *>(e)->items, [](const std::pair<Expr *, Expr *> &kv) { return kv.first; }, "key");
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
			if (typed && m->object && m->object->sty) { // FileStream.Open(...) and handle.Write(...): the removed PascalCase names, by static type only
				const SType *t = m->object->sty;
				string now = removedFileName(m->method);
				bool onModule = t->k == TK::Module && t->name == "FileStream" && (m->method == "Open" || m->method == "SafeOpen");
				bool onHandle = t->k == TK::Class && t->name == "file";
				if (!now.empty() && (onModule || onHandle))
					addFix(warn("removed-file-name", "'" + m->method + "' was renamed '" + now + "'", m->line, m->col + 1, "the PascalCase FileStream names were removed; use '" + now + "'", "", m->method),
						m->line, m->col + 1, m->method, now, "use the new name: `" + now + "`");
			}
			if (typed && lintStrictFile && m->object && m->object->sty && !m->args.empty() && m->args[0])
				floatLookup(m->object->sty, m->args[0], m->method, m->line, m->col + 1, "." + m->method + "(...)");
			expr(m->object);
			for (auto a : m->args)
				expr(a);
			break;
		}
		case ExprType::RANGE: {
			auto r = static_cast<RangeExpr *>(e);
			if (r->start && r->end && !r->step && r->start->type == ExprType::NUMBER && r->end->type == ExprType::NUMBER) {
				double a = static_cast<NumberExpr *>(r->start)->val, z = static_cast<NumberExpr *>(r->end)->val;
				if (a > z || (a == z && !r->endInclusive))
					warn("negative-step-range", "this range is empty", e->line > 0 ? e->line : r->start->line, e->line > 0 ? e->col : r->start->col,
						a == z ? "an exclusive range with equal bounds is always empty; use " + targetText(r->start) + "..." + targetText(r->end) + " to include the value"
								 : "a range counts upwards: " + targetText(r->start) + " to " + targetText(r->end) + " holds nothing; swap the bounds, or count down with range(" + targetText(r->start) + ", " + targetText(r->end) + ", -1)");
				if (a > z && r->endInclusive && z == std::floor(z)) // range() excludes its end: step one past it to keep the inclusive end
					out.back().helps.back() = "a range counts upwards: " + targetText(r->start) + " to " + targetText(r->end) + " holds nothing; swap the bounds, or count down with range(" + targetText(r->start) + ", " + std::to_string((long long)z - 1) + ", -1)";
			}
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
			captureReads(l->captures, l->body, e->line, e->col);
			function(l->params, l->body, e->line, e->col, l->captures);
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
		if (scoped) {
			if (scopes.size() > 1) // a function defined in a nested block stays callable in the enclosing one at run time
				for (auto &kv : scopes.back())
					if (kv.second.isFunc && !scopes[scopes.size() - 2].count(kv.first)) {
						scopes[scopes.size() - 2][kv.first] = kv.second;
						scopes[scopes.size() - 2][kv.first].report = false;
					}
			popScope();
		}
	}
	// `function<<a, @b, *>>(...)`: the capture list reads the names at the place that makes the closure
	void captureReads(const std::vector<CaptureSpec> &caps, const std::vector<Stmt *> &body, int line, int col) {
		for (auto &c : caps) {
			if (!c.wildcard)
				use(c.name, c.line ? c.line : line, c.col ? c.col : col);
			else
				sw::visitStmts(body, [](Stmt *) {}, [&](Expr *x) {
					if (x->type != ExprType::VAR)
						return;
					for (auto it = scopes.rbegin(); it != scopes.rend(); ++it) { // only names that exist here (the others are the body's own or global)
						auto f = it->find(static_cast<VarExpr *>(x)->name);
						if (f != it->end()) {
							f->second.used = true;
							return;
						}
					}
				});
		}
	}
	void function(const std::vector<ParamSpec> &params, const std::vector<Stmt *> &body, int line, int col, const std::vector<CaptureSpec> &caps = {}) {
		// functions and lambdas see globals, not the locals of the function around them (no closures)
		auto outer = std::move(scopes);
		scopes.clear();
		pushScope();
		for (auto &s : outer)
			for (auto &kv : s)
				if (kv.second.isFunc)
					scopes.back()[kv.first] = {kv.second.line, kv.second.col, true, false, false, true};
		bool report = reportParams;
		reportParams = false;
		{ // captured names are variables of the function (taken from the scope around it)
			std::set<string> names;
			for (auto &c : caps) {
				if (!c.wildcard)
					names.insert(c.name);
				else
					sw::visitStmts(body, [](Stmt *) {}, [&](Expr *x) {
						if (x->type != ExprType::VAR)
							return;
						const string &n = static_cast<VarExpr *>(x)->name;
						for (auto &sc : outer)
							if (sc.count(n))
								names.insert(n);
					});
			}
			for (auto &n : names) {
				declare(n, line, col, false, true);
				auto d = scopes.back().find(n);
				if (d != scopes.back().end()) {
					d->second.isArg = true;
					d->second.used = true;
				}
			}
		}
		for (auto &p : params) {
			expr(p.defaultValue);
			declare(p.name, line, col, false, true);
			auto d = scopes.back().find(p.name);
			if (d != scopes.back().end()) {
				d->second.isArg = true;
				d->second.isParam = report && !p.isVariadic && !p.isKwargs;
				d->second.isConst = p.isConst && p.mode != CopyMode::REF;
				d->second.isRef = p.mode == CopyMode::REF; // writing through an @ parameter is its purpose
			}
		}
		// a `return` with a value next to a bare `return`
		Stmt *bare = nullptr;
		bool valued = false;
		eachStmt(body, [&](Stmt *st) {
			if (st->type != StmtType::RETURN)
				return;
			if (static_cast<ReturnStmt *>(st)->value)
				valued = true;
			else if (!bare)
				bare = st;
		});
		if (bare && valued)
			warn("inconsistent-return", "this `return` gives no value, but other returns of the function do", bare->line, bare->col,
				"a bare return gives None to the caller; return a value on every path, or on none");
		funcDepth++;
		block(body, false);
		funcDepth--;
		popScope();
		scopes = std::move(outer);
	}
	void emptyBody(const std::vector<Stmt *> &body, const char *what, int line, int col) {
		if (body.empty())
			warn("empty-block", string("this ") + what + " has an empty body", line, col,
				"it does nothing; write the body, or remove the statement", "", what);
	}
	// 1 / 0 for a literal that is always truthy / falsy (bool, number, string, list), -1 otherwise
	int constTruth(Expr *c) {
		if (!c)
			return -1;
		if (c->type == ExprType::BOOL)
			return static_cast<BoolExpr *>(c)->value;
		if (c->type == ExprType::NUMBER)
			return static_cast<NumberExpr *>(c)->val != 0;
		if (c->type == ExprType::STRING)
			return !static_cast<StringExpr *>(c)->val.empty();
		if (c->type == ExprType::LIST)
			return !static_cast<ListExpr *>(c)->elements.empty();
		return -1;
	}
	void condition(Expr *c, const char *keyword, bool otherBranches = true) {
		if (int t = constTruth(c); t >= 0 && c->line != 0) { // (line 0: a condition the parser made, like the scope block of `select`)
			bool truthy = t == 1;
			warn("constant-condition", string("this ") + keyword + " condition is always " + (truthy ? "true" : "false"), c->line, c->col,
				truthy ? (otherBranches ? "the other branches never run; remove the condition or the dead branches" : "the condition does nothing; remove it and keep the body")
						 : "the body never runs; remove it or fix the condition");
		}
		expr(c);
	}
	bool catches(const string &earlier, const string &later, int depth = 0) { // does `catch earlier` take everything `catch later` takes?
		if (earlier == "Error") // everything but a cancellation (CancelledError and DeadlineError are not Errors)
			return !catches("CancelledError", later, depth + 1);
		if (depth > 64) // cyclic `inherits`
			return false;
		for (string cur = later; !cur.empty();) {
			if (cur == earlier)
				return true;
			auto p = classParent.find(cur);
			if (p != classParent.end()) {
				for (auto &parent : p->second)
					if (catches(earlier, parent, depth + 1))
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
	// float-int-lookup: a list[float] / set[float] searched for an int (`fs.contains(1)`, `1 is in fs`): `1 === 1.0` is false, so the answer never changes
	void floatLookup(const SType *coll, Expr *key, const string &how, int line, int col, const string &shown) {
		static const std::unordered_set<string> lookups = {"contains", "index", "count", "remove", "discard", "is in", "is not in"};
		if (!lookups.count(how) || (coll->k != TK::List && coll->k != TK::Set) || coll->args.empty() || coll->args[0]->k != TK::Float)
			return;
		auto *n = key->type == ExprType::NUMBER ? static_cast<NumberExpr *>(key) : nullptr;
		bool literal = n && !n->isFloat && !n->fw && !n->raw.empty() && n->raw.find_first_not_of("0123456789") == string::npos;
		if (!literal && !(key->sty && key->sty->k == TK::Int))
			return;
		bool inverse = how == "is not in";
		Diagnostic &d = warn("float-int-lookup", string(inverse ? "an int is never in this " : "an int is never found in this ") + coll->str() + ", so " + shown + (inverse ? " is always true" : " never matches"), line, col,
			"`1 === 1.0` is false: look for a float (`1.0`) or convert with float(x)", "", how);
		if (literal)
			addFix(d, key->line, key->col, n->raw, n->raw + ".0", "write the float: `" + n->raw + ".0`");
	}
	// does the body leave the switch, or touch a variable the switch value is made of?
	static bool exitsOrChanges(const std::vector<Stmt *> &body, const std::unordered_set<string> &names, bool callsChange) {
		auto touches = [&](Expr *t) { Expr *r = rootOf(t); return r && r->type == ExprType::VAR && names.count(static_cast<VarExpr *>(r)->name); };
		for (auto s : body) {
			if (!s)
				continue;
			switch (s->type) {
			case StmtType::RETURN: case StmtType::BREAK: case StmtType::THROW: case StmtType::CONTINUE: case StmtType::SKIP: return true; // continue and skip go on with the enclosing loop (skip leaves the switch like continue)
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
			sig += string(p.isVariadic ? "*" : "") + (p.isKwargs ? "**" : "") + ":" + std::to_string((int)p.type) + (p.spec ? p.spec->str() : string()) + ",";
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
				key = "f " + f->name + (f->name == "main" ? "" : "(" + signature(f) + ")"); // main cannot be overloaded
			} else if (s->type == StmtType::CLASS)
				key = "c " + static_cast<ClassStmt *>(s)->name;
			else if (s->type == StmtType::LET && static_cast<LetStmt *>(s)->name == "main")
				hasMain = true; // there is a `main`, just not a function: the run-time error says so
			if (key.empty())
				continue;
			auto it = seen.find(key);
			if (it == seen.end()) {
				seen[key] = s->line;
				continue;
			}
			string name = s->type == StmtType::FUNC ? static_cast<FuncStmt *>(s)->name : static_cast<ClassStmt *>(s)->name;
			bool isFunc = s->type == StmtType::FUNC;
			warn("duplicate-definition", "'" + name + "' is defined twice" + (isFunc && name != "main" ? " with the same parameters" : ""), s->line, s->col,
				isFunc ? "the earlier definition is on line " + std::to_string(it->second) + (name == "main" ? "; a program has one main()" : "; remove one, or give the two different parameters (an overload)")
						 : "the earlier definition on line " + std::to_string(it->second) + " is not replaced: the program stops with a NameError when the second class is defined; remove one or rename it",
				"", name);
			if (isFunc) // the program would stop with a NameError on startup anyway
				out.back().severity = Severity::Error;
		}
		for (Stmt *s : program) // `let f` next to `define function f`: one hides the other and the call fails at run time
			if (s && s->type == StmtType::LET && funcLine.count(static_cast<LetStmt *>(s)->name) && static_cast<LetStmt *>(s)->name != "main")
				warn("duplicate-definition", "'" + static_cast<LetStmt *>(s)->name + "' is both a variable and a function", s->line, s->col,
					"the function is on line " + std::to_string(funcLine[static_cast<LetStmt *>(s)->name]) + "; rename one of them", "", static_cast<LetStmt *>(s)->name);
		for (Stmt *s : program)
			if (s && !anchor)
				anchor = s;
		if (!hasMain && !lintModuleFile)
			warn("missing-main", "this program has no main() function", anchor ? anchor->line : 1, anchor ? anchor->col : 1,
				wrongCase.empty() ? "the program runs `define function main(): { ... }`; without it only the top-level declarations are executed"
										: "'" + wrongCase + "' is not 'main': the name is lower case", "", wrongCase.empty() ? "" : wrongCase);
	}
	void stmt(Stmt *s) {
		switch (s->type) {
		case StmtType::LET: {
			auto l = static_cast<LetStmt *>(s);
			if (l->value && l->value->type == ExprType::METHOD_CALL) {
				auto m = static_cast<MethodCallExpr *>(l->value);
				static const std::unordered_set<string> inPlace = {"upper", "lower", "capitalize", "casefold", "strip", "lstrip", "rstrip", "center", "ljust", "rjust",
					"reverse", "sort", "unique", "flatten", "rotate", "shuffle", "fill", "compact", "dedup", "intersperse", "interleave", "sort_by", "title", "swapcase", "trim", "squeeze"};
				if (m->object && m->object->type == ExprType::VAR && inPlace.count(m->method)) {
					const string &recv = static_cast<VarExpr *>(m->object)->name;
					size_t keepArg = m->method == "sort" ? 1 : 0; // the modify_original argument; a literal false means a copy is returned
					bool copies = m->args.size() > keepArg && m->args[keepArg]->type == ExprType::BOOL && !static_cast<BoolExpr *>(m->args[keepArg])->value;
					if (!copies && recv != "self" && recv != "obj" && recv != l->name && !topClasses.count(recv))
						addFix(warn("inplace-result", "'" + m->method + "' also changes '" + recv + "' itself", m->object->line, m->object->col,
									 "methods work in place and return the receiver, so '" + l->name + "' and '" + recv + "' both hold the new value; `($" + recv + ")." + m->method + "(...)` works on a copy" + (strTwinOf(m->method).empty() ? string() : "; a string also has the twin `" + strTwinOf(m->method) + "()`, which returns a new string and leaves '" + recv + "' alone"), "", recv),
							m->object->line, m->object->col, recv, "($" + recv + ")", "work on a copy: `($" + recv + ")." + m->method + "(...)`");
				}
			}
			expr(l->value);
			declare(l->name, s->line, s->col, true, false, true);
			if (l->isConst && !scopes.empty()) {
				auto d = scopes.back().find(l->name);
				if (d != scopes.back().end())
					d->second.isConst = true;
			}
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
			for (size_t k = 0; k < ml->names.size(); k++) {
				declare(ml->names[k], s->line, s->col, true, false, true);
				if (ml->isConsts[k] && !scopes.empty()) {
					auto d = scopes.back().find(ml->names[k]);
					if (d != scopes.back().end())
						d->second.isConst = true;
				}
			}
			break;
		}
		case StmtType::ASSIGN: {
			auto a = static_cast<AssignStmt *>(s);
			if (a->target && a->target->type == ExprType::VAR) {
				const string &tn = static_cast<VarExpr *>(a->target)->name;
				bool isConst = false, local = false;
				for (auto it = scopes.rbegin(); it != scopes.rend() && !local; ++it) {
					auto f = it->find(tn);
					if (f != it->end()) {
						local = true;
						isConst = f->second.isConst;
					}
				}
				if (isConst || (!local && constGlobals.count(tn)))
					warn("const-reassignment", "'" + tn + "' is const and cannot be assigned", s->line, a->target->line == s->line && a->target->col > 0 ? a->target->col : s->col,
						"this raises ConstError when it runs; declare it with a plain `let` if it has to change", "", tn);
			}
			if (a->op == TokenType::ASSIGN && sameTarget(a->target, a->value) && (a->target->type == ExprType::VAR || a->target->type == ExprType::GET || a->target->type == ExprType::INDEX))
				warn("self-assignment", "'" + targetText(a->target) + "' is assigned to itself", s->line, s->col,
					"this does nothing; remove it or assign the value you meant", "", a->target->type == ExprType::VAR ? targetText(a->target) : "");
			expr(a->value);
			if ((a->op == TokenType::DIV_EQ || a->op == TokenType::FLOOR_DIV_EQ || a->op == TokenType::MOD_EQ) && a->value && a->value->type == ExprType::NUMBER && static_cast<NumberExpr *>(a->value)->val == 0)
				warn("division-by-zero", "division by zero", s->line, s->col, "this raises DivisionByZeroError every time it runs");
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
							f->second.stored = true;
							f->second.used |= f->second.isRef;
							if (f->second.isLoopVar && a->op == TokenType::ASSIGN)
								warn("loop-variable-reassigned", "the loop variable '" + v->name + "' is overwritten", v->line, v->col,
									"it is a copy of the element: the collection does not change and the next pass replaces the value; loop with `for @" + v->name + " in ...` to change the elements, or use another name", "", v->name);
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
					"rename the nested function; a call of '" + f->name + "' would not say whether it means this one or the global one on line " + std::to_string(funcLine[f->name]), "", f->name);
				out.back().severity = Severity::Error;
			}
			declare(f->name, s->line, s->col, false, true, false, !isMethod && funcDepth == 0);
			if (!scopes.empty())
				scopes.back()[f->name].isFunc = true;
			// stubs (empty, or only a throw) keep their parameters for the signature's sake
			reportParams = scopes.empty() && f->name != "main" && !f->body.empty() && !(f->body.size() == 1 && f->body[0] && f->body[0]->type == StmtType::THROW);
			captureReads(f->captures, f->body, s->line, s->col);
			function(f->params, f->body, s->line, s->col, f->captures);
			break;
		}
		case StmtType::CLASS: {
			auto c = static_cast<ClassStmt *>(s);
			declare(c->name, s->line, s->col, false, true);
			for (auto &p : c->parents)
				use(p, s->line, s->col);
			// an ancestor without any constructor leaves nothing to call (unknown/imported classes count as having one)
			std::function<bool(const string &, int)> parentHasCtor = [&](const string &n, int d) {
				if (!topClasses.count(n) || classCtor.count(n) || d > 50)
					return true;
				auto pp = classParent.find(n);
				if (pp != classParent.end())
					for (auto &q : pp->second)
						if (parentHasCtor(q, d + 1))
							return true;
				return false;
			};
			if (!c->parents.empty() && parentHasCtor(c->parents[0], 0))
				for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody})
					for (auto *st : *body) {
						if (!st || st->type != StmtType::FUNC || static_cast<FuncStmt *>(st)->name != "__construct__")
							continue;
						bool callsSuper = false;
						eachStmt(static_cast<FuncStmt *>(st)->body, [&](Stmt *x) {
							if (x->type != StmtType::EXPR)
								return;
							Expr *ex = static_cast<ExprStmt *>(x)->expr;
							if (ex && ex->type == ExprType::METHOD_CALL) {
								if (static_cast<MethodCallExpr *>(ex)->method == "__construct__")
									callsSuper = true; // Parent.__construct__(...) is an explicit parent call
								ex = static_cast<MethodCallExpr *>(ex)->object;
							}
							callsSuper = callsSuper || (ex && ex->type == ExprType::CALL && static_cast<CallExpr *>(ex)->name == "super");
						});
						if (!callsSuper)
							warn("missing-super-call", "this constructor never calls the constructor of '" + c->parents[0] + "'", st->line, st->col,
								"the fields '" + c->parents[0] + "' sets up are missing from the new object; call `super().__construct__(...)` first", "", "__construct__");
					}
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
			emptyBody(i->body, "if", s->line, s->col);
			block(i->body);
			std::vector<Expr *> conds{i->condition};
			for (auto &el : i->elifs) {
				for (Expr *earlier : conds)
					if (el.first && sameTarget(earlier, el.first)) {
						warn("duplicate-condition", "this elif repeats an earlier condition of the chain", el.first->line, el.first->col,
							"the first branch with this condition always wins, so this one never runs; fix the condition or remove the branch");
						break;
					}
				conds.push_back(el.first);
				condition(el.first, "elif", true);
				block(el.second);
			}
			block(i->elseBody);
			break;
		}
		case StmtType::WHILE: {
			auto w = static_cast<WhileStmt *>(s);
			Expr *c = w->condition;
			if (constTruth(c) == 0)
				condition(c, "while");
			else
				expr(c);
			emptyBody(w->body, "while", s->line, s->col);
			if (constTruth(c) == 1 && !w->body.empty()) {
				bool leaves = loopLeaves(w->body);
				if (!leaves)
					warn("infinite-loop", "this loop never ends", s->line, s->col,
						"the condition is always true and the body has no break, return or throw; add a way out");
			}
			block(w->body);
			break;
		}
		case StmtType::DO_WHILE: {
			auto w = static_cast<DoWhileStmt *>(s);
			block(w->body);
			if (constTruth(w->condition) == 1 && !w->body.empty() && !loopLeaves(w->body))
				warn("infinite-loop", "this loop never ends", s->line, s->col,
					"the condition is always true and the body has no break, return or throw; add a way out");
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
			for (size_t vi = 0; vi < f->loopVars.size(); vi++) {
				declare(f->loopVars[vi], s->line, s->col, false);
				scopes.back()[f->loopVars[vi]].isLoopVar = !(vi < f->isRef.size() && f->isRef[vi]);
			}
			emptyBody(f->body, "for", s->line, s->col);
			block(f->body);
			popScope();
			break;
		}
		case StmtType::SWITCH: {
			auto sw = static_cast<SwitchStmt *>(s);
			expr(sw->target);
			{ // two arms with the same literal: the second can never run
				std::vector<Expr *> seenVals;
				for (auto &c : sw->cases) {
					if (!c.value || (c.value->type != ExprType::NUMBER && c.value->type != ExprType::STRING && c.value->type != ExprType::BOOL))
						continue;
					auto first = std::find_if(seenVals.begin(), seenVals.end(), [&](Expr *v) { return sameTarget(v, c.value); });
					if (first == seenVals.end())
						seenVals.push_back(c.value);
					else
						warn("duplicate-case", "this case value already appears on line " + std::to_string((*first)->line), c.value->line, c.value->col,
							"the first matching case wins, so this body never runs; remove it or change the value");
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
			if (sw->defaultBody.empty() && !targetCall)
				warn("switch-without-exit", "this default body is empty, so the switch repeats forever for a value no case matches", s->line, s->col,
					"a switch matches again after each body: end the default with `break` or `return`");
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
					if (importUse.count(type))
						importUse[type].used = true;
					if (lookedUp(type) && !findErrorType(type) && !classParent.count(type)) { // `catch cls`: a variable is not looked up, the name itself is matched
						use(type, c.line, c.col);
						warn("unknown-error-type", "'" + type + "' is a variable, so this catch never matches", c.line, c.col,
							"catch matches error types by name; write the error type itself (catch ValueError ...)", "", type);
					} else if (!findErrorType(type) && !classParent.count(type) && !dynamicNames && !fileImport && !importedNames.count(type) && !globals.count(type) && !lookedUp(type)) {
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
						"handle the error, or at least print it: catch " + c.types[0] + " as e do: { println(e) }");
				pushScope();
				if (!c.binding.empty())
					declare(c.binding, c.line, c.col, true);
				block(c.body, false);
				popScope();
				seen.insert(seen.end(), c.types.begin(), c.types.end());
			}
			block(t->elseBlock);
			eachStmt(t->finallyBlock, [&](Stmt *x) {
				if (x->type == StmtType::RETURN)
					warn("return-in-finally", "a return inside finally discards any error on its way out", x->line, x->col,
						"an error raised in the try (or in a catch) disappears without a trace; return after the try statement instead");
			});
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
			} else if (x && x->type == ExprType::CALL && !static_cast<CallExpr *>(x)->callee) {
				static const std::unordered_set<string> valueOnly = {"length", "string", "int", "float", "bool", "typeof", "abs", "min", "max", "sum", "list", "tuple", "set", "dict", "range", "sorted", "round", "reversed", "zip", "enumerate", "chr", "ord", "divmod", "repr", "clamp", "any", "all"};
				const string &fn = static_cast<CallExpr *>(x)->name;
				if (valueOnly.count(fn) && builtins.count(fn) && !globals.count(fn) && !lookedUp(fn))
					warn("unused-result", "the result of " + fn + "() is thrown away", x->line, x->col,
						fn + "() only computes a value; store it (`let v = " + fn + "(...)`), print it, or remove the call", "", fn);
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
			if (im->symbols.empty() || !globals.count(lib)) // a local `import X from Math` must not hide the top-level `import Math`
				declare(lib, s->line, s->col, false);
			if (lib == "Vector")
				declare("vector", s->line, s->col, false);
			break;
		}
		case StmtType::ASSERT: {
			auto a = static_cast<AssertStmt *>(s);
			if (a->condition && ((a->condition->type == ExprType::BOOL && static_cast<BoolExpr *>(a->condition)->value) || (a->condition->type == ExprType::NUMBER && static_cast<NumberExpr *>(a->condition)->val != 0)))
				warn("constant-assert", "this assert can never fail", s->line, s->col, "the condition is a literal that is always true; assert something the program computes");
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
// ---- W0044 never-changed (S18): a variable that is only ever read could be const ----
// Rust's unused `mut`: a local, global, parameter, loop variable or `as` binding that nothing writes. "Written" is judged without types, so
// it is conservative: a write through the name (`x = ..`, `x[i] = ..`, `x.f = ..`, `x++`, `delete x`), `@x` anywhere, a method that is not known to be
// pure, and every place where the value can reach code that writes it (an argument of a call to user code, a value stored in another variable,
// a list, a field or returned) count as a change, because a const name makes the VM refuse writes to the object it holds.
struct ConstLint {
	struct D {
		string name;
		int line, col;
		int kind; // 0 let / global, 1 parameter, 2 loop variable, 3 `as` binding
		bool written = false, read = false;
		bool hasKid = false; // some D has this one as its parent
		D *parent = nullptr; // `x is T as n`: n names (a part of) x, so a change through n is a change of x
		bool ref = false; // `for @v`, `as @n`
		string fixOld{}, fixNew{};
		int fixLine = 0, fixCol = 0;
		int seq = 0;
		bool userObj = false; // a parameter whose type is a class: its `keys` or `count` is a method somebody wrote (maybe in another file)
		bool plainColl = false; // a parameter written as a list / dict / set / tuple / str: iterating it cannot run user code (a Channel or an iterator object could)
	};
	const std::unordered_set<string> &builtins;
	std::vector<Diagnostic> &out;
	std::deque<D> store;
	std::vector<std::unordered_map<string, D *>> scopes;
	std::unordered_set<string> userMethods, userFuncs, refMethods;
	std::unordered_map<string, std::vector<const FuncStmt *>> funcs;
	int seq = 0;
	ConstLint(const std::unordered_set<string> &b, std::vector<Diagnostic> &o) : builtins(b), out(o) {}

	static bool pureBuiltin(const string &n) {
		static const std::unordered_set<string> s = {"println", "print", "eprintln", "eprint", "length", "string", "int", "float", "bool", "bigint", "typeof", "abs", "min", "max", "sum", "round", "repr", "chr", "ord", "divmod", "clamp", "any", "all"};
		return s.count(n) > 0;
	}
	static bool pureMethod(const string &n) {
		// probed on const receivers: methods that neither change the receiver nor hand out a part of it
		static const std::unordered_set<string> s = {"find", "rfind", "count", "index", "contains", "startswith", "endswith", "isdigit", "isalpha", "isalnum", "isspace", "isupper", "islower",
			"isnumeric", "split", "chars", "words", "lines", "to_int", "to_float", "sum", "average", "product", "is_empty", "any", "all", "keys", "has_key", "is_subset", "issubset", "isdisjoint", "length"};
		return s.count(n) > 0;
	}
	D *find(const string &n) {
		for (auto it = scopes.rbegin(); it != scopes.rend(); ++it) {
			auto f = it->find(n);
			if (f != it->end())
				return f->second;
		}
		return nullptr;
	}
	D *declare(const string &n, int line, int col, int kind) {
		if (n.empty() || n.find('.') != string::npos)
			return nullptr;
		if (!scopes.empty() && scopes.back().count(n))
			scopes.back()[n]->written = true; // declared again in the scope: the first one is replaced
		store.push_back(D{n, line, col, kind});
		D *d = &store.back();
		d->seq = ++seq;
		if (!scopes.empty())
			scopes.back()[n] = d;
		return d;
	}
	void write(const string &n) {
		if (D *d = find(n))
			d->written = true;
	}
	static Expr *root(Expr *e) {
		while (e && e->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(e)->mode == CopyMode::DEEP)
			return nullptr; // `($x).m()` works on a copy
		while (e && (e->type == ExprType::INDEX || e->type == ExprType::GET || e->type == ExprType::OWNERSHIP || e->type == ExprType::METHOD_CALL))
			e = e->type == ExprType::INDEX ? static_cast<IndexExpr *>(e)->base : e->type == ExprType::GET ? static_cast<GetExpr *>(e)->object : e->type == ExprType::OWNERSHIP ? static_cast<OwnershipExpr *>(e)->expr : static_cast<MethodCallExpr *>(e)->object;
		return e && e->type == ExprType::VAR ? e : nullptr;
	}
	void writeRoot(Expr *e) {
		if (Expr *r = root(e))
			write(static_cast<VarExpr *>(r)->name);
	}
	// escape: the value of this expression flows somewhere that may keep and change it
	void ex(Expr *e, bool escape) {
		if (!e)
			return;
		switch (e->type) {
		case ExprType::VAR: {
			auto &n = static_cast<VarExpr *>(e)->name;
			if (D *d = find(n)) {
				d->read = true;
				if (escape)
					d->written = true;
			}
			break;
		}
		case ExprType::BINARY: {
			auto *b = static_cast<BinExpr *>(e);
			if (b->op == TokenType::COLON) { // named argument `name: value`
				ex(b->right, escape);
				break;
			}
			ex(b->left, false);
			ex(b->right, false);
			break;
		}
		case ExprType::CALL: {
			auto *c = static_cast<CallExpr *>(e);
			bool pure = !c->callee && pureBuiltin(c->name) && !userFuncs.count(c->name) && !find(c->name) && builtins.count(c->name);
			bool callable = userMethods.count("__call__") > 0; // calling a variable may run a `__call__` that changes the object
			if (c->callee) {
				ex(c->callee, false);
				if (callable)
					writeRoot(c->callee);
			} else if (D *d = find(c->name)) {
				d->read = true;
				if (callable)
					d->written = true;
			}
			auto f = funcs.find(c->name);
			for (size_t i = 0; i < c->args.size(); i++) {
				bool ref = false;
				if (f != funcs.end())
					for (auto *fn : f->second)
						if (i < fn->params.size() && fn->params[i].mode == CopyMode::REF)
							ref = true;
				if (ref) {
					writeRoot(c->args[i]);
					ex(c->args[i], true);
				} else
					ex(c->args[i], !pure);
			}
			if (!c->callee && c->name == "swap")
				for (auto *a : c->args)
					writeRoot(a);
			break;
		}
		case ExprType::METHOD_CALL: {
			auto *m = static_cast<MethodCallExpr *>(e);
			bool pure = pureMethod(m->method) && !userMethods.count(m->method);
			if (Expr *r = root(m->object))
				if (D *d = find(static_cast<VarExpr *>(r)->name); d && d->userObj)
					pure = false;
			if (pure)
				ex(m->object, false);
			else {
				writeRoot(m->object);
				ex(m->object, true);
			}
			for (size_t i = 0; i < m->args.size(); i++)
				ex(m->args[i], !pure || refMethods.count(m->method));
			if (refMethods.count(m->method))
				for (auto *a : m->args)
					writeRoot(a);
			break;
		}
		case ExprType::INDEX: {
			auto *i = static_cast<IndexExpr *>(e);
			ex(i->base, escape);
			ex(i->index, false);
			break;
		}
		case ExprType::GET:
			ex(static_cast<GetExpr *>(e)->object, escape);
			break;
		case ExprType::TERNARY: {
			auto *t = static_cast<TernaryExpr *>(e);
			ex(t->condition, false);
			ex(t->trueBranch, escape);
			ex(t->falseBranch, escape);
			break;
		}
		case ExprType::FSTRING:
			for (auto *p : static_cast<FStringExpr *>(e)->parts)
				ex(p, false);
			break;
		case ExprType::LIST:
			for (auto *p : static_cast<ListExpr *>(e)->elements)
				ex(p, true);
			break;
		case ExprType::SET:
			for (auto *p : static_cast<SetExpr *>(e)->elements)
				ex(p, true);
			break;
		case ExprType::TUPLE:
			for (auto *p : static_cast<TupleExpr *>(e)->elements)
				ex(p, true);
			break;
		case ExprType::VECTOR:
			for (auto *p : static_cast<VectorExpr *>(e)->elements)
				ex(p, true);
			break;
		case ExprType::DICT:
			for (auto &kv : static_cast<DictExpr *>(e)->items) {
				ex(kv.first, true);
				ex(kv.second, true);
			}
			break;
		case ExprType::OWNERSHIP: {
			auto *o = static_cast<OwnershipExpr *>(e);
			if (o->mode == CopyMode::REF) {
				writeRoot(o->expr);
				ex(o->expr, true);
			} else
				ex(o->expr, false);
			break;
		}
		case ExprType::SPREAD:
			ex(static_cast<SpreadExpr *>(e)->expr, true);
			break;
		case ExprType::INC_DEC:
			writeRoot(static_cast<IncDecExpr *>(e)->expr);
			ex(static_cast<IncDecExpr *>(e)->expr, false);
			break;
		case ExprType::RANGE: {
			auto *r = static_cast<RangeExpr *>(e);
			ex(r->start, false);
			ex(r->end, false);
			ex(r->step, false);
			break;
		}
		case ExprType::SLICE: {
			auto *r = static_cast<SliceExpr *>(e);
			ex(r->start, false);
			ex(r->end, false);
			ex(r->step, false);
			break;
		}
		case ExprType::COMPREHENSION: {
			auto *c = static_cast<CompExpr *>(e);
			scopes.emplace_back();
			ex(c->iterable, true);
			declare(c->varName, 0, 0, 2);
			ex(c->filter, false);
			for (auto &cl : c->rest) {
				ex(cl.iterable, true);
				if (!cl.var.empty())
					declare(cl.var, 0, 0, 2);
				ex(cl.cond, false);
			}
			ex(c->expression, true);
			ex(c->valueExpr, true);
			scopes.pop_back();
			break;
		}
		case ExprType::LAMBDA: {
			auto *l = static_cast<LambdaExpr *>(e);
			captureLint(l->captures, l->params, l->body);
			scopes.emplace_back();
			for (auto &p : l->params) {
				D *d = declare(p.name, 0, 0, 1);
				if (d)
					d->written = true;
				ex(p.defaultValue, true);
			}
			// whatever a lambda mentions can be changed when it runs
			sw::visitStmts(l->body, [](Stmt *) {}, [&](Expr *x) {
				if (x->type == ExprType::VAR)
					write(static_cast<VarExpr *>(x)->name);
			});
			block(l->body);
			scopes.pop_back();
			break;
		}
		default:
			break;
		}
	}
	void block(const std::vector<Stmt *> &body) {
		for (Stmt *s : body)
			stmt(s);
	}
	void scoped(const std::vector<Stmt *> &body) {
		scopes.emplace_back();
		block(body);
		finish();
	}
	void finish() {
		std::vector<D *> ds;
		for (auto &kv : scopes.back())
			ds.push_back(kv.second);
		std::sort(ds.begin(), ds.end(), [](D *a, D *b) { return a->seq < b->seq; });
		for (D *d : ds)
			report(d);
		scopes.pop_back();
	}
	// written itself, or through a binding made from it (`as n` and then `n.m()`): the object is shared, a const name would refuse that write
	bool changed(D *d) {
		if (d->written)
			return true;
		if (!d->hasKid)
			return false;
		for (D &o : store)
			if (o.parent == d && changed(&o))
				return true;
		return false;
	}
	void report(D *d) {
		if (!d->read || d->name[0] == '_' || d->line <= 0 || changed(d))
			return;
		Diagnostic g;
		g.severity = Severity::Warning;
		g.kind = "never-changed";
		g.title = "'" + d->name + "' is never changed";
		g.line = d->line;
		g.col = d->col;
		g.focus = d->name;
		g.label = "only read";
		string help = d->kind == 0 ? "a variable that is only read can be `let const " + d->name + " = ...`; a later write is then an error"
						: d->kind == 1 ? "write `const " + d->name + "` in the parameter list; a write in the body then raises an error at once"
						: d->kind == 2 ? string(d->ref ? "write `for @const " : "write `for const ") + d->name + " in ...`"
										  : string(d->ref ? "bind it with `as @const " : "bind it with `as const ") + d->name + "`";
		g.helps.push_back(help);
		if (!d->fixOld.empty())
			g.fixes.push_back({d->fixLine, d->fixCol, d->fixOld, d->fixNew, "make it const: `" + d->fixNew + "`"});
		out.push_back(std::move(g));
	}
	void declLet(LetStmt *l, bool global) {
		if (l->isConst && !scopes.empty() && scopes.back().count(l->name))
			scopes.back()[l->name]->written = true; // `let x = 1`, then `let const x = 2`: the second replaces the first, which a const refuses at file scope
		if (l->isConst || !l->value || l->name.find('.') != string::npos || l->name[0] == '_')
			return;
		bool ref = l->value->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(l->value)->mode == CopyMode::REF;
		bool deep = l->value->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(l->value)->mode == CopyMode::DEEP;
		D *d = declare(l->name, l->line, l->col, l->asNarrow ? 3 : 0);
		if (!d)
			return;
		(void)global;
		if (ref && !l->asNarrow) { // `let r = @x`: a reference, its own rules
			d->written = true;
			return;
		}
		if (l->asNarrow) {
			d->ref = ref;
			if (deep) {
				d->written = true;
				return;
			}
			if (ref) {
				d->fixOld = "@" + l->name;
				d->fixNew = "@const " + l->name;
			} else {
				d->fixOld = l->name;
				d->fixNew = "const " + l->name;
			}
			d->fixLine = l->line;
			d->fixCol = ref ? l->col - 1 : l->col;
		} else {
			d->fixOld = "let " + l->name;
			d->fixNew = "let const " + l->name;
			d->fixLine = l->line;
			d->fixCol = l->col;
		}
	}
	void stmt(Stmt *s) {
		if (!s)
			return;
		switch (s->type) {
		case StmtType::LET: {
			auto *l = static_cast<LetStmt *>(s);
			bool ref = l->value && l->value->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(l->value)->mode == CopyMode::REF;
			if (l->asNarrow) { // `as n`: the binding reads the tested name
				Expr *src = l->value && l->value->type == ExprType::OWNERSHIP ? static_cast<OwnershipExpr *>(l->value)->expr : l->value;
				if (ref)
					writeRoot(src); // a reference into it: writes through the binding change the source
				ex(src, false);
				Expr *srcRoot = root(src);
				bool copied = l->value && l->value->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(l->value)->mode == CopyMode::DEEP; // `as $n` binds a copy
				D *parentD = srcRoot && !copied ? find(static_cast<VarExpr *>(srcRoot)->name) : nullptr;
				declLet(l, scopes.size() == 1);
				if (parentD)
					if (D *nd = find(l->name))
						if (nd != parentD)
							nd->parent = parentD, parentD->hasKid = true;
				break;
			} else
				ex(l->value, true);
			declLet(l, scopes.size() == 1);
			(void)ref;
			break;
		}
		case StmtType::MULTI_LET: {
			auto *m = static_cast<MultiLetStmt *>(s);
			for (auto *v : m->values)
				ex(v, true);
			for (auto &n : m->names) {
				D *d = declare(n, 0, 0, 0);
				if (d)
					d->written = true;
			}
			break;
		}
		case StmtType::ASSIGN: {
			auto *a = static_cast<AssignStmt *>(s);
			ex(a->value, a->op == TokenType::ASSIGN || a->op == TokenType::COLON_EQ);
			if (a->target && a->target->type == ExprType::OWNERSHIP) {
				writeRoot(a->target);
				ex(a->target, false);
				break;
			}
			writeRoot(a->target);
			if (a->target && a->target->type != ExprType::VAR) { // `x[i] = v`: x and i are read
				if (a->target->type == ExprType::INDEX) {
					ex(static_cast<IndexExpr *>(a->target)->index, false);
				}
			} else if (a->target && a->op != TokenType::ASSIGN && a->op != TokenType::COLON_EQ) {
				if (D *d = find(static_cast<VarExpr *>(a->target)->name)) d->read = true;
			}
			break;
		}
		case StmtType::MULTI_ASSIGN: {
			auto *m = static_cast<MultiAssignStmt *>(s);
			for (auto *v : m->values)
				ex(v, true);
			for (auto *t : m->targets)
				writeRoot(t);
			break;
		}
		case StmtType::RETURN:
			ex(static_cast<ReturnStmt *>(s)->value, true);
			break;
		case StmtType::THROW:
			ex(static_cast<ThrowStmt *>(s)->message, true);
			break;
		case StmtType::EXPR:
			ex(static_cast<ExprStmt *>(s)->expr, false);
			break;
		case StmtType::ASSERT:
			ex(static_cast<AssertStmt *>(s)->condition, false);
			ex(static_cast<AssertStmt *>(s)->message, false);
			break;
		case StmtType::DELETE:
			writeRoot(static_cast<DeleteStmt *>(s)->target);
			ex(static_cast<DeleteStmt *>(s)->target, false);
			break;
		case StmtType::SKIP:
			ex(static_cast<SkipStmt *>(s)->count, false);
			break;
		case StmtType::IF: {
			auto *i = static_cast<IfStmt *>(s);
			ex(i->condition, false);
			scoped(i->body);
			for (auto &el : i->elifs) {
				ex(el.first, false);
				scoped(el.second);
			}
			scoped(i->elseBody);
			break;
		}
		case StmtType::WHILE: {
			auto *w = static_cast<WhileStmt *>(s);
			ex(w->condition, false);
			scoped(w->body);
			break;
		}
		case StmtType::DO_WHILE: {
			auto *w = static_cast<DoWhileStmt *>(s);
			scoped(w->body);
			ex(w->condition, false);
			break;
		}
		case StmtType::FOR: {
			auto *f = static_cast<ForStmt *>(s);
			scopes.emplace_back();
			block(f->inits);
			ex(f->condition, false);
			block(f->steps);
			scoped(f->body);
			finish();
			break;
		}
		case StmtType::FOR_EACH: {
			auto *f = static_cast<ForEachStmt *>(s);
			bool allConst = !f->loopVars.empty() && !userMethods.count("__next__") && !userMethods.count("__iter__") && !userMethods.count("__traverse__"); // an iterated object may run user code that changes it; D189: `for const v in xs` yields read-only elements: the loop cannot change xs
			for (size_t k = 0; k < f->loopVars.size(); k++)
				allConst = allConst && k < f->isConst.size() && f->isConst[k] && !(k < f->isRef.size() && f->isRef[k] && !f->isConst[k]);
			for (auto *c : f->collections) {
				D *cd = c && c->type == ExprType::VAR ? find(static_cast<VarExpr *>(c)->name) : nullptr;
				ex(c, !(allConst && cd && cd->plainColl));
			}
			scopes.emplace_back();
			for (size_t k = 0; k < f->loopVars.size(); k++) {
				bool isRef = k < f->isRef.size() && f->isRef[k];
				bool isConst = k < f->isConst.size() && f->isConst[k];
				D *d = declare(f->loopVars[k], s->line, s->col, 2);
				if (!d)
					continue;
				d->ref = isRef;
				if (isConst || f->loopVars.size() != 1 || f->loopVars[k][0] == '_')
					d->written = true;
				else if (isRef) {
					d->fixOld = "@";
					d->fixNew = "@const ";
					d->fixLine = s->line;
					d->fixCol = s->col;
				} else {
					d->fixOld = "for";
					d->fixNew = "for const";
					d->fixLine = s->line;
					d->fixCol = s->col;
				}
			}
			scoped(f->body);
			finish();
			break;
		}
		case StmtType::SWITCH: {
			auto *w = static_cast<SwitchStmt *>(s);
			ex(w->target, false);
			for (auto &c : w->cases) {
				ex(c.value, false);
				scoped(c.body);
			}
			scoped(w->defaultBody);
			break;
		}
		case StmtType::TRY: {
			auto *t = static_cast<TryStmt *>(s);
			scoped(t->tryBlock);
			for (auto &c : t->catches) {
				scopes.emplace_back();
				if (!c.binding.empty()) {
					D *d = declare(c.binding, 0, 0, 0);
					if (d)
						d->written = true;
				}
				block(c.body);
				finish();
			}
			scoped(t->elseBlock);
			scoped(t->finallyBlock);
			break;
		}
		case StmtType::FUNC:
			func(static_cast<FuncStmt *>(s));
			break;
		case StmtType::CLASS: {
			auto *c = static_cast<ClassStmt *>(s);
			for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody})
				for (Stmt *m : *body)
					if (m && m->type == StmtType::FUNC)
						func(static_cast<FuncStmt *>(m));
			break;
		}
		default:
			break;
		}
	}
	// `<<@a>>` that the body never changes: `<<@const a>>` says what the closure does (an error in strict mode and under --release, see yrun.cpp).
	// The body is walked once more with the captured names as variables; whatever the walk reports about the body's own locals is dropped.
	void captureLint(std::vector<CaptureSpec> &caps, const std::vector<ParamSpec> &params, const std::vector<Stmt *> &body) {
		bool any = false;
		for (auto &c : caps)
			any |= c.mode == CopyMode::REF && !c.isConst;
		if (!any)
			return;
		size_t keep = out.size();
		scopes.emplace_back();
		std::vector<std::pair<const CaptureSpec *, D *>> ds;
		for (auto &c : caps)
			if (!c.wildcard) {
				D *d = declare(c.name, 0, 0, 0);
				if (d && (c.mode != CopyMode::REF || c.isConst))
					d->written = true;
				else if (d)
					ds.push_back({&c, d});
			}
		// `<<@*>>`: every name the body uses that an enclosing scope declares is captured by reference
		const CaptureSpec *wild = nullptr; 
		std::vector<std::pair<string, D *>> wd;
		for (auto &c : caps)
			if (c.wildcard && c.mode == CopyMode::REF && !c.isConst)
				wild = &c;
		if (wild) {
			std::unordered_set<string> seen;
			for (auto &p : params)
				seen.insert(p.name);
			std::vector<string> names;
			sw::visitStmts(const_cast<std::vector<Stmt *> &>(body), [](Stmt *) {}, [&](Expr *x) {
				if (x->type == ExprType::VAR) {
					const string &n = static_cast<VarExpr *>(x)->name;
					if (seen.insert(n).second && find(n))
						names.push_back(n);
				}
			});
			for (auto &n : names)
				if (D *d = declare(n, 0, 0, 0))
					wd.push_back({n, d});
		}
		for (auto &p : params)
			if (D *d = declare(p.name, 0, 0, 1))
				d->written = true;
		block(body);
		scopes.pop_back();
		out.erase(out.begin() + keep, out.end());
		if (wild) {
			string list, fix;
			for (auto &nd : wd)
				if (!nd.second->written) {
					list += (list.empty() ? "'" : ", '") + nd.first + "'";
					fix += (fix.empty() ? "@const " : ", @const ") + nd.first;
				}
			if (!list.empty()) {
				Diagnostic g;
				g.severity = Severity::Warning;
				g.kind = "unmutated-ref-capture";
				g.title = list + " captured by `@*` but the closure never changes " + (list.find(',') == string::npos ? "it" : "them");
				g.line = wild->line;
				g.col = wild->col;
				g.focus = "@*";
				g.label = "only read in the body";
				g.helps.push_back("list the names and capture the unchanged ones with `@const`: `<<" + fix + ">>`");
				out.push_back(std::move(g));
			}
		}
		for (auto &cd : ds)
			if (!cd.second->written) {
				Diagnostic g;
				g.severity = Severity::Warning;
				g.kind = "unmutated-ref-capture";
				g.title = "'" + cd.first->name + "' is captured by reference but the closure never changes it";
				g.line = cd.first->line;
				g.col = cd.first->col;
				g.focus = cd.first->name;
				g.label = "only read in the body";
				g.helps.push_back("capture it with `@const " + cd.first->name + "`: it still sees later changes of the outer variable, and the compiler refuses a write");
				g.fixes.push_back({cd.first->line, cd.first->col, "@" + cd.first->name, "@const " + cd.first->name, "capture it read-only: `@const " + cd.first->name + "`"});
				out.push_back(std::move(g));
			}
	}
	void func(FuncStmt *f) {
		captureLint(f->captures, f->params, f->body);
		for (auto &c : f->captures) // an `@` capture lets the function change the name
			if (c.mode == CopyMode::REF) {
				if (!c.wildcard)
					write(c.name);
				else
					sw::visitStmts(f->body, [](Stmt *) {}, [&](Expr *x) {
						if (x->type == ExprType::VAR)
							write(static_cast<VarExpr *>(x)->name);
					});
			}
		scopes.emplace_back();
		for (auto &p : f->params) {
			D *d = declare(p.name, p.line, p.col, 1);
			if (!d)
				continue;
			if (p.spec && (p.spec->base == ValueType::LIST || p.spec->base == ValueType::DICT || p.spec->base == ValueType::SET || p.spec->base == ValueType::TUPLE || p.spec->base == ValueType::STRING))
				d->plainColl = true;
			auto isClass = [](const TypeSpec &t) { // not the classes of the standard library: their methods are known
				static const std::unordered_set<string> std{"Path", "Permission", "Serial", "OutStream", "InStream"};
				return t.base == ValueType::INSTANCE && !t.className.empty() && t.className.find('.') == string::npos && !std.count(t.className);
			};
			d->userObj = p.spec && (isClass(*p.spec) || std::any_of(p.spec->alts.begin(), p.spec->alts.end(), [&](auto &a) { return a && isClass(*a); }));
			if (p.isConst || p.mode != CopyMode::SHALLOW || p.isVariadic || p.isKwargs || p.line <= 0)
				d->written = true;
			else {
				d->fixOld = p.name;
				d->fixNew = "const " + p.name;
				d->fixLine = p.line;
				d->fixCol = p.col;
			}
			ex(p.defaultValue, true);
		}
		block(f->body);
		finish();
	}
	void run(const std::vector<Stmt *> &program) {
		auto classMethods = [&](ClassStmt *c) {
			for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody})
				for (Stmt *m : *body)
					if (m && m->type == StmtType::FUNC) {
						auto *f = static_cast<FuncStmt *>(m);
						userMethods.insert(f->name);
						for (auto &p : f->params)
							if (p.mode == CopyMode::REF)
								refMethods.insert(f->name);
					}
		};
		std::function<void(const std::vector<Stmt *> &)> collect = [&](const std::vector<Stmt *> &ss) {
			for (Stmt *s : ss) {
				if (!s)
					continue;
				if (s->type == StmtType::FUNC) {
					auto *f = static_cast<FuncStmt *>(s);
					userFuncs.insert(f->name);
					funcs[f->name].push_back(f);
					collect(f->body);
				} else if (s->type == StmtType::CLASS) {
					userFuncs.insert(static_cast<ClassStmt *>(s)->name);
					classMethods(static_cast<ClassStmt *>(s));
				} else if (s->type == StmtType::IF) {
					auto *i = static_cast<IfStmt *>(s);
					collect(i->body);
					for (auto &e : i->elifs)
						collect(e.second);
					collect(i->elseBody);
				}
			}
		};
		collect(program);
		scopes.emplace_back(); // the globals
		// a global is declared before the functions run, in source order
		for (Stmt *s : program) {
			if (!s)
				continue;
			if (s->type == StmtType::LET)
				stmt(s);
			else if (s->type == StmtType::MULTI_LET)
				stmt(s);
		}
		for (Stmt *s : program)
			if (s && s->type != StmtType::LET && s->type != StmtType::MULTI_LET)
				stmt(s);
		finish();
	}
};
} // namespace

// removed-file-name needs the static type of a receiver, and the strict checker is the one place that infers it. It also types
// non-strict files, but only while the file obeys its rules: one type problem (a list that also gets a user object, a
// variable that changes type...) and the file's types are not a promise about the run, so the lint stays silent for the file.
// What does not count as a type problem: values the checker cannot type at all (they have no type, so no lint, no false alarm),
// and the uses of the removed names themselves (a file "has no method 'Read'", which is what the lint is about).
// A function written without `-> T` whose every `return` is a file is taken as returning a file: the checker runs again with that.
static bool fileTypesTrusted(const std::vector<Stmt *> &program, const std::vector<string> &knownNames) {
	// `FileStream.Open(...)` has no type (the name was removed), so a handle bound from it would have none either; the lint is
	// about exactly such programs. Type them as if the call said `open` / `safe_open`, and put the old names back afterwards.
	std::vector<MethodCallExpr *> renamed;
	std::function<void(const std::vector<Stmt *> &)> collect = [&](const std::vector<Stmt *> &ss) {
		for (Stmt *s : ss) {
			if (!s)
				continue;
			if (s->type == StmtType::CLASS) {
				auto c = static_cast<ClassStmt *>(s);
				collect(c->publicBody);
				collect(c->privateBody);
				collect(c->protectedBody);
			} else if (s->type == StmtType::FUNC)
				collect(static_cast<FuncStmt *>(s)->body);
			else
				sw::visitStmt(s, [&](Stmt *st) {
					if (st != s && (st->type == StmtType::FUNC || st->type == StmtType::CLASS))
						collect({st});
				}, [&](Expr *e) {
					if (e->type != ExprType::METHOD_CALL)
						return;
					auto m = static_cast<MethodCallExpr *>(e);
					if (m->object && m->object->type == ExprType::VAR && static_cast<VarExpr *>(m->object)->name == "FileStream" && (m->method == "Open" || m->method == "SafeOpen"))
						renamed.push_back(m);
				});
		}
	};
	collect(program);
	for (auto *m : renamed)
		m->method = m->method == "Open" ? "open" : "safe_open";
	struct Restore {
		std::vector<MethodCallExpr *> &v;
		~Restore() {
			for (auto *m : v)
				m->method = m->method == "open" ? "Open" : "SafeOpen";
		}
	} restore{renamed};
	try {
		StrictOptions o;
		o.knownBuiltins = knownNames;
		std::map<const FuncStmt *, const SType *> inferred;
		auto isFile = [](const SType *t) { return t && t->k == TK::Class && t->name == "file"; };
		std::function<void(const std::vector<Stmt *> &)> scan = [&](const std::vector<Stmt *> &ss) { // every function and method (not the nested ones) whose returns are all files
			for (Stmt *s : ss) {
				if (!s)
					continue;
				if (s->type == StmtType::CLASS) {
					auto c = static_cast<ClassStmt *>(s);
					scan(c->publicBody);
					scan(c->privateBody);
					scan(c->protectedBody);
				} else if (s->type == StmtType::FUNC) {
					auto f = static_cast<FuncStmt *>(s);
					if (f->retWritten || inferred.count(f))
						continue;
					int n = 0;
					bool all = true;
					const SType *t = nullptr;
					sw::visitStmts(f->body, [&](Stmt *r) {
						if (r->type != StmtType::RETURN)
							return;
						n++;
						Expr *v = static_cast<ReturnStmt *>(r)->value;
						if (v && isFile(v->sty))
							t = v->sty;
						else
							all = false;
					}, [](Expr *) {});
					if (n > 0 && all && t)
						inferred[f] = t;
				}
			}
		};
		bool ok = true;
		for (int round = 0; round < 3; round++) {
			size_t before = inferred.size();
			o.inferredReturns = &inferred;
			ok = true;
			for (auto &d : strictTypeCheck(program, o))
				if (d.kind != "interop-import" && d.kind != "cannot-infer-type" && d.kind != "no-signature" && d.kind != "possibly-none" &&
					 !(d.kind == "no-such-member" && d.title.rfind("a file has no method", 0) == 0))
					ok = false;
			scan(program);
			if (inferred.size() == before)
				break;
		}
		return ok;
	} catch (...) {
		return false;
	}
}

// W: a call of an `extern` function with a raw ptr (parameter or result) or varargs, written outside a class method (docs/ffi.md)
static void ffiRawPointerLint(const std::vector<Stmt *> &program, std::vector<Diagnostic> &out) {
	std::map<string, string> risky; // function name -> why
	for (Stmt *s : program) {
		if (!s || s->type != StmtType::FUNC || static_cast<FuncStmt *>(s)->ffiKey.empty()) continue;
		ffi::Sig sig;
		ffi::parseKey(static_cast<FuncStmt *>(s)->ffiKey, sig);
		string why;
		for (auto &p : sig.params)
			if (p.second.k == ffi::K::Ptr) why = "takes a raw ptr";
		if (sig.ret.k == ffi::K::Ptr) why = why.empty() ? "returns a raw ptr" : "takes and returns a raw ptr";
		if (sig.varargs) why = "is variadic";
		if (!why.empty()) risky[static_cast<FuncStmt *>(s)->name] = why;
	}
	if (risky.empty()) return;
	for (Stmt *s : program) {
		if (!s || s->type != StmtType::FUNC || !static_cast<FuncStmt *>(s)->ffiKey.empty()) continue; // class methods are the place for such calls
		sw::visitStmts(static_cast<FuncStmt *>(s)->body, [](Stmt *) {}, [&](Expr *e) {
			if (e->type != ExprType::CALL || static_cast<CallExpr *>(e)->callee) return;
			auto it = risky.find(static_cast<CallExpr *>(e)->name);
			if (it == risky.end()) return;
			Diagnostic d;
			d.severity = Severity::Warning;
			d.kind = "ffi-raw-pointer";
			d.title = "'" + it->first + "' " + it->second + ": call it from a method of a class that owns the resource";
			d.line = e->line;
			d.col = e->col;
			d.focus = it->first;
			d.helps.push_back("a class can hold the ptr and free it in __destruct__ (docs/ffi.md); a call outside a class method is not checked by anything");
			out.push_back(std::move(d));
		});
	}
}

// ---- W0048 dropped-mutation (D172): a parameter is a copy, so a list / set / dict parameter that the function only changes (append, sort, `p[i] = v` ...)
// and never reads, returns, stores or passes on loses the change when the function returns: the caller's collection is unchanged.
// Judged on the names alone and kept narrow: every other occurrence of the name (a read, `return p`, `x = p`, an argument, a capture, `@p`) means the
// parameter is used and nothing is said. Methods named like a mutator in a user class are skipped (`add` may be the user's own).
static void droppedMutationLint(const std::vector<Stmt *> &program, std::vector<Diagnostic> &out) {
	static const std::unordered_set<string> mutators = {"append", "extend", "insert", "remove", "clear", "sort", "reverse", "add", "discard", "update", "setdefault", "push", "pop", "popitem", "fill", "shuffle"};
	std::unordered_set<string> userMethodNames;
	std::vector<const FuncStmt *> funcs;
	std::function<void(const std::vector<Stmt *> &)> collect = [&](const std::vector<Stmt *> &ss) {
		for (Stmt *s : ss) {
			if (!s)
				continue;
			if (s->type == StmtType::FUNC) {
				funcs.push_back(static_cast<FuncStmt *>(s));
				collect(static_cast<FuncStmt *>(s)->body);
			} else if (s->type == StmtType::CLASS) {
				auto *c = static_cast<ClassStmt *>(s);
				for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody})
					for (Stmt *m : *body)
						if (m && m->type == StmtType::FUNC) {
							userMethodNames.insert(static_cast<FuncStmt *>(m)->name);
							funcs.push_back(static_cast<FuncStmt *>(m));
							collect(static_cast<FuncStmt *>(m)->body);
						}
			}
		}
	};
	collect(program);
	auto flatList = [](const ParamSpec &p) { // the elements are values: a store into the copy cannot reach the caller's list
		if (!p.spec || p.spec->base != ValueType::LIST || p.spec->args.size() != 1 || !p.spec->args[0] || !p.spec->alts.empty())
			return false;
		const ValueType e = p.spec->args[0]->base;
		return e == ValueType::INT || e == ValueType::FLOAT || e == ValueType::BOOL || e == ValueType::FIXED;
	};
	// a function that returns nothing, calls nothing that could do something and changes only its own copies and locals has no effect at all: it reads the
	// parameter (`xs[i] = xs[j]`), but only to change it again
	auto changesOnlyCopies = [&](const FuncStmt *f, int firstChange) {
		static const std::unordered_set<string> pureCalls = {"length", "len", "abs", "min", "max", "sum", "round", "int", "float", "bool", "string", "str", "ord", "chr", "enumerate", "zip", "range"};
		std::unordered_set<string> own, fresh; // the names of this function; those that hold a list nobody else has
		for (const auto &p : f->params)
			if (p.mode != CopyMode::REF) {
				own.insert(p.name);
				if (flatList(p))
					fresh.insert(p.name);
			}
		bool ok = true;
		auto store = [&](Expr *t) {
			const bool element = t && t->type == ExprType::INDEX;
			if (element)
				t = static_cast<IndexExpr *>(t)->base;
			if (!t || t->type != ExprType::VAR || !(element ? fresh : own).count(static_cast<VarExpr *>(t)->name))
				ok = false;
		};
		sw::visitStmts(f->body, [&](Stmt *s) {
			switch (s->type) {
			case StmtType::IF: case StmtType::WHILE: case StmtType::EXPR: case StmtType::BREAK: case StmtType::SKIP: case StmtType::SWITCH: break;
			case StmtType::LET: {
				auto *l = static_cast<LetStmt *>(s);
				if (l->name.find('.') != string::npos)
					ok = false;
				own.insert(l->name);
				if (l->value && (l->value->type == ExprType::LIST || l->value->type == ExprType::COMPREHENSION))
					fresh.insert(l->name);
				break;
			}
			case StmtType::FOR_EACH: {
				auto *fe = static_cast<ForEachStmt *>(s);
				for (bool ref : fe->isRef)
					ok = ok && !ref;
				own.insert(fe->loopVars.begin(), fe->loopVars.end());
				break;
			}
			case StmtType::ASSIGN: store(static_cast<AssignStmt *>(s)->target); break;
			case StmtType::RETURN: ok = ok && !static_cast<ReturnStmt *>(s)->value; break;
			case StmtType::THROW: ok = ok && s->line < firstChange; break; // an argument that is checked first
			default: ok = false;
			}
		}, [&](Expr *e) {
			if (e->type == ExprType::CALL) {
				auto *c = static_cast<CallExpr *>(e);
				const bool error = c->name.size() > 5 && c->name.compare(c->name.size() - 5, 5, "Error") == 0 && c->line < firstChange; // `throw ValueError("empty")`, see THROW
				ok = ok && !c->callee && (error || pureCalls.count(c->name));
			} else if (e->type == ExprType::METHOD_CALL) {
				auto *m = static_cast<MethodCallExpr *>(e);
				const bool onName = m->object && m->object->type == ExprType::VAR;
				ok = ok && onName && (static_cast<VarExpr *>(m->object)->name == "Math" || (fresh.count(static_cast<VarExpr *>(m->object)->name) && mutators.count(m->method)));
			} else if (e->type == ExprType::INC_DEC)
				store(static_cast<IncDecExpr *>(e)->expr);
			else if (e->type == ExprType::OWNERSHIP || e->type == ExprType::LAMBDA)
				ok = false;
		});
		return ok;
	};
	for (const FuncStmt *f : funcs) {
		if (!f->ffiKey.empty() || f->name == "__construct__")
			continue;
		for (const auto &p : f->params) {
			if (p.name.empty() || p.mode == CopyMode::REF || p.isConst || p.isVariadic || p.isKwargs || p.defaultValue)
				continue;
			if (p.type != ValueType::NOTYPE && p.type != ValueType::LIST && p.type != ValueType::SET && p.type != ValueType::DICT && p.type != ValueType::VECTOR)
				continue;
			int total = 0, mut = 0, firstLine = 0, firstCol = 0;
			string firstHow;
			auto rootIs = [&](Expr *e) {
				while (e && e->type == ExprType::INDEX)
					e = static_cast<IndexExpr *>(e)->base;
				return e && e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == p.name;
			};
			auto note = [&](int line, int col, const string &how) {
				if (mut++ == 0) {
					firstLine = line;
					firstCol = col;
					firstHow = how;
				}
			};
			sw::visitStmts(f->body, [&](Stmt *s) {
				if (s->type == StmtType::EXPR) {
					Expr *e = static_cast<ExprStmt *>(s)->expr;
					if (e && e->type == ExprType::METHOD_CALL) {
						auto *m = static_cast<MethodCallExpr *>(e);
						if (m->object && m->object->type == ExprType::VAR && static_cast<VarExpr *>(m->object)->name == p.name && mutators.count(m->method) && !userMethodNames.count(m->method))
							note(m->line, m->col, "." + m->method + "()");
					}
				} else if (s->type == StmtType::ASSIGN) {
					auto *a = static_cast<AssignStmt *>(s);
					if (a->target && a->target->type == ExprType::INDEX && rootIs(a->target))
						note(a->target->line, a->target->col, "an element store");
				} else if (s->type == StmtType::DELETE) {
					auto *d = static_cast<DeleteStmt *>(s);
					if (d->target && d->target->type == ExprType::INDEX && rootIs(d->target))
						note(d->target->line, d->target->col, "delete");
				}
			}, [&](Expr *e) {
				if (e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == p.name)
					total++;
				else if (e->type == ExprType::LAMBDA)
					total += 1000; // a lambda may capture it: not judged
			});
			if (mut == 0 || (total != mut && (total >= 1000 || !flatList(p) || !changesOnlyCopies(f, firstLine))))
				continue;
			Diagnostic d;
			d.severity = Severity::Warning;
			d.kind = "dropped-mutation";
			d.title = "'" + p.name + "' is a copy: the change made with " + firstHow + " is lost when '" + f->name + "' returns";
			d.line = firstLine;
			d.col = firstCol;
			d.focus = p.name;
			d.label = "the caller's collection is not changed";
			d.helps.push_back("return it (`return " + p.name + "`) and use the result, take it by reference (`@" + p.name + "`), or keep it in a field");
			out.push_back(std::move(d));
		}
	}
}

const std::vector<std::string> &builtinMethodNames(const std::string &kind); // src/methods.cpp
// ---- W0051 bare-named-argument (D211): `f(a = 1)` for a user function, constructor or method names a parameter; the form is now `f(%a = 1)`.
// A built-in method keeps meaning a pair for the bare form, so a method call is judged only when the name is a method of a user class and no built-in method has it.
static void bareNamedArgLint(const std::vector<Stmt *> &program, std::vector<Diagnostic> &out) {
	std::unordered_set<string> userFuncs, userMethods;
	std::vector<const std::vector<Stmt *> *> bodies{&program}; // the statement lists to walk: the program and every function body (the walker does not enter them)
	std::function<void(const std::vector<Stmt *> &)> collect = [&](const std::vector<Stmt *> &ss) {
		for (Stmt *s : ss) {
			if (!s) continue;
			if (s->type == StmtType::FUNC) {
				auto *f = static_cast<FuncStmt *>(s);
				userFuncs.insert(f->name);
				bodies.push_back(&f->body);
				collect(f->body);
			} else if (s->type == StmtType::CLASS) {
				auto *c = static_cast<ClassStmt *>(s);
				userFuncs.insert(c->name);
				for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody})
					for (Stmt *m : *body)
						if (m && m->type == StmtType::FUNC) {
							userMethods.insert(static_cast<FuncStmt *>(m)->name);
							bodies.push_back(&static_cast<FuncStmt *>(m)->body);
							collect(static_cast<FuncStmt *>(m)->body);
						}
			}
		}
	};
	collect(program);
	std::unordered_set<string> builtinMethods;
	for (const string k : {"string", "list", "set", "tuple", "dict", "range", "int", "vector", "file", "bytes"})
		for (auto &n : builtinMethodNames(k)) builtinMethods.insert(n);
	auto check = [&](const std::vector<Expr *> &args, const string &callee) {
		for (Expr *a : args) {
			if (!a || a->type != ExprType::BINARY || static_cast<BinExpr *>(a)->op != TokenType::COLON || static_cast<BinExpr *>(a)->argForm != '=') continue;
			Expr *k = static_cast<BinExpr *>(a)->left;
			if (!k || k->type != ExprType::STRING) continue;
			const string &nm = static_cast<StringExpr *>(k)->val;
			Diagnostic d;
			d.severity = Severity::Warning;
			d.kind = "bare-named-argument";
			d.title = "'" + nm + " = ...' names a parameter of " + callee + ": write it `%" + nm + " = ...`";
			d.line = a->line;
			d.col = a->col;
			d.focus = nm;
			d.label = "a named argument starts with %";
			d.helps.push_back("`" + callee.substr(1, callee.size() - 2) + "(%" + nm + " = ...)`; `ymm fix` rewrites it");
			d.fixes.push_back(Fix{a->line, a->col, nm, "%" + nm, "write the named argument with %"});
			out.push_back(std::move(d));
		}
	};
	for (auto *body : bodies)
		sw::visitStmts(*body, [](Stmt *) {}, [&](Expr *e) {
			if (e->type == ExprType::CALL) {
				auto *c = static_cast<CallExpr *>(e);
				if (!c->callee && userFuncs.count(c->name)) check(c->args, "'" + c->name + "'");
			} else if (e->type == ExprType::METHOD_CALL) {
				auto *m = static_cast<MethodCallExpr *>(e);
				if (userMethods.count(m->method) && !builtinMethods.count(m->method)) check(m->args, "'" + m->method + "'");
			}
		});
}


// ---- W0053 hidden-overload: a subclass defines a method that has several overloads in a parent; the parent's overloads it does not redefine are no longer reachable through the subclass
static void hiddenOverloadLint(const std::vector<Stmt *> &program, std::vector<Diagnostic> &out) {
	std::unordered_map<string, ClassStmt *> classes;
	for (Stmt *s : program)
		if (s && s->type == StmtType::CLASS)
			classes[static_cast<ClassStmt *>(s)->name] = static_cast<ClassStmt *>(s);
	auto methodsOf = [](ClassStmt *c) {
		std::vector<FuncStmt *> fs;
		for (auto *body : {&c->publicBody, &c->protectedBody, &c->privateBody})
			for (Stmt *s : *body)
				if (s && s->type == StmtType::FUNC) fs.push_back(static_cast<FuncStmt *>(s));
		return fs;
	};
	auto sig = [](const FuncStmt *f) {
		string k;
		for (auto &p : f->params)
			k += string(p.isVariadic ? "*" : "") + (p.isKwargs ? "**" : "") + ":" + std::to_string((int)p.type) + (p.spec ? p.spec->str() : string()) + ",";
		return k;
	};
	auto shown = [](const FuncStmt *f) {
		string t = f->name + "(";
		for (size_t i = 0; i < f->params.size(); i++) {
			auto &p = f->params[i];
			t += (i ? ", " : "") + string(p.isVariadic ? "*" : "") + (p.isKwargs ? "**" : "") + p.name;
			if (p.written) { string ty = p.spec ? p.spec->str() : string(typeName(p.type)); t += ": " + (ty == "string" ? string("str") : ty); }
		}
		return t + ")";
	};
	for (auto &kv : classes) {
		ClassStmt *c = kv.second;
		if (c->parents.empty()) continue;
		std::map<string, std::vector<FuncStmt *>> own; // sorted by name: a stable order of reports
		for (FuncStmt *f : methodsOf(c))
			own[f->name].push_back(f);
		for (auto &m : own) {
			if (m.first == "__construct__" || m.first == "__destruct__") continue;
			std::vector<FuncStmt *> inherited; // every overload of the name in the ancestors, nearest first
			std::unordered_set<string> seenSig, visited;
			std::vector<string> todo(c->parents.begin(), c->parents.end());
			for (size_t i = 0; i < todo.size(); i++) {
				auto it = classes.find(todo[i]);
				if (it == classes.end() || !visited.insert(todo[i]).second) continue;
				for (FuncStmt *f : methodsOf(it->second))
					if (f->name == m.first && seenSig.insert(sig(f)).second) inherited.push_back(f);
				for (auto &p : it->second->parents) todo.push_back(p);
			}
			if (inherited.size() < 2) continue;
			std::unordered_set<string> mine;
			for (FuncStmt *f : m.second) mine.insert(sig(f));
			string hidden;
			int n = 0;
			for (FuncStmt *f : inherited)
				if (!mine.count(sig(f))) hidden += (n++ ? ", " : "") + shown(f);
			if (!n) continue;
			FuncStmt *at = m.second[0];
			Diagnostic d;
			d.severity = Severity::Warning;
			d.kind = "hidden-overload";
			d.title = "'" + c->name + "." + m.first + "' hides " + (n == 1 ? "an overload" : "overloads") + " of the parent class: " + hidden;
			d.line = at->line;
			d.col = at->col;
			d.focus = m.first;
			d.label = "the parent's other overloads cannot be called on a " + c->name;
			d.helps.push_back("define " + string(n == 1 ? "it" : "them") + " in '" + c->name + "' too (call the parent's with super()), or give the new method another name");
			out.push_back(std::move(d));
		}
	}
}

std::vector<Diagnostic> lintProgram(const std::vector<Stmt *> &program, const std::vector<string> &knownNames) {
	Linter l;
	l.builtins.insert(knownNames.begin(), knownNames.end());
	l.typed = fileTypesTrusted(program, knownNames);
	// top-level names exist before any code runs (functions may call ones defined further down)
	for (Stmt *s : program) {
		if (!s)
			continue;
		if (s->type == StmtType::FUNC) {
			l.globals.insert(static_cast<FuncStmt *>(s)->name);
			l.topFuncs[static_cast<FuncStmt *>(s)->name].push_back(static_cast<FuncStmt *>(s));
		} else if (s->type == StmtType::LET) {
			l.globals.insert(static_cast<LetStmt *>(s)->name);
			if (static_cast<LetStmt *>(s)->isConst)
				l.constGlobals.insert(static_cast<LetStmt *>(s)->name);
		}
		else if (s->type == StmtType::MULTI_LET) {
			auto *ml = static_cast<MultiLetStmt *>(s);
			for (size_t k = 0; k < ml->names.size(); k++) {
				l.globals.insert(ml->names[k]);
				if (ml->isConsts[k])
					l.constGlobals.insert(ml->names[k]);
			}
		} else if (s->type == StmtType::CLASS) {
			auto c = static_cast<ClassStmt *>(s);
			l.globals.insert(c->name);
			l.topClasses.insert(c->name);
			l.topFuncs.erase(c->name);
			if (!c->parents.empty())
				l.classParent[c->name] = c->parents;
			for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody})
				for (auto *st : *body)
					if (st && st->type == StmtType::FUNC && static_cast<FuncStmt *>(st)->name == "__construct__")
						l.classCtor.insert(c->name);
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
			static const std::unordered_set<string> pureModules = {"Math", "Random", "Time", "System", "Os", "Regex", "Serial", "FileStream", "Vector", "Json", "Hash", "Encoding", "Csv", "Itertools", "Collections"};
			bool stdEmbedded = im->libName.find("ymm-std-") != string::npos; // injected by `Collections.Deque` and the like (std_ymm.cpp): whole files, names may stay unused
			bool fileNames = !stdEmbedded && !im->symbols.empty() && im->libName.size() > 4 && im->libName.compare(im->libName.size() - 4, 4, ".ymm") == 0; // `import f from "x.ymm"`: the names are the point
			if (pureModules.count(im->libName) || fileNames) { // other modules may be imported for what loading them does
				bool star = false;
				for (auto &sym : im->symbols)
					star = star || sym == "*";
				if (im->symbols.empty())
					l.importUse[lib] = {s->line, s->col};
				else if (!star)
					for (auto &sym : im->symbols)
						l.importUse[sym] = {s->line, s->col};
			}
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
	ConstLint(l.builtins, l.out).run(program);
	ffiRawPointerLint(program, l.out);
	droppedMutationLint(program, l.out);
	bareNamedArgLint(program, l.out);
	hiddenOverloadLint(program, l.out);
	for (auto &kv : l.importUse)
		if (!kv.second.used && !l.dynamicNames && !gTypeNames.count(kv.first))
			l.warn("unused-import", "'" + kv.first + "' is imported but never used", kv.second.line, kv.second.col,
				"remove the import, or use the name", "", kv.first);
	return l.out;
}
