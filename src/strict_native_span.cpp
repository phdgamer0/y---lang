// Strict native container types (D187): span[T], the checker side. A span is a parameter-only view of a list or a stack_array (docs/native-types.md).
#include "strict_internal.hpp"
#include "strict_walk.hpp"
#include <functional>

bool strictIsResizingMethod(const std::string &n);

// ---- methods in the callee
TypeP StrictTc::spanMethod(MethodCallExpr *m, TypeP recv) {
	for (auto *a : m->args) expr(a);
	if (m->method == "to_list" && m->args.empty()) {
		m->res = newRes(Resolved::BuiltinMethod, "to_list", "stack_array");
		return tList(recv->args[0]);
	}
	if (strictIsResizingMethod(m->method))
		err("span-resize", "a span cannot change the length of the list it views: it has no '" + m->method + "'", m->line, m->col, m->method, "fixed length");
	else
		err("native-operation", "a span has to_list(), and element reads and writes by index; '" + m->method + "' is not a method of it", m->line, m->col, m->method, "no such method");
	return tInvalid();
}

// ---- the resize-free rule (design 6.4). A function with a span parameter must not, directly or through the functions it calls, resize a list it did
// not create: `delete xs[i]`, append and the other resizing methods, an assignment of a whole list to a name it does not own, a slice assignment.
// A call through a function value counts as resizing (the checker cannot see the target).
void StrictTc::spanResizeCheck(const std::vector<Stmt *> &prog) {
	std::vector<FuncStmt *> fns;
	std::function<void(const std::vector<Stmt *> &)> gather = [&](const std::vector<Stmt *> &ss) {
		for (Stmt *s : ss) {
			if (!s) continue;
			if (s->type == StmtType::FUNC) fns.push_back(static_cast<FuncStmt *>(s));
			else if (s->type == StmtType::CLASS) {
				auto *c = static_cast<ClassStmt *>(s);
				gather(c->publicBody);
				gather(c->privateBody);
				gather(c->protectedBody);
			}
		}
	};
	gather(prog);
	bool any = false;
	for (FuncStmt *f : fns)
		for (auto &p : f->params)
			if (p.sty && isSpan(p.sty)) any = true;
	if (!any) return;
	struct Info {
		std::string direct;
		std::vector<const FuncStmt *> calls;
		bool unknown = false;
	};
	std::map<const FuncStmt *, Info> info;
	for (FuncStmt *f : fns) {
		Info &in = info[f];
		std::set<std::string> owned;
		auto root = [&](Expr *e) -> std::string {
			while (e) {
				if (e->type == ExprType::INDEX) e = static_cast<IndexExpr *>(e)->base;
				else if (e->type == ExprType::GET) e = static_cast<GetExpr *>(e)->object;
				else break;
			}
			return e && e->type == ExprType::VAR ? static_cast<VarExpr *>(e)->name : "";
		};
		auto foreign = [&](Expr *e) {
			std::string r = root(e);
			return r.empty() || !owned.count(r);
		};
		auto note = [&](const std::string &what, int line) {
			if (in.direct.empty()) in.direct = what + " at line " + std::to_string(line);
		};
		auto isPlainList = [](TypeP t) { return t && t->k == TK::List && t->name.empty(); };
		sw::visitStmts(f->body, [&](Stmt *s) {
			if (s->type == StmtType::LET) {
				auto *l = static_cast<LetStmt *>(s);
				bool byRef = l->value && l->value->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(l->value)->mode == CopyMode::REF;
				if (!byRef && !l->asNarrow) owned.insert(l->name);
			} else if (s->type == StmtType::MULTI_LET) {
				for (auto &n : static_cast<MultiLetStmt *>(s)->names) owned.insert(n);
			} else if (s->type == StmtType::DELETE) {
				Expr *t = static_cast<DeleteStmt *>(s)->target;
				if (t && t->type == ExprType::INDEX && isPlainList(static_cast<IndexExpr *>(t)->base->sty) && foreign(t)) note("`delete`", s->line);
			} else if (s->type == StmtType::ASSIGN) {
				auto *a = static_cast<AssignStmt *>(s);
				if (a->target && a->target->type == ExprType::VAR && isPlainList(a->target->sty) && foreign(a->target)) note("an assignment to the list '" + static_cast<VarExpr *>(a->target)->name + "'", s->line);
				else if (a->target && a->target->type == ExprType::INDEX && static_cast<IndexExpr *>(a->target)->index && static_cast<IndexExpr *>(a->target)->index->type == ExprType::SLICE && foreign(a->target)) note("a slice assignment", s->line);
			}
		}, [&](Expr *e) {
			if (e->type == ExprType::METHOD_CALL) {
				auto *m = static_cast<MethodCallExpr *>(e);
				if (strictIsResizingMethod(m->method) && isPlainList(m->object->sty) && foreign(m->object)) note("a call of ." + m->method + "()", e->line);
				if (m->res && m->res->decl && (m->res->kind == Resolved::Method || m->res->kind == Resolved::StaticMethod || m->res->kind == Resolved::SuperCall || m->res->kind == Resolved::UserFunction || m->res->kind == Resolved::ImportedFunction))
					in.calls.push_back(m->res->decl);
				if (m->res && m->res->kind == Resolved::FunctionValue) in.unknown = true;
			} else if (e->type == ExprType::CALL) {
				auto *c = static_cast<CallExpr *>(e);
				if (c->res && c->res->decl && (c->res->kind == Resolved::UserFunction || c->res->kind == Resolved::Constructor || c->res->kind == Resolved::ImportedFunction))
					in.calls.push_back(c->res->decl);
				if (c->res && c->res->kind == Resolved::FunctionValue) in.unknown = true;
			}
		});
	}
	std::map<const FuncStmt *, int> state; // 0 new, 1 in progress, 2 done
	std::map<const FuncStmt *, std::string> why;
	std::function<std::string(const FuncStmt *)> resizes = [&](const FuncStmt *f) -> std::string {
		auto it = info.find(f);
		if (it == info.end()) return "";
		if (state[f] == 2) return why[f];
		if (state[f] == 1) return "";
		state[f] = 1;
		std::string r = it->second.direct;
		if (r.empty() && it->second.unknown) r = "a call through a function value";
		for (auto *c : it->second.calls) {
			if (!r.empty()) break;
			std::string w = resizes(c);
			if (!w.empty()) r = "it calls " + c->name + ", which does it (" + w + ")";
		}
		state[f] = 2;
		return why[f] = r;
	};
	for (FuncStmt *f : fns) {
		bool has = false;
		for (auto &p : f->params)
			if (p.sty && isSpan(p.sty)) has = true;
		if (!has) continue;
		std::string w = resizes(f);
		if (!w.empty())
			err("span-resize", "'" + f->name + "' has a span parameter, so it must not resize a list it does not own: " + w, f->nameLine ? f->nameLine : f->line, f->nameLine ? f->nameCol : f->col, f->name, "span parameter")
				.helps.push_back("the view points into the list's storage, so the list cannot change length while the call runs; split the function in two (one that takes the span, one that appends)");
	}
}
