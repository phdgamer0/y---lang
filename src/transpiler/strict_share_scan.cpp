// N5 (D202): which strict programs would the old native backend run with other output than the VM?
// The VM shares lists, dicts, sets and objects where a program puts one into another (an element, a field, a `?:` / `and` / `or` result, a method result);
// the old backend copies. `strictVmShares` scans a checked program (every Expr has `sty`) for those routes. It runs only when the strict backend refused the
// program: the old backend may then build only a program with no such route.
#include "ylang/strict_emit.hpp"
#include "ylang/strict_types.hpp"
#include "../strict_walk.hpp"
#include <functional>
#include <set>

namespace {

bool isCont(TypeP t) {
	if (!t) return false;
	switch (t->k) {
	case TK::List: case TK::Set: case TK::Dict: case TK::Vector: return true;
	case TK::Tuple: case TK::Union:
		for (auto *a : t->args)
			if (isCont(a)) return true;
		return false;
	default: return false;
	}
}
// a value the VM's copy of a container shares with the original: a container or an object
bool isInner(TypeP t) {
	if (!t) return false;
	if (t->k == TK::Class) return true;
	if (t->k == TK::Union)
		for (auto *a : t->args)
			if (isInner(a)) return true;
	return isCont(t);
}
// a container whose elements are containers or objects: the VM's copy of it shares the inner ones (the old backend copies them)
bool nested(TypeP t) {
	if (!t) return false;
	switch (t->k) {
	case TK::List: case TK::Set: case TK::Vector: return t->args.size() == 1 && isInner(t->args[0]);
	case TK::Dict: return t->args.size() == 2 && isInner(t->args[1]);
	case TK::Tuple: case TK::Union:
		for (auto *a : t->args)
			if (nested(a)) return true;
		return false;
	default: return false;
	}
}
bool isMutator(const std::string &m) {
	static const std::set<std::string> s = {"append", "insert", "add", "remove", "pop", "clear", "extend", "sort", "reverse", "push", "update", "discard", "set", "add_all", "remove_all", "resize", "fill", "setdefault", "popitem", "shuffle", "swap", "rotate", "truncate"};
	return s.count(m) > 0;
}
// the methods that put their argument itself into the receiver (`extend`, `update` and `add_all` put its elements)
bool stores(const std::string &m) {
	static const std::set<std::string> s = {"append", "insert", "add", "push", "set", "setdefault", "put"};
	return s.count(m) > 0;
}
// built-in methods that hand out a value the receiver holds (the others build a new one)
bool handsOut(const std::string &m) {
	static const std::set<std::string> s = {"get", "pop", "setdefault", "popitem", "at", "first", "last", "front", "back", "top", "peek", "min", "max", "find", "value", "values_at"};
	return s.count(m) > 0;
}
// user methods that hand out something they hold: a `return` of a field (or of a `?:` / and / or / call of one)
std::set<const FuncStmt *> gHandout;
bool strong(Expr *e); // a value that comes from a field or a method that hands one out
bool strong(Expr *e) {
	if (!e) return false;
	switch (e->type) {
	case ExprType::GET: return true;
	case ExprType::METHOD_CALL: {
		auto *m = static_cast<MethodCallExpr *>(e);
		if (m->res && m->res->kind == Resolved::Method) return m->res->decl && gHandout.count(m->res->decl);
		if (m->res && (m->res->kind == Resolved::BuiltinMethod || m->res->kind == Resolved::ModuleFunction)) return handsOut(m->method) && m->object && strong(m->object);
		return false;
	}
	case ExprType::CALL: {
		auto *c = static_cast<CallExpr *>(e);
		if (c->callee || (e->res && e->res->kind == Resolved::FunctionValue)) return true; // a closure hands out what it captured
		return e->res && e->res->kind == Resolved::UserFunction && e->res->decl && gHandout.count(e->res->decl);
	}
	case ExprType::INDEX: return strong(static_cast<IndexExpr *>(e)->base);
	case ExprType::TERNARY: return strong(static_cast<TernaryExpr *>(e)->trueBranch) || strong(static_cast<TernaryExpr *>(e)->falseBranch);
	case ExprType::BINARY: {
		auto *b = static_cast<BinExpr *>(e);
		return (b->op == TokenType::AND || b->op == TokenType::OR) && !b->bar && (strong(b->left) || strong(b->right));
	}
	default: return false;
	}
}
// a name or an element: shared by the VM, copied by the old backend, which gets it right unless the value lands in a field
bool weak(Expr *e) {
	if (!e) return false;
	switch (e->type) {
	case ExprType::VAR: case ExprType::INDEX: return true;
	case ExprType::TERNARY: return weak(static_cast<TernaryExpr *>(e)->trueBranch) || weak(static_cast<TernaryExpr *>(e)->falseBranch);
	case ExprType::BINARY: {
		auto *b = static_cast<BinExpr *>(e);
		return (b->op == TokenType::AND || b->op == TokenType::OR) && !b->bar && (weak(b->left) || weak(b->right));
	}
	default: return false;
	}
}
bool nestedCopyOf(Expr *e) { return e && nested(e->sty) && (strong(e) || weak(e)); } // a nested container held by a name, element, field or method result: copying it shares the inner ones
bool sharedValue(Expr *e) { return e && isCont(e->sty) && strong(e); }
bool sharedIntoField(Expr *e) { return e && isCont(e->sty) && (strong(e) || weak(e)); }

// the user functions and methods whose `return` hands out a field or another handing-out call
void collectHandouts(const std::vector<Stmt *> &prog) {
	std::vector<FuncStmt *> fns;
	std::function<void(const std::vector<Stmt *> &)> body = [&](const std::vector<Stmt *> &b) {
		for (Stmt *s : b) {
			if (!s) continue;
			if (s->type == StmtType::FUNC) fns.push_back(static_cast<FuncStmt *>(s));
			else if (s->type == StmtType::CLASS) { auto *c = static_cast<ClassStmt *>(s); for (auto *b2 : {&c->publicBody, &c->privateBody, &c->protectedBody}) body(*b2); }
		}
	};
	body(prog);
	for (int round = 0; round < 3; round++)
		for (FuncStmt *f : fns) {
			if (gHandout.count(f)) continue;
			std::function<void(const std::vector<Stmt *> &)> walk = [&](const std::vector<Stmt *> &b) {
				for (Stmt *s : b) {
					if (!s || gHandout.count(f)) continue;
					switch (s->type) {
					case StmtType::RETURN: { auto *r = static_cast<ReturnStmt *>(s); if (r->value && isCont(r->value->sty) && strong(r->value)) gHandout.insert(f); break; }
					case StmtType::IF: { auto *i = static_cast<IfStmt *>(s); walk(i->body); for (auto &el : i->elifs) walk(el.second); walk(i->elseBody); break; }
					case StmtType::WHILE: walk(static_cast<WhileStmt *>(s)->body); break;
					case StmtType::DO_WHILE: walk(static_cast<DoWhileStmt *>(s)->body); break;
					case StmtType::FOR: walk(static_cast<ForStmt *>(s)->body); break;
					case StmtType::FOR_EACH: walk(static_cast<ForEachStmt *>(s)->body); break;
					case StmtType::TRY: { auto *t = static_cast<TryStmt *>(s); walk(t->tryBlock); for (auto &c : t->catches) walk(c.body); walk(t->elseBlock); walk(t->finallyBlock); break; }
					default: break;
					}
				}
			};
			walk(f->body);
		}
}

struct Scan {
	std::function<void(const std::string &, Expr *)> hit;
	bool inMethod = false;
	FuncStmt *curFn = nullptr;
	std::string cls;
	// strings: the VM stores the very string cell of a name, an element or a field, so an in-place change on either side shows on the other; the old backend copies the string
	void sstore(Expr *e) {
		if (e && e->sty && e->sty->k == TK::Str && (strong(e) || weak(e))) hit("sstore", e);
	}
	void store(Expr *e, const char *where) {
		sstore(e);
		if (sharedValue(e)) hit(where, e);
		if (nestedCopyOf(e)) hit("ncopy", e);
	}
	void copySite(Expr *e) {
		if (nestedCopyOf(e)) hit("ncopy", e);
	}
	std::set<const Expr *> soleHolder; // names stored in a field that nothing else holds: a copy equals the shared value
	void storeField(Expr *e, const char *where) {
		sstore(e);
		if (sharedIntoField(e) && !soleHolder.count(e)) hit(where, e);
	}
	void findSoleHolders(const std::vector<Stmt *> &b);
	void expr(Expr *e) {
		if (!e) return;
		switch (e->type) {
		case ExprType::LIST: for (auto *x : static_cast<ListExpr *>(e)->elements) store(x, "a list, dict or set that a field holds or a method hands out is put into a list literal (the VM shares it)"); break;
		case ExprType::SET: for (auto *x : static_cast<SetExpr *>(e)->elements) store(x, "a list, dict or set that a field holds or a method hands out is put into a set literal (the VM shares it)"); break;
		case ExprType::TUPLE: for (auto *x : static_cast<TupleExpr *>(e)->elements) store(x, "a list, dict or set that a field holds or a method hands out is put into a tuple (the VM shares it)"); break;
		case ExprType::DICT: for (auto &kv : static_cast<DictExpr *>(e)->items) store(kv.second, "a list, dict or set that a field holds or a method hands out is put into a dict literal (the VM shares it)"); break;
		case ExprType::METHOD_CALL: {
			auto *m = static_cast<MethodCallExpr *>(e);
			if (stores(m->method) && m->object && isCont(m->object->sty))
				for (auto *a : m->args) store(a, "a list, dict or set that a field holds or a method hands out is put into a collection by a method call (the VM shares it)");
			if (m->res && m->res->kind == Resolved::Method)
				for (auto *a : m->args) copySite(a);
			if (strInPlaceMethod(m->method) && m->object && m->object->sty && m->object->sty->k == TK::Str && (m->object->type == ExprType::VAR || m->object->type == ExprType::INDEX || m->object->type == ExprType::GET)) hit("schg", e); // `s.upper()` on a name, an element or a field (not on a temporary)
			if (m->object && m->object->type == ExprType::INDEX && ((isMutator(m->method) && isCont(m->object->sty)) || (m->object->sty && m->object->sty->k == TK::Class))) hit("elem", e);
			break;
		}
		case ExprType::TERNARY: {
			auto *t = static_cast<TernaryExpr *>(e);
			if (isCont(e->sty) && strong(e)) hit("a list, dict or set that a field holds or a method hands out is chosen by `if ... else` (the VM yields the value itself)", e);
			(void)t;
			break;
		}
		case ExprType::BINARY: {
			auto *b = static_cast<BinExpr *>(e);
			if ((b->op == TokenType::AND || b->op == TokenType::OR) && !b->bar && isCont(e->sty) && strong(e)) hit("a list, dict or set that a field holds or a method hands out is the operand that `and` / `or` yields (the VM yields the value itself)", e);
			break;
		}
		case ExprType::LAMBDA: {
			auto *l = static_cast<LambdaExpr *>(e);
			for (Stmt *st : l->body)
				sw::visitStmt(st, [](Stmt *) {}, [&](Expr *x) { if (x->type == ExprType::VAR && nested(x->sty)) hit("ncopy", e); });
			scanBody(l->body);
			break;
		}
		case ExprType::CALL: {
			if (e->res && e->res->kind == Resolved::UserFunction) // a built-in does not copy its argument
				for (auto *a : static_cast<CallExpr *>(e)->args) copySite(a);
			break;
		}
		default: break;
		}
	}
	void scanBody(const std::vector<Stmt *> &b);
	void stmt(Stmt *s);
};

void walkE(Expr *e, Scan &sc) {
	if (!e) return;
	sc.expr(e);
	switch (e->type) {
	case ExprType::BINARY: walkE(static_cast<BinExpr *>(e)->left, sc); walkE(static_cast<BinExpr *>(e)->right, sc); break;
	case ExprType::CALL: { auto *c = static_cast<CallExpr *>(e); walkE(c->callee, sc); for (auto *a : c->args) walkE(a, sc); break; }
	case ExprType::METHOD_CALL: { auto *m = static_cast<MethodCallExpr *>(e); walkE(m->object, sc); for (auto *a : m->args) walkE(a, sc); break; }
	case ExprType::INDEX: walkE(static_cast<IndexExpr *>(e)->base, sc); walkE(static_cast<IndexExpr *>(e)->index, sc); break;
	case ExprType::TERNARY: { auto *t = static_cast<TernaryExpr *>(e); walkE(t->condition, sc); walkE(t->trueBranch, sc); walkE(t->falseBranch, sc); break; }
	case ExprType::LIST: for (auto *p : static_cast<ListExpr *>(e)->elements) walkE(p, sc); break;
	case ExprType::SET: for (auto *p : static_cast<SetExpr *>(e)->elements) walkE(p, sc); break;
	case ExprType::TUPLE: for (auto *p : static_cast<TupleExpr *>(e)->elements) walkE(p, sc); break;
	case ExprType::DICT: for (auto &kv : static_cast<DictExpr *>(e)->items) { walkE(kv.first, sc); walkE(kv.second, sc); } break;
	case ExprType::OWNERSHIP: walkE(static_cast<OwnershipExpr *>(e)->expr, sc); break;
	case ExprType::COMPREHENSION: {
		auto *c = static_cast<CompExpr *>(e);
		walkE(c->expression, sc); walkE(c->iterable, sc); walkE(c->filter, sc);
		for (auto &cl : c->rest) { walkE(cl.iterable, sc); walkE(cl.cond, sc); }
		break;
	}
	case ExprType::GET: walkE(static_cast<GetExpr *>(e)->object, sc); break;
	case ExprType::FSTRING: for (auto *p : static_cast<FStringExpr *>(e)->parts) walkE(p, sc); break;
	default: break;
	}
}

// `let kept: list[str] = []`, filled by `kept.append(..)` statements, then `self.names = kept` in the same block as its last mention
void Scan::findSoleHolders(const std::vector<Stmt *> &b) {
	for (size_t i = 0; i < b.size(); i++) {
		if (!b[i] || b[i]->type != StmtType::LET) continue;
		auto *l = static_cast<LetStmt *>(b[i]);
		if (l->isConst || !l->value || !isCont(l->sty) || nested(l->sty)) continue;
		if (l->value->type != ExprType::LIST && l->value->type != ExprType::SET && l->value->type != ExprType::DICT && l->value->type != ExprType::COMPREHENSION) continue;
		auto isName = [&](Expr *e) { return e && e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == l->name; };
		const Expr *stored = nullptr;
		int mentions = 0, harmless = 0;
		bool opaque = false; // the walk does not enter lambdas and nested functions, which may capture the name
		for (size_t j = i + 1; j < b.size() && !opaque; j++) {
			int before = mentions;
			sw::visitStmt(b[j], [&](Stmt *s) {
				if (s->type == StmtType::FUNC || s->type == StmtType::CLASS) opaque = true;
				if (s->type != StmtType::EXPR) return;
				Expr *e = static_cast<ExprStmt *>(s)->expr;
				if (e && e->type == ExprType::METHOD_CALL && isName(static_cast<MethodCallExpr *>(e)->object)) harmless++; // its result is dropped
			}, [&](Expr *e) {
				if (e->type == ExprType::LAMBDA || e->type == ExprType::SPREAD) opaque = true;
				if (isName(e)) mentions++;
				if (e->type == ExprType::INDEX && isName(static_cast<IndexExpr *>(e)->base)) harmless++;
			});
			if (stored && mentions != before) { stored = nullptr; break; } // used after the store
			if (b[j] && b[j]->type == StmtType::ASSIGN) {
				auto *a = static_cast<AssignStmt *>(b[j]);
				if (a->op == TokenType::ASSIGN && a->target && a->target->type == ExprType::GET && isName(a->value)) { stored = a->value; harmless++; }
			}
		}
		if (stored && !opaque && mentions == harmless) soleHolder.insert(stored);
	}
}

void Scan::scanBody(const std::vector<Stmt *> &b) {
	findSoleHolders(b);
	for (Stmt *s : b) stmt(s);
}

void Scan::stmt(Stmt *s) {
	if (!s) return;
	auto E = [&](Expr *e) { walkE(e, *this); };
	switch (s->type) {
	case StmtType::LET: {
		auto *l = static_cast<LetStmt *>(s);
		copySite(l->value);
		if (l->name.compare(0, 5, "self.") == 0) storeField(l->value, "a list, dict or set that a name, an element, a field or a method holds is stored in a field (the VM shares it)");
		E(l->value);
		break;
	}
	case StmtType::MULTI_LET: for (auto *v : static_cast<MultiLetStmt *>(s)->values) E(v); break;
	case StmtType::ASSIGN: {
		auto *a = static_cast<AssignStmt *>(s);
		if (a->op == TokenType::ASSIGN && a->target && a->target->type == ExprType::GET) storeField(a->value, "a list, dict or set that a name, an element, a field or a method holds is assigned to a field (the VM shares it)");
		if (a->op == TokenType::ASSIGN && a->target && a->target->type == ExprType::INDEX) store(a->value, "a list, dict or set that a field holds or a method hands out is assigned to an element (the VM shares it)");
		if (a->target && a->target->type == ExprType::INDEX && static_cast<IndexExpr *>(a->target)->base && static_cast<IndexExpr *>(a->target)->base->sty && static_cast<IndexExpr *>(a->target)->base->sty->k == TK::Str) hit("schg", a->target); // `s[i] = c`
		if (a->target && a->target->type == ExprType::INDEX && static_cast<IndexExpr *>(a->target)->base && static_cast<IndexExpr *>(a->target)->base->type == ExprType::INDEX) hit("elem", a->target);
		for (Expr *t = a->target; t && t->type == ExprType::GET; t = static_cast<GetExpr *>(t)->object) // `xs[i].n = v`: a field of an element
			if (static_cast<GetExpr *>(t)->object && static_cast<GetExpr *>(t)->object->type == ExprType::INDEX) { hit("elem", a->target); break; }
		copySite(a->value);
		E(a->target); E(a->value);
		break;
	}
	case StmtType::MULTI_ASSIGN: for (auto *v : static_cast<MultiAssignStmt *>(s)->values) E(v); break;
	case StmtType::RETURN: {
		auto *r = static_cast<ReturnStmt *>(s);
		copySite(r->value);
		if (curFn && r->value && r->value->type == ExprType::VAR && isCont(r->value->sty))
			for (auto &pr : curFn->params)
				if (pr.isConst && pr.name == static_cast<VarExpr *>(r->value)->name) hit("a function returns its const list, dict or set parameter (the VM returns a copy, the old backend the argument itself)", r->value);
		E(r->value);
		break;
	}
	case StmtType::EXPR: E(static_cast<ExprStmt *>(s)->expr); break;
	case StmtType::IF: {
		auto *i = static_cast<IfStmt *>(s);
		E(i->condition); scanBody(i->body);
		for (auto &el : i->elifs) { E(el.first); scanBody(el.second); }
		scanBody(i->elseBody);
		break;
	}
	case StmtType::WHILE: E(static_cast<WhileStmt *>(s)->condition); scanBody(static_cast<WhileStmt *>(s)->body); break;
	case StmtType::DO_WHILE: E(static_cast<DoWhileStmt *>(s)->condition); scanBody(static_cast<DoWhileStmt *>(s)->body); break;
	case StmtType::FOR: { auto *f = static_cast<ForStmt *>(s); scanBody(f->inits); E(f->condition); scanBody(f->steps); scanBody(f->body); break; }
	case StmtType::FOR_EACH: {
		auto *f = static_cast<ForEachStmt *>(s);
		for (auto *c : f->collections) E(c);
		for (size_t i = 0; i < f->isRef.size(); i++)
			if (f->isRef[i] && !f->collections.empty()) hit("elem", f->collections[0]);
		scanBody(f->body);
		break;
	}
	case StmtType::TRY: {
		auto *t = static_cast<TryStmt *>(s);
		scanBody(t->tryBlock);
		for (auto &c : t->catches) scanBody(c.body);
		scanBody(t->elseBlock); scanBody(t->finallyBlock);
		break;
	}
	case StmtType::SWITCH: {
		auto *w = static_cast<SwitchStmt *>(s);
		E(w->target);
		for (auto &c : w->cases) scanBody(c.body);
		scanBody(w->defaultBody);
		break;
	}
	case StmtType::FUNC: { FuncStmt *was = curFn; curFn = static_cast<FuncStmt *>(s); scanBody(curFn->body); curFn = was; break; }
	case StmtType::CLASS: {
		auto *c = static_cast<ClassStmt *>(s);
		bool was = inMethod;
		inMethod = true;
		for (auto *body : {&c->publicBody, &c->privateBody, &c->protectedBody}) scanBody(*body);
		inMethod = was;
		break;
	}
	default: break;
	}
}

// nested container types anywhere in the program: a `let`, a parameter, a field or an expression
bool anyNested(const std::vector<Stmt *> &prog, int &line, int &col) {
	bool found = false;
	std::function<void(Expr *)> ex = [&](Expr *e) {
		if (!e || found) return;
		if (nested(e->sty)) { found = true; line = e->line; col = e->col; return; }
		switch (e->type) {
		case ExprType::BINARY: ex(static_cast<BinExpr *>(e)->left); ex(static_cast<BinExpr *>(e)->right); break;
		case ExprType::CALL: { auto *c = static_cast<CallExpr *>(e); for (auto *a : c->args) ex(a); break; }
		case ExprType::METHOD_CALL: { auto *m = static_cast<MethodCallExpr *>(e); ex(m->object); for (auto *a : m->args) ex(a); break; }
		case ExprType::INDEX: ex(static_cast<IndexExpr *>(e)->base); break;
		case ExprType::LIST: for (auto *p : static_cast<ListExpr *>(e)->elements) ex(p); break;
		case ExprType::GET: ex(static_cast<GetExpr *>(e)->object); break;
		default: break;
		}
	};
	std::function<void(const std::vector<Stmt *> &)> body = [&](const std::vector<Stmt *> &b) {
		for (Stmt *s : b) {
			if (!s || found) continue;
			switch (s->type) {
			case StmtType::LET: { auto *l = static_cast<LetStmt *>(s); if (nested(l->sty)) { found = true; line = l->line; col = l->col; } ex(l->value); break; }
			case StmtType::FUNC: {
				auto *f = static_cast<FuncStmt *>(s);
				for (auto &p : f->params) if (nested(p.sty)) { found = true; line = p.line; col = p.col; }
				body(f->body);
				break;
			}
			case StmtType::CLASS: { auto *c = static_cast<ClassStmt *>(s); for (auto *b2 : {&c->publicBody, &c->privateBody, &c->protectedBody}) body(*b2); break; }
			case StmtType::IF: { auto *i = static_cast<IfStmt *>(s); body(i->body); for (auto &el : i->elifs) body(el.second); body(i->elseBody); break; }
			case StmtType::WHILE: body(static_cast<WhileStmt *>(s)->body); break;
			case StmtType::DO_WHILE: body(static_cast<DoWhileStmt *>(s)->body); break;
			case StmtType::FOR: body(static_cast<ForStmt *>(s)->body); break;
			case StmtType::FOR_EACH: body(static_cast<ForEachStmt *>(s)->body); break;
			case StmtType::TRY: { auto *t = static_cast<TryStmt *>(s); body(t->tryBlock); for (auto &c : t->catches) body(c.body); body(t->elseBlock); body(t->finallyBlock); break; }
			case StmtType::EXPR: ex(static_cast<ExprStmt *>(s)->expr); break;
			case StmtType::ASSIGN: ex(static_cast<AssignStmt *>(s)->value); break;
			default: break;
			}
		}
	};
	body(prog);
	return found;
}

} // namespace

// true: the program has a sharing route the old backend gets wrong; `what` names it, line / col its first place
bool strictVmShares(const std::vector<Stmt *> &program, std::string &what, int &line, int &col) {
	struct Hit { std::string kind; int line, col; };
	std::vector<Hit> hits;
	gHandout.clear();
	collectHandouts(program);
	Scan sc;
	sc.hit = [&](const std::string &k, Expr *e) { hits.push_back({k, e->line, e->col}); };
	sc.scanBody(program);
	int nl = 0, nc = 0;
	bool nest = anyNested(program, nl, nc);
	if (std::getenv("YMM_SHARE_SCAN")) {
		for (auto &h : hits) std::fprintf(stderr, "share-scan: %s at %d:%d\n", h.kind.c_str(), h.line, h.col);
		if (nest) std::fprintf(stderr, "share-scan: nested container type at %d:%d\n", nl, nc);
	}
	const Hit *el = nullptr, *ncp = nullptr, *sst = nullptr, *sch = nullptr;
	for (auto &h : hits) {
		if (h.kind == "sstore") { if (!sst) sst = &h; continue; }
		if (h.kind == "schg") { if (!sch) sch = &h; continue; }
		if (h.kind == "elem") { if (!el) el = &h; continue; }
		if (h.kind == "ncopy") { if (!ncp) ncp = &h; continue; }
		if (h.kind == "capture") continue;
		what = h.kind; line = h.line; col = h.col; return true;
	}
	if (sst && sch) { what = "a string that a name, an element or a field holds is stored in a field, list, dict or set (the VM shares the string cell) and a string is changed in place at line " + std::to_string(sch->line); line = sst->line; col = sst->col; return true; }
	if (ncp && el) { what = "a list, dict or set that holds lists, dicts or sets is copied here (the VM's copy shares the inner ones) and one inner value is changed in place at line " + std::to_string(el->line); line = ncp->line; col = ncp->col; return true; }
	return false;
}
