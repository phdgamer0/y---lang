// S18: narrowing by type tests and the `as` binding (docs/strict-mode-log-s18.md).
//   if v is int as n: ...     n is a copy of v typed int; v keeps its union type
//   if v is int as @n: ...    n is a reference into v
// Safety: a narrowing of a plain name only holds while nothing can change the alternative behind it.
#include "ylang/fixed_kinds.hpp"
#include "strict_internal.hpp"
#include "strict_walk.hpp"
#include "strict_generic.hpp"
#include "ylang/type_test.hpp"

static bool typeofKind(const std::string &s, std::function<bool(TypeP)> &pick) {
	auto k = [&](std::initializer_list<TK> ks) {
		std::vector<TK> v(ks);
		pick = [v](TypeP a) { return std::find(v.begin(), v.end(), a->k) != v.end(); };
		return true;
	};
	if (s == "integer") return k({TK::Int, TK::BigInt});
	if (s == "float") return k({TK::Float});
	if (s == "boolean") return k({TK::Bool});
	if (s == "string") return k({TK::Str});
	if (s == "list") return k({TK::List});
	if (s == "dictionary") return k({TK::Dict});
	if (s == "set") return k({TK::Set});
	if (s == "tuple") return k({TK::Tuple});
	if (s == "vector") return k({TK::Vector});
	if (s == "range") return k({TK::Range});
	if (s == "bytes") return k({TK::Bytes});
	if (s == "None") return k({TK::None});
	return false;
}

// the type tests that need no class table: `v is int`, `v is None`, `v !== None`, `typeof(v) === "integer"`
bool strictTestParse(Expr *c, StrictTest &t) {
	if (!c || c->type != ExprType::BINARY)
		return false;
	auto *b = static_cast<BinExpr *>(c);
	if (!b->left || !b->right)
		return false;
	auto varName = [](Expr *e) -> const std::string * { return e && e->type == ExprType::VAR ? &static_cast<VarExpr *>(e)->name : nullptr; };
	auto noneP = [](TypeP a) { return a->k == TK::None; };
	if (b->op == TokenType::IS || b->op == TokenType::IS_NOT) {
		const std::string *n = varName(b->right);
		if (!n)
			return false;
		if (static_cast<VarExpr *>(b->right)->isSpec)
			return false; // `x is list[int]` needs the type table: StrictTc::parseTest
		t.src = b->left;
		t.neg = b->op == TokenType::IS_NOT;
		if (*n == "None") {
			t.pick = noneP;
			return true;
		}
		if (!ylang_tt::isTypeName(*n))
			return false;
		std::string nn = *n;
		t.pick = [nn](TypeP a) {
			switch (a->k) {
			case TK::Int: return nn == "int";
			case TK::BigInt: return nn == "int" || nn == "bigint";
			case TK::Float: return nn == "float";
			case TK::Bool: return nn == "bool";
			case TK::Str: return nn == "str" || nn == "string";
			case TK::List: return nn == "list";
			case TK::Dict: return nn == "dict";
			case TK::Set: return nn == "set";
			case TK::Tuple: return nn == "tuple";
			case TK::Vector: return nn == "vector";
			case TK::Range: return nn == "range";
			case TK::Bytes: return nn == "bytes";
			case TK::Fixed: return fwFromName(nn) != FW_NONE && fwName(fwFromName(nn)) == a->name;
			default: return false;
			}
		};
		return true;
	}
	if (b->op == TokenType::STRICT_EQ || b->op == TokenType::STRICT_NEQ) {
		t.neg = b->op == TokenType::STRICT_NEQ;
		const std::string *n = varName(b->right);
		if (n && *n == "None") {
			t.src = b->left;
			t.pick = noneP;
			return true;
		}
		Expr *call = b->left, *str = b->right;
		if (!(str && str->type == ExprType::STRING) && b->left && b->left->type == ExprType::STRING)
			std::swap(call, str);
		if (call && call->type == ExprType::CALL && str && str->type == ExprType::STRING) {
			auto *ce = static_cast<CallExpr *>(call);
			if (!ce->callee && ce->name == "typeof" && ce->args.size() == 1) {
				t.src = ce->args[0];
				return typeofKind(static_cast<StringExpr *>(str)->val, t.pick);
			}
		}
	}
	return false;
}

// generics 6: how the type of a collection relates to the type an element test checks. `inside(a, b)`: every value of type a (read as a value, not written to) is also a b
// (`list[int]` is inside `list[int | str]`; unlike assignment, a list of ints is not a list of floats: the test is exact). `overlap(a, b)`: some value could be both.
static bool inside(TypeP a, TypeP b) { return strictTestInside(a, b); }
bool strictTestInside(TypeP a, TypeP b) {
	if (a == b) return true;
	if (a->k == TK::Union) {
		for (TypeP m : a->args)
			if (!inside(m, b)) return false;
		return true;
	}
	if (b->k == TK::Union) {
		for (TypeP m : b->args)
			if (inside(a, m)) return true;
		return false;
	}
	if (a->k == TK::Class && b->k == TK::Class) return strictAssignable(a, b);
	if (a->k != b->k || a->args.size() != b->args.size() || a->flex != b->flex) return false;
	if (a->k != TK::List && a->k != TK::Set && a->k != TK::Vector && a->k != TK::Dict && a->k != TK::Tuple) return false;
	for (size_t i = 0; i < a->args.size(); i++)
		if (!inside(a->args[i], b->args[i])) return false;
	return true;
}
static bool overlap(TypeP a, TypeP b) { return strictTestOverlap(a, b); }
bool strictTestOverlap(TypeP a, TypeP b) {
	if (a == b) return true;
	if (a->k == TK::Union) {
		for (TypeP m : a->args)
			if (overlap(m, b)) return true;
		return false;
	}
	if (b->k == TK::Union) return overlap(b, a);
	if (a->k == TK::Class && b->k == TK::Class) return strictAssignable(a, b) || strictAssignable(b, a);
	if (a->k != b->k || a->args.size() != b->args.size() || a->flex != b->flex) return false;
	if (a->k != TK::List && a->k != TK::Set && a->k != TK::Vector && a->k != TK::Dict && a->k != TK::Tuple) return false;
	for (size_t i = 0; i < a->args.size(); i++)
		if (!overlap(a->args[i], b->args[i])) return false;
	return true;
}

// the class of a library on the right of `is`: `x is KitTest.Buffer`, or `Buffer` after `import KitTest {Buffer}`; else null
TypeP StrictTc::testedLibClass(Expr *right) {
	std::string q;
	if (right->type == ExprType::GET && static_cast<GetExpr *>(right)->object->type == ExprType::VAR)
		q = static_cast<VarExpr *>(static_cast<GetExpr *>(right)->object)->name + "." + static_cast<GetExpr *>(right)->name;
	else if (right->type == ExprType::VAR) {
		auto from = importedFrom.find(static_cast<VarExpr *>(right)->name);
		if (from != importedFrom.end()) q = from->second + "." + from->first;
	}
	TypeP lt = q.empty() ? nullptr : strictLibType(q);
	return lt && lt->k == TK::Class ? lt : nullptr;
}
bool StrictTc::parseTest(Expr *c, TestInfo &t) {
	StrictTest st;
	if (strictTestParse(c, st)) {
		if (c->type == ExprType::BINARY && static_cast<BinExpr *>(c)->left && static_cast<BinExpr *>(c)->left->type == ExprType::CALL && lookup("typeof"))
			return false; // a user's own `typeof`
		t.src = st.src;
		t.neg = st.neg;
		t.pick = st.pick;
		return true;
	}
	if (!c || c->type != ExprType::BINARY)
		return false;
	auto *b = static_cast<BinExpr *>(c);
	if ((b->op == TokenType::IS || b->op == TokenType::IS_NOT) && b->right && b->right->type == ExprType::VAR && b->left && static_cast<VarExpr *>(b->right)->isSpec) {
		quiet++; // the types are reported where the test is checked (StrictTc::binary); here the type is only read
		TypeP tt = resolveSpec(static_cast<VarExpr *>(b->right)->isSpec.get(), ValueType::NOTYPE, false, b->line, b->col, "the tested type");
		quiet--;
		std::string why;
		if (tt->k == TK::Invalid || !testableElems(tt, why)) return false;
		t.src = b->left;
		t.neg = b->op == TokenType::IS_NOT;
		t.tested = tt;
		t.pick = [tt](TypeP a) { return a->k == tt->k && overlap(a, tt); }; // can pass: an empty collection never does, a non-empty one only when its elements fit
		t.keepNo = [](TypeP) { return true; }; // a member that always has the right elements still fails when it is empty
		return true;
	}
	if ((b->op == TokenType::IS || b->op == TokenType::IS_NOT) && b->right && b->right->type == ExprType::VAR && b->left) {
		const std::string &n = static_cast<VarExpr *>(b->right)->name;
		if (ownClass(n)) {
			t.src = b->left;
			t.neg = b->op == TokenType::IS_NOT;
			t.pick = [this, n](TypeP a) { return a->k == TK::Class && (a->name == n || descends(a->name, n) || descends(n, a->name)); };
			t.keepNo = [this, n](TypeP a) { return !(a->k == TK::Class && (a->name == n || descends(a->name, n))); };
			t.cls = n;
			return true;
		}
	}
	if ((b->op == TokenType::IS || b->op == TokenType::IS_NOT) && b->left && b->right) {
		if (TypeP lt = testedLibClass(b->right)) {
			t.src = b->left;
			t.neg = b->op == TokenType::IS_NOT;
			t.pick = [lt](TypeP a) { return a->k == TK::Class && (strictAssignable(a, lt) || strictAssignable(lt, a)); };
			t.keepNo = [lt](TypeP a) { return !(a->k == TK::Class && strictAssignable(a, lt)); };
			t.cls = lt->name;
			t.lib = lt;
			return true;
		}
	}
	return false;
}

// the type of the tested value inside the branch where the condition is true (positive) or false
TypeP StrictTc::narrowedBy(TypeP t, const TestInfo &ti, bool positive) {
	if (ti.tested && t->k != TK::Var && t->k != TK::Json) { // generics 6: `x is list[int]`
		const bool holds = positive != ti.neg; // the branch where the test passed
		TypeP tt = ti.tested;
		auto refine = [&](TypeP a) { return inside(a, tt) ? a : inside(tt, a) ? tt : a; }; // `list[int | str]` that passed `list[int]` holds only ints
		if (!holds) return t; // a passing member can still fail (it may be empty), nothing is excluded
		if (t->k != TK::Union) return t->k == tt->k && overlap(t, tt) ? refine(t) : t;
		std::vector<TypeP> keep;
		for (TypeP a : t->args)
			if (ti.pick(a)) keep.push_back(refine(a));
		if (keep.empty()) return t;
		return keep.size() == 1 ? keep[0] : tUnion(keep, t->flex);
	}
	if (t->k == TK::Var) { // generics 3: the true branch of a test on a T value sees the tested type, the false branch still has T
		if (positive == ti.neg) return t;
		TypeP tt = genericTestType(ti);
		return tt ? tt : t;
	}
	if (t->k == TK::Json) { // `if v is dict as d:` only (the `as` binding; the test alone does not change v): the json members the test lets through
		if (!asTest || !positive || ti.neg || !ti.cls.empty())
			return t;
		std::vector<TypeP> keep;
		for (TypeP m : {tNone(), tBool(), tInt(), tBigInt(), tFloat(), tStr(), tList(tJson()), tDict(tStr(), tJson())})
			if (ti.pick(m))
				keep.push_back(m);
		return keep.empty() ? t : keep.size() == 1 ? keep[0] : tUnion(keep);
	}
	if (t->k != TK::Union)
		return t;
	bool testHolds = positive != ti.neg; // the branch where the underlying test (`x is T`) is true
	std::vector<TypeP> keep;
	for (TypeP a : t->args)
		if (testHolds ? ti.pick(a) : (ti.keepNo ? ti.keepNo(a) : !ti.pick(a)))
			keep.push_back(a);
	if (keep.empty() || keep.size() == t->args.size())
		return t;
	return tUnion(keep, t->flex);
}

static Expr *rootVar(Expr *e) {
	while (e && (e->type == ExprType::INDEX || e->type == ExprType::GET || e->type == ExprType::OWNERSHIP))
		e = e->type == ExprType::INDEX ? static_cast<IndexExpr *>(e)->base : e->type == ExprType::GET ? static_cast<GetExpr *>(e)->object : static_cast<OwnershipExpr *>(e)->expr;
	return e && e->type == ExprType::VAR ? e : nullptr;
}

// The block of an `if` / `elif` / `while`: its first statement may be the `as` binding of the test.
void StrictTc::narrowedBlock(std::vector<Stmt *> &body, Expr *cond, const std::map<std::string, TypeP> &pos) {
	LetStmt *as = !body.empty() && body[0] && body[0]->type == StmtType::LET && static_cast<LetStmt *>(body[0])->asNarrow ? static_cast<LetStmt *>(body[0]) : nullptr;
	push();
	if (!as) {
		applyNarrow(pos);
		block(body, false);
		pop();
		return;
	}
	TestInfo ti;
	bool known = parseTest(cond, ti);
	asTest = known ? &ti : nullptr;
	stmt(as);
	asTest = nullptr;
	// a reference into the tested name: nothing in the block may change which alternative it holds
	Expr *val = as->value;
	bool isRef = val && val->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(val)->mode == CopyMode::REF;
	std::string v;
	bool pushed = false;
	if (isRef) {
		Expr *src = static_cast<OwnershipExpr *>(val)->expr;
		Expr *r = rootVar(src);
		if (src->type != ExprType::VAR) {
			err("narrow-alias", "`as @" + as->name + "` needs a plain local variable, found a field or an element", src->line, src->col, "", "not a local")
				.helps.push_back("copy it instead (`as " + as->name + "`), or bind the local first: `let t = ...`");
		} else {
			v = static_cast<VarExpr *>(r)->name;
			VarInfo *vi = lookup(v);
			if (vi && (vi->kind == VarInfo::Global || vi->isRefParam))
				err("narrow-alias", "`as @" + as->name + "` cannot reference '" + v + "': " + (vi->kind == VarInfo::Global ? "it is a global, any function can change it" : "it is itself a reference parameter, its owner can change it"), src->line, src->col, v, "not a local")
					.helps.push_back("copy it instead: `as " + as->name + "`");
			else {
				for (auto &r2 : pendingAsRef)
					if (r2.name == v) {
						err("narrow-alias", "'" + v + "' already has a reference in scope (`as @" + r2.alias + "`)", src->line, src->col, v, "second alias")
							.helps.push_back("use the first binding, or copy the value: `as " + as->name + "`");
						break;
					}
				pendingAsRef.push_back({v, as->name, as->line, as->col});
				asRefAll.push_back({v, as->name, as->line, as->col});
				pushed = true;
			}
		}
	}
	std::vector<Stmt *> rest(body.begin() + 1, body.end());
	if (pushed) {
		TypeP nt = as->sty ? as->sty : tInvalid();
		for (Stmt *s : rest)
			stmt(s);
		aliasWalk(rest, v, nt, as->line, as->col);
		pendingAsRef.pop_back();
	} else {
		for (Stmt *s : rest)
			stmt(s);
	}
	pop();
}

// inside `as @n`: v may be assigned only values of the narrowed type, and may be passed by reference only where the
// parameter cannot hold anything else (checked after the block, when every call is resolved)
void StrictTc::aliasWalk(std::vector<Stmt *> &rest, const std::string &v, TypeP narrowed, int line, int col) {
	if (narrowed->k == TK::Invalid)
		return;
	std::set<Expr *> argOk;
	auto refuse = [&](int l, int c, const std::string &what) {
		err("narrow-alias", what, l, c, v, "changes the type behind the reference")
			.helps.push_back("the reference at line " + std::to_string(line) + " (`as @...`) must keep seeing a " + narrowed->str() + "; copy the value instead (`as n`), or end the block first");
	};
	auto isV = [&](Expr *e) {
		if (e && e->type == ExprType::OWNERSHIP)
			e = static_cast<OwnershipExpr *>(e)->expr;
		return e && e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == v;
	};
	sw::visitStmts(rest, [&](Stmt *s) {
		if (s->type == StmtType::ASSIGN) {
			auto *a = static_cast<AssignStmt *>(s);
			if (a->target && a->target->type == ExprType::VAR && static_cast<VarExpr *>(a->target)->name == v && a->value && a->value->sty && a->value->sty->k != TK::Invalid && !strictAssignable(a->value->sty, narrowed))
				refuse(s->line, s->col, "'" + v + "' is assigned a " + a->value->sty->str() + " while a reference holds it as " + narrowed->str());
		} else if (s->type == StmtType::MULTI_ASSIGN) {
			for (auto *t : static_cast<MultiAssignStmt *>(s)->targets)
				if (t && t->type == ExprType::VAR && static_cast<VarExpr *>(t)->name == v)
					refuse(s->line, s->col, "'" + v + "' is assigned in a multiple assignment while a reference holds it as " + narrowed->str());
		} else if (s->type == StmtType::DELETE) {
			auto *d = static_cast<DeleteStmt *>(s);
			if (d->target && isV(d->target))
				refuse(s->line, s->col, "'" + v + "' is deleted while a reference holds it");
		} else if (s->type == StmtType::LET && static_cast<LetStmt *>(s)->asNarrow) {
			auto *l = static_cast<LetStmt *>(s);
			if (l->value && l->value->type == ExprType::OWNERSHIP && isV(l->value))
				argOk.insert(l->value); // reported by its own block (`already has a reference`)
		}
	}, [&](Expr *x) {
		if (x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL) {
			const std::vector<Expr *> &args = x->type == ExprType::CALL ? static_cast<CallExpr *>(x)->args : static_cast<MethodCallExpr *>(x)->args;
			for (size_t i = 0; i < args.size(); i++) {
				if (!isV(args[i]))
					continue;
				bool explicitRef = args[i]->type == ExprType::OWNERSHIP;
				const FuncStmt *d = x->res ? x->res->decl : nullptr;
				bool refParam = d && i < d->params.size() && d->params[i].mode == CopyMode::REF;
				if (explicitRef)
					argOk.insert(args[i]);
				if (!explicitRef && !refParam)
					continue;
				if (!d || i >= d->params.size()) {
					refuse(args[i]->line, args[i]->col, "'" + v + "' is passed by reference to a function the checker cannot see into while a reference holds it");
					continue;
				}
				TypeP pt = d->params[i].sty;
				if (d->params[i].mode == CopyMode::REF && pt && !strictAssignable(pt, narrowed))
					refuse(args[i]->line, args[i]->col, "'" + v + "' is passed by reference to a parameter of type " + pt->str() + " that could store another type into it");
			}
		} else if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF && isV(x) && !argOk.count(x))
			refuse(x->line, x->col, "a second reference to '" + v + "' is taken while `as @...` holds it");
	});
	(void)col;
}

// at the end of a function: every narrowing of a plain name that was applied must be safe
void StrictTc::finishNarrowing(FuncStmt *f) {
	std::set<std::string> refTaken;
	std::set<Expr *> asNodes;
	auto rootName = [](Expr *e) -> std::string {
		Expr *r = rootVar(e);
		return r ? static_cast<VarExpr *>(r)->name : std::string();
	};
	// a closure that holds `@x` and assigns x, itself or through a closure inside it
	std::function<std::set<std::string>(const std::vector<CaptureSpec> &, const std::vector<Stmt *> &)> assigns = [&](const std::vector<CaptureSpec> &caps, const std::vector<Stmt *> &body) {
		std::set<std::string> names, out;
		auto target = [&](Expr *t) { if (t && t->type == ExprType::VAR) names.insert(static_cast<VarExpr *>(t)->name); };
		if (std::none_of(caps.begin(), caps.end(), [](const CaptureSpec &c) { return c.mode == CopyMode::REF && !c.isConst; }))
			return out;
		sw::visitStmts(body, [&](Stmt *s) {
			if (s->type == StmtType::ASSIGN) target(static_cast<AssignStmt *>(s)->target);
			else if (s->type == StmtType::MULTI_ASSIGN) for (Expr *t : static_cast<MultiAssignStmt *>(s)->targets) target(t);
			else if (s->type == StmtType::FUNC) for (auto &n : assigns(static_cast<FuncStmt *>(s)->captures, static_cast<FuncStmt *>(s)->body)) names.insert(n);
		}, [&](Expr *x) {
			if (x->type == ExprType::LAMBDA) for (auto &n : assigns(static_cast<LambdaExpr *>(x)->captures, static_cast<LambdaExpr *>(x)->body)) names.insert(n);
		});
		for (auto &c : caps)
			if (c.mode == CopyMode::REF && !c.isConst)
				for (auto &n : names)
					if (c.wildcard || c.name == n) out.insert(n);
		return out;
	};
	auto captured = [&](const std::vector<CaptureSpec> &caps, const std::vector<Stmt *> &body) {
		for (auto &n : assigns(caps, body)) refTaken.insert(n);
	};
	sw::visitStmts(f->body, [&](Stmt *s) {
		if (s->type == StmtType::FUNC)
			captured(static_cast<FuncStmt *>(s)->captures, static_cast<FuncStmt *>(s)->body);
		if (s->type == StmtType::LET && static_cast<LetStmt *>(s)->asNarrow && static_cast<LetStmt *>(s)->value)
			asNodes.insert(static_cast<LetStmt *>(s)->value);
		if (s->type == StmtType::FOR_EACH) {
			auto *fe = static_cast<ForEachStmt *>(s);
			for (size_t k = 0; k < fe->isRef.size(); k++)
				if (fe->isRef[k] && fe->collections.size() == 1)
					refTaken.insert(rootName(fe->collections[0]));
		}
	}, [&](Expr *x) {
		if (x->type == ExprType::LAMBDA)
			captured(static_cast<LambdaExpr *>(x)->captures, static_cast<LambdaExpr *>(x)->body);
		if (x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF && !asNodes.count(x))
			refTaken.insert(rootName(x));
		const std::vector<Expr *> *args = nullptr;
		if (x->type == ExprType::CALL && x->res && x->res->decl) args = &static_cast<CallExpr *>(x)->args;
		else if (x->type == ExprType::METHOD_CALL && x->res && x->res->decl) args = &static_cast<MethodCallExpr *>(x)->args;
		if (args)
			for (size_t i = 0; i < args->size() && i < x->res->decl->params.size(); i++)
				if (x->res->decl->params[i].mode == CopyMode::REF)
					refTaken.insert(rootName((*args)[i]));
	});
	std::set<std::string> done;
	for (auto &r : pendingNarrow) {
		if (!(r.global || r.refParam || refTaken.count(r.name)))
			continue;
		if (!done.insert(r.name + ":" + std::to_string(r.line) + ":" + std::to_string(r.col)).second)
			continue;
		std::string by = r.byStore ? "this store" : "this test";
		std::string why = r.global ? "it is a global, any function can change it" : r.refParam ? "it is a reference parameter, its owner can change it" : "a reference to it is taken in this function (`@" + r.name + "`)";
		err("unsafe-narrowing", "'" + r.name + "' cannot be narrowed by " + by + ": " + why + ", so its type could change behind the test", r.line, r.col, r.name, "not a stable name")
			.helps.push_back("bind the checked value with `as`: `if " + r.name + " is int as n:` and use n inside");
	}
	for (auto &r : asRefAll)
		if (refTaken.count(r.name))
			err("narrow-alias", "`as @" + r.alias + "` cannot reference '" + r.name + "': another reference to it is taken in this function (`@" + r.name + "`)", r.line, r.col, r.name, "already aliased")
				.helps.push_back("copy it instead: `as " + r.alias + "`");
	asRefAll.clear();
	pendingNarrow.clear();
}

// generics 6: the types a test `x is list[...]` can check: scalars, None, fixed-width kinds, bytes, ranges, classes, and collections and unions of them
bool StrictTc::testableElems(TypeP t, std::string &why) {
	switch (t->k) {
	case TK::Int: case TK::Float: case TK::Bool: case TK::Str: case TK::BigInt: case TK::None: case TK::Fixed: case TK::Bytes: case TK::Range: return true;
	case TK::Class:
		if (strictOpaqueClass(t->name) || gen::instOf(t->name)) { why = "the class " + t->str() + " cannot be told from its other instances at run time"; return false; }
		return findClass(t->name) != nullptr || (why = "the class " + t->str() + " is unknown", false);
	case TK::List: case TK::Set: case TK::Vector: case TK::Dict: case TK::Tuple: case TK::Union:
		for (TypeP a : t->args)
			if (!testableElems(a, why)) return false;
		return true;
	default: why = "the type " + t->str() + " cannot be checked at run time"; return false;
	}
}
