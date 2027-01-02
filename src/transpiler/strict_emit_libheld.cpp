// Lists and dicts that an object of a library holds (`req.headers`, `mesh.rows[1]`). The VM hands out the very list or dict, so one element, a method and a store go to it
// through the bridge; the whole value as a native list or dict is a copy, which is refused where the program would change it (checkLibHeld).
#include "strict_emit_internal.hpp"

namespace ysemit {

static bool sliceIx(IndexExpr *ix) { return ix->index->type == ExprType::SLICE || ix->index->type == ExprType::RANGE; }
static bool contT(TypeP t) { return t && (t->k == TK::List || t->k == TK::Dict); }

bool Emitter::libHeldT(Expr *e) {
	if (!e || !contT(e->sty)) return false;
	if (e->type == ExprType::INDEX) return !sliceIx(static_cast<IndexExpr *>(e)) && libHeldT(static_cast<IndexExpr *>(e)->base);
	if (e->type != ExprType::GET) return false;
	auto *g = static_cast<GetExpr *>(e);
	return libClassType(g->object->sty) && strictLibField(g->object->sty->name, g->name, nullptr);
}
// a vector that a library object holds: natively always a copy, so nothing may change it in place
static bool libVecT(Expr *e) {
	if (!e || !e->sty || e->sty->k != TK::Vector) return false;
	if (e->type == ExprType::INDEX) return Emitter::libHeldT(static_cast<IndexExpr *>(e)->base);
	if (e->type != ExprType::GET) return false;
	auto *g = static_cast<GetExpr *>(e);
	return libClassType(g->object->sty) && strictLibField(g->object->sty->name, g->name, nullptr);
}
// the list or dict itself, as a ys::V
bool Emitter::libHeld(Expr *e, std::string &v) {
	if (!libHeldT(e)) return false;
	const std::string at = ", " + std::to_string(e->line) + ", " + std::to_string(e->col) + ")";
	if (e->type == ExprType::INDEX) {
		auto *ix = static_cast<IndexExpr *>(e);
		Em idx = ex(ix->index);
		if ((idx.k != K::I && idx.k != K::S) || runsCode(ix->index)) unsup("index of this type", e->line, e->col);
		libHeld(ix->base, v);
		v = "ys::vm_index(" + v + ", " + vOf(idx, e->line, e->col) + at;
		return true;
	}
	auto *g = static_cast<GetExpr *>(e);
	const std::string rv = tmp();
	v = "\001 ys::V " + rv + " = " + ex(g->object).c + "; ys::get_field(" + rv + ", " + quote(g->name) + at + "; })";
	return true;
}
// a value that the VM puts there as it is: a number, a new text, list or dict, or an object of a library
std::string Emitter::heldArg(Expr *e, TypeP want) {
	Em v = ex(e);
	const bool text = e->type == ExprType::STRING || e->type == ExprType::FSTRING || (e->type == ExprType::BINARY && static_cast<BinExpr *>(e)->op == TokenType::PLUS);
	const TypeP t = v.ty ? v.ty : e->sty;
	if (v.k == K::I && want && kindOf(want) == K::F) unsup("an int stored in a library's float place (the VM keeps it an int)", e->line, e->col);
	const bool parts = v.k == K::U || v.k == K::P || v.k == K::NM; // of scalars, or something a library made: nothing that a native name can change
	const bool plain = parts && t && std::all_of(t->args.begin(), t->args.end(), [](TypeP a) { return !contT(a) && a->k != TK::Tuple && a->k != TK::Set && a->k != TK::Str; });
	if (!(v.k == K::I || v.k == K::F || v.k == K::B || v.k == K::N || v.k == K::NL || v.k == K::FN || (v.k == K::S && (text || strFrozen)) || v.k == K::RG || plain || (parts && text) || freshContExpr(e) || e->type == ExprType::LIST || e->type == ExprType::DICT || e->type == ExprType::VECTOR))
		unsup("a value that something else holds too, stored in a library object (the VM shares it)", e->line, e->col);
	return vOf(v, e->line, e->col);
}
bool Emitter::libHeldMethod(MethodCallExpr *m, Em &out) {
	if (!m->res || m->res->kind != Resolved::BuiltinMethod || !libHeldT(m->object)) return false;
	const bool changes = !m->res->sig.empty() && m->res->sig[0] == '!' && !copyAsked(m);
	if (!changes && m->object->sty->k != TK::Dict) return false; // (a native copy of a list has every reading method)
	if (changes && m->sty && contT(m->sty) && m != discardExpr) unsup("the result of an in-place method of a list or dict that a library object holds", m->line, m->col);
	std::string recv, list;
	libHeld(m->object, recv);
	for (size_t i = 0; i < m->args.size(); i++) {
		if (runsCode(m->args[i])) unsup("a method of a library object's list or dict with an argument that runs code", m->line, m->col);
		list += (i ? ", " : "") + (changes ? heldArg(m->args[i], m->object->sty->k == TK::List ? m->object->sty->args[0] : nullptr) : vOf(ex(m->args[i]), m->line, m->col));
	}
	const std::string rv = tmp(), call = "\001 ys::V " + rv + " = " + recv + "; ys::call_method(" + rv + ", " + quote(m->method) + ", {" + list + "}, " + std::to_string(m->line) + ", " + std::to_string(m->col) + "); })";
	out = m == discardExpr || (m->sty && m->sty->k == TK::None) ? Em{"((void)" + call + ")", K::N} : fromV(call, m->sty, m->line, m->col);
	return true;
}
bool Emitter::libHeldIn(BinExpr *b, Em &out) { // `"host" is in req.headers`
	if ((b->op != TokenType::IS_IN && b->op != TokenType::IS_NOT_IN) || !libHeldT(b->right) || b->right->sty->k != TK::Dict || runsCode(b->left)) return false;
	Em k = ex(b->left);
	if (k.k != K::I && k.k != K::S) return false;
	std::string d;
	libHeld(b->right, d);
	const std::string dv = tmp();
	out = Em{std::string(b->op == TokenType::IS_IN ? "" : "!") + "\001 ys::V " + dv + " = " + d + "; ys::as_b(ys::call_method(" + dv + ", \"has_key\", {" + vOf(k, b->line, b->col) + "}, " + std::to_string(b->line) + ", " + std::to_string(b->col) + ")); })", K::B};
	return true;
}
bool Emitter::libHeldStore(AssignStmt *a, std::string &out, const std::string &I) {
	auto *ix = static_cast<IndexExpr *>(a->target);
	if (!libHeldT(ix->base)) return false;
	if (sliceIx(ix)) unsup("a store into a part of a list that a library object holds", a->line, a->col);
	if (runsCode(ix->index)) unsup("a store into a library object's list or dict with an index that runs code", a->line, a->col);
	Em idx = ex(ix->index);
	if (idx.k != K::I && idx.k != K::S) unsup("index of this type", ix->line, ix->col);
	std::string held, val;
	libHeld(ix->base, held);
	if (a->op == TokenType::ASSIGN) val = heldArg(a->value, ix->sty);
	else {
		const K k = kindOf(ix->sty);
		if (k != K::I && k != K::F && k != K::S) unsup("compound assignment to an element of this type", a->line, a->col);
		val = vOf(compound(a, ex(ix)), a->line, a->col);
	}
	const std::string bv = tmp(); // the VM reads the list, then the index, then works out the value
	out += I + "{ const ys::V " + bv + " = " + held + ", " + bv + "i = " + vOf(idx, ix->line, ix->col) + "; ys::vm_store(" + bv + ", " + bv + "i, " + val + ", " + std::to_string(a->line) + ", " + std::to_string(a->col) + "); }\n";
	return true;
}
// Where the VM puts the library's own list or dict into a field or another container (`let b = box.tags` and a parameter are copies there too), and what refers to or removes an element of it
void Emitter::checkLibHeld(const std::vector<Stmt *> &body) {
	auto shared = [&](Expr *e) { if (libHeldT(e) || libVecT(e)) unsup("a list, dict or vector that a library object holds, put into a field or a container (the VM shares it; `$` before it makes a copy)", e->line, e->col); };
	auto inside = [&](Expr *e) { // the place itself: the library's list, or an element of it
		if (libHeldT(e) || libVecT(e) || (e && e->type == ExprType::INDEX && (libHeldT(static_cast<IndexExpr *>(e)->base) || libVecT(static_cast<IndexExpr *>(e)->base)))) unsup("a list, dict or vector that a library object holds, changed or referred to in this way", e->line, e->col);
	};
	visitStmts(body, [&](Stmt *s) {
		switch (s->type) {
		case StmtType::FUNC: checkLibHeld(static_cast<FuncStmt *>(s)->body); break;
		case StmtType::CLASS: { auto *c = static_cast<ClassStmt *>(s); for (auto *b : {&c->publicBody, &c->privateBody, &c->protectedBody}) checkLibHeld(*b); break; }
		case StmtType::LET: { auto *l = static_cast<LetStmt *>(s); if (!l->isConst && l->name.find('.') != std::string::npos) shared(l->value); break; }
		case StmtType::ASSIGN: { auto *a = static_cast<AssignStmt *>(s); if (a->target->type != ExprType::VAR) shared(a->value); if (a->target->type == ExprType::INDEX && libVecT(static_cast<IndexExpr *>(a->target)->base)) inside(a->target); break; }
		case StmtType::DELETE: inside(static_cast<DeleteStmt *>(s)->target); break;
		case StmtType::MULTI_ASSIGN: for (auto *t : static_cast<MultiAssignStmt *>(s)->targets) if (t->type == ExprType::INDEX) inside(t); break;
		case StmtType::FOR_EACH: { auto *f = static_cast<ForEachStmt *>(s); for (size_t i = 0; i < f->isRef.size(); i++) if (f->isRef[i]) for (auto *c : f->collections) inside(c); break; }
		default: break;
		}
	}, [&](Expr *x) {
		if (x->type == ExprType::METHOD_CALL && x->res && x->res->kind == Resolved::BuiltinMethod && !x->res->sig.empty() && x->res->sig[0] == '!') for (Expr *a : static_cast<MethodCallExpr *>(x)->args) shared(a);
		else if (x->type == ExprType::METHOD_CALL && libVecT(static_cast<MethodCallExpr *>(x)->object) && (static_cast<MethodCallExpr *>(x)->method == "vector_reversal" || static_cast<MethodCallExpr *>(x)->method == "expand" || static_cast<MethodCallExpr *>(x)->method == "shrink")) inside(static_cast<MethodCallExpr *>(x)->object);
		else if (x->type == ExprType::LIST) for (Expr *a : static_cast<ListExpr *>(x)->elements) shared(a);
		else if (x->type == ExprType::DICT) for (auto &kv : static_cast<DictExpr *>(x)->items) shared(kv.second);
		else if (x->type == ExprType::INC_DEC && static_cast<IncDecExpr *>(x)->expr->type == ExprType::INDEX) inside(static_cast<IncDecExpr *>(x)->expr);
		else if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF) inside(static_cast<OwnershipExpr *>(x)->expr);
		else if (x->type == ExprType::LAMBDA) checkLibHeld(static_cast<LambdaExpr *>(x)->body);
	});
}

} // namespace ysemit
