#include "ylang/int128.hpp"
// Stage S2 of `#mode=strict`: the static type of every expression (operators, literals, indexing, fields).
#include "strict_internal.hpp"
#include "strict_generic.hpp"
#include "strict_walk.hpp"
#include "ylang/type_test.hpp"
#include "ylang/fixed_kinds.hpp"
#include <algorithm>
#include <cmath>

// S17: the element types an untyped literal may join into a union (int, float, bool, str, None): the union is exactly what the literal holds
static bool isSimpleScalar(TypeP t) { return t && (t->k == TK::Int || t->k == TK::Float || t->k == TK::Bool || t->k == TK::Str || t->k == TK::None); }
static bool isSimpleOrUnion(TypeP t) { if (t && t->k == TK::Union) { for (TypeP a : t->args) if (!isSimpleScalar(a)) return false; return true; } return isSimpleScalar(t); }
static bool allSimple(const std::vector<TypeP> &v) { for (TypeP t : v) if (!isSimpleScalar(t)) return false; return true; }

static const char *kindName(Expr *e) {
	switch (e->type) {
	case ExprType::NUMBER: return "number";
	case ExprType::STRING: return "string";
	case ExprType::VAR: return "name";
	case ExprType::CALL: return "call";
	case ExprType::METHOD_CALL: return "method-call";
	case ExprType::BINARY: return "operator";
	case ExprType::GET: return "field";
	case ExprType::INDEX: return "index";
	case ExprType::LIST: return "list";
	case ExprType::DICT: return "dict";
	case ExprType::SET: return "set";
	case ExprType::TUPLE: return "tuple";
	case ExprType::LAMBDA: return "lambda";
	case ExprType::FSTRING: return "fstring";
	case ExprType::COMPREHENSION: return "comprehension";
	case ExprType::TERNARY: return "ternary";
	case ExprType::RANGE: return "range";
	case ExprType::BOOL: return "bool";
	case ExprType::VECTOR: return "vector";
	case ExprType::SLICE: return "slice";
	case ExprType::OWNERSHIP: return "ownership";
	case ExprType::INC_DEC: return "incdec";
	default: return "expr";
	}
}

Resolved *StrictTc::newRes(Resolved::Kind k, const std::string &name, const std::string &owner, const FuncStmt *decl, int ov, const std::string &sig) {
	auto *r = new Resolved(); // lives as long as the AST (never freed: S3 reads it)
	r->kind = k;
	r->name = name;
	r->owner = owner;
	r->decl = decl;
	r->overload = ov;
	r->sig = sig;
	return r;
}

// can evaluating this expression run user code (or code the checker cannot see) that changes a field? Then no field narrowing survives it.
static bool mentionsClassOrFunc(TypeP t, int depth = 0) {
	if (!t || depth > 4)
		return false;
	if (t->k == TK::Class || t->k == TK::Func || t->k == TK::Any || t->k == TK::ClassObj)
		return true;
	for (TypeP a : t->args)
		if (mentionsClassOrFunc(a, depth + 1))
			return true;
	return false;
}
bool StrictTc::callCanMutate(Expr *e) {
	if (e->type == ExprType::CALL || e->type == ExprType::METHOD_CALL) {
		if (!e->res)
			return true;
		switch (e->res->kind) {
		case Resolved::Builtin:
		case Resolved::BuiltinMethod:
		case Resolved::ModuleFunction: {
			// a built-in runs user code only through a callback or a `__str__`-like method of an object it is given
			const std::vector<Expr *> &args = e->type == ExprType::CALL ? static_cast<CallExpr *>(e)->args : static_cast<MethodCallExpr *>(e)->args;
			for (Expr *a : args)
				if (a && mentionsClassOrFunc(a->sty))
					return true;
			if (e->type == ExprType::METHOD_CALL) {
				Expr *r = static_cast<MethodCallExpr *>(e)->object;
				if (r && mentionsClassOrFunc(r->sty))
					return true;
			}
			return false;
		}
		default: return true;
		}
	}
	if (e->type == ExprType::FSTRING) {
		for (Expr *p : static_cast<FStringExpr *>(e)->parts)
			if (p && mentionsClassOrFunc(p->sty))
				return true;
		return false;
	}
	if (e->res && (e->res->kind == Resolved::Magic || e->res->kind == Resolved::MagicReverse))
		return true;
	if (e->type == ExprType::BINARY || e->type == ExprType::INDEX) { // operators and subscripts on objects, and `x in obj`, may reach `__has__`, `__index__`...
		std::vector<Expr *> kids;
		bool truth = false; // `and`, `or`, `not` look at the truth of an object: only a __to_bool__ hook runs code
		if (e->type == ExprType::BINARY) {
			auto op = static_cast<BinExpr *>(e)->op;
			if (op == TokenType::IS || op == TokenType::IS_NOT) // identity: no object code runs
				return false;
			truth = op == TokenType::AND || op == TokenType::OR || op == TokenType::NOT;
			kids = {static_cast<BinExpr *>(e)->left, static_cast<BinExpr *>(e)->right};
		} else
			kids = {static_cast<IndexExpr *>(e)->base};
		for (Expr *k : kids)
			if (k && k->sty && k->sty->k == TK::Class && (!truth || findMethods(k->sty->name, "__to_bool__")))
				return true;
	}
	return false;
}

TypeP StrictTc::expr(Expr *e, TypeP expected) {
	if (!e)
		return tInvalid();
	TypeP t = exprInner(e, expected);
	if (!t)
		t = tInvalid();
	e->sty = t;
	if ((e->type == ExprType::INDEX || e->type == ExprType::GET) && (t->k == TK::List || t->k == TK::Dict || t->k == TK::Set)) { // D189 (not marked: a const list *variable* or a const object put in a collection, `const x: T` pushed into a Stack[T] is everywhere: the remaining gaps)
		std::string cw;
		if (isConstTarget(e, &cw))
			gConstShared.insert(e);
	}
	if ((e->type == ExprType::VAR || e->type == ExprType::INDEX || e->type == ExprType::GET || e->type == ExprType::CALL || e->type == ExprType::METHOD_CALL) && (t->k == TK::List || t->k == TK::Dict || t->k == TK::Set || t->k == TK::Class || (t->k == TK::Union && std::any_of(t->args.begin(), t->args.end(), [](TypeP m) { return m->k == TK::Class; })) || (t->k == TK::Str && e->type == ExprType::INDEX && static_cast<IndexExpr *>(e)->index->type != ExprType::SLICE && static_cast<IndexExpr *>(e)->index->type != ExprType::RANGE)) && constSrcAny(e)) { // D217: a string element of a const list / dict is a cell the VM marks too
		gConstSrc.insert(e);
		Expr *r = e;
		while (r->type == ExprType::INDEX || r->type == ExprType::GET || r->type == ExprType::METHOD_CALL) r = r->type == ExprType::INDEX ? static_cast<IndexExpr *>(r)->base : r->type == ExprType::GET ? static_cast<GetExpr *>(r)->object : static_cast<MethodCallExpr *>(r)->object;
		VarInfo *vi = r->type == ExprType::VAR ? lookup(static_cast<VarExpr *>(r)->name) : nullptr;
		if (vi && vi->holdsConst && !vi->isConst)
			gConstMay.insert(e);
	}
	if ((e->type == ExprType::VAR || e->type == ExprType::GET) && t->k == TK::Str && constSrcAny(e))
		gConstStrVar.insert(e);
	if (e->type == ExprType::VAR) {
		if (VarInfo *vi = lookup(static_cast<VarExpr *>(e)->name); vi && vi->isConst)
			gConstVar.insert(e);
	} else if (e->type == ExprType::INDEX || e->type == ExprType::GET) { // an element or field of a const
		const bool guard = lastConstWasGuard, held = lastConstHeld;
		std::string what;
		if (isConstTarget(e, &what)) gConstVar.insert(e);
		lastConstWasGuard = guard;
		lastConstHeld = held;
	}
	if (callCanMutate(e))
		killPaths();
	if (dumping && !quiet && !curFn.empty() && e->type != ExprType::OMIT_MARKER_EXPR)
		dumpExprs[curFn].push_back(std::to_string(e->line) + ":" + std::to_string(e->col) + " " + kindName(e) + " " + t->str());
	return t;
}

// the value `e` (already typed) stored where `want` is declared
TypeP StrictTc::checkAgainst(Expr *e, TypeP want, const std::string &what) {
	TypeP got = e->sty ? e->sty : tInvalid();
	if (strictAssignable(got, want))
		return want;
	mismatch(what, got, want, e);
	return want;
}

bool StrictTc::orderable(TypeP a, TypeP b, std::string *why) {
	if (a->k == TK::Invalid || b->k == TK::Invalid)
		return true;
	if (a->k == TK::Union || b->k == TK::Union) {
		if (a->hasNone() || b->hasNone()) {
			*why = "an operand may be None";
			return false;
		}
		auto alts = [](TypeP t) { return t->k == TK::Union ? t->args : std::vector<TypeP>{t}; };
		for (TypeP x : alts(a))
			for (TypeP y : alts(b))
				if (!orderable(x, y, why))
					return false;
		return true;
	}
	auto numeric = [](TypeP t) { return t->isNum() || t->k == TK::Bool; };
	if (numeric(a) && numeric(b))
		return true;
	if (a->k == TK::Class || b->k == TK::Class) {
		if (a->k == TK::Class) {
			auto *m1 = findMethods(a->name, "__less__"), *m2 = findMethods(a->name, "__greater__");
			if (m1 || m2)
				return true;
			*why = "the class defines no __less__ or __greater__";
			return false;
		}
		*why = "a class and a " + a->str();
		return false;
	}
	if (a->k != b->k) {
		*why = "";
		return false;
	}
	if (a->k == TK::Tuple) {
		if (a->args.empty() || b->args.empty())
			return true;
		return orderable(a->args[0], b->args[0], why); // tuples compare by their first element only
	}
	return true; // same kind (lists, sets, dicts, strings, None ...): the VM orders them
}

// a plain number literal fits the fixed-width type `kindName` (neg: with a minus sign in front): ints by range, floats by float32 range
static bool fixedLiteralFits(NumberExpr *n, const std::string &kindName, bool neg) {
	uint8_t k = fwFromName(kindName);
	if (n->fw || k == FW_NONE)
		return false;
	if (fwIsFloat(k))
		return n->isFloat ? (k == FW_F64 || std::fabs(n->val) <= 3.4028234663852886e38) : std::fabs(n->val) <= (k == FW_F32 ? 16777216.0 : 9007199254740992.0);
	if (n->isFloat)
		return false;
	std::string digits;
	for (char ch : n->raw)
		if (isdigit((unsigned char)ch))
			digits += ch;
	if (digits.empty() || digits.size() > 38)
		return false;
	y_i128 v = 0;
	for (char ch : digits)
		v = v * 10 + (ch - '0');
	return fwFits(k, neg ? -v : v);
}

// `uint8 | bigint`: a fixed-width int next to a bigint. Arithmetic on it widens at run time (uint16, uint32, ... then a bigint), so the result has the same type
static bool isWideningUnion(TypeP t) {
	if (!t || t->k != TK::Union)
		return false;
	bool big = false, fixedInt = false;
	for (TypeP a : t->args) {
		big |= a->k == TK::BigInt;
		fixedInt |= a->k == TK::Fixed && !fwIsFloat(fwFromName(a->name));
	}
	return big && fixedInt;
}

// ------------------------------------------------------------------ expressions
TypeP StrictTc::exprInner(Expr *e, TypeP expected) {
	switch (e->type) {
	case ExprType::NUMBER: {
		auto *n = static_cast<NumberExpr *>(e);
		if (n->fw)
			return tFixed(fwName(n->fw));
		if (expected) { // a plain literal takes the fixed-width type wanted here when its value fits (`let x: uint8 = 5`); in a union the smallest kind that fits
			TypeP best = nullptr;
			for (TypeP alt : expected->k == TK::Union ? expected->args : std::vector<TypeP>{expected})
				if (alt->k == TK::Fixed && fixedLiteralFits(n, alt->name, false) && (!best || fwBits(fwFromName(alt->name)) < fwBits(fwFromName(best->name))))
					best = alt;
			if (best)
				return best;
		}
		if (n->isFloat)
			return tFloat();
		// an integer literal that does not fit 64 bits is a bigint
		const std::string &raw = n->raw;
		std::string digits;
		for (char ch : raw)
			if (isdigit((unsigned char)ch))
				digits += ch;
		if (digits.size() > 19 || (digits.size() == 19 && digits > "9223372036854775807"))
			return tBigInt();
		return tInt();
	}
	case ExprType::STRING: return tStr();
	case ExprType::BYTES_LIT: return tBytes();
	case ExprType::BOOL: return tBool();
	case ExprType::FSTRING: {
		for (auto *p : static_cast<FStringExpr *>(e)->parts)
			expr(p);
		return tStr();
	}
	case ExprType::VAR: {
		auto *v = static_cast<VarExpr *>(e);
		if (v->name == "None")
			return tNone();
		VarInfo *vi = lookup(v->name);
		if (!vi || (vi->kind == VarInfo::Function && !v->typeArgs.empty()))
			if (const GenericDecl *gd = gen::decl(v->name)) {
				if (!vi && bareNamespaceClass(gd, v->name, e->line, e->col)) return tInvalid();
				if (!gd->isClass && gen::overloads(v->name).size() > 1) { // `f[int]` names the generic with that many type parameters
					std::vector<const GenericDecl *> same;
					for (auto *o : gen::overloads(v->name))
						if (v->typeArgs.empty() || o->tparams.size() == v->typeArgs.size()) same.push_back(o);
					if (same.size() > 1) {
						err("generic-unsupported", "'" + v->name + "' names several generic functions" + (v->typeArgs.empty() ? "" : " with " + std::to_string(v->typeArgs.size()) + " type parameter(s)") + ": it cannot be used as a value", e->line, e->col, v->name, "overloaded generic")
							.helps.push_back("wrap the call you want in a lambda: `define lambda function(x: int) -> int: { return " + v->name + "(x) }`");
						return tInvalid();
					}
					if (same.size() == 1) gd = same[0];
				}
				return genericValue(v, *gd);
			}
		if (vi) {
			switch (vi->kind) {
			case VarInfo::Function:
				if (vi->funcs.size() > 1) {
					err("overload-resolution", "'" + v->name + "' has several overloads: it cannot be used as a value", e->line, e->col, v->name, "overloaded")
						.helps.push_back("wrap the overload you want in a lambda: `define lambda function(x: T) -> R: { return " + v->name + "(x) }`, or give the overloads different names");
					return tInvalid();
				}
				e->res = newRes(Resolved::UserFunction, v->name, "", vi->funcs[0]->decl, 0);
				return vi->funcs[0]->type;
			case VarInfo::Class: return tClassObj(vi->cls);
			case VarInfo::Module: return tModule(vi->module);
			default: break;
			}
			if (vi->type && vi->type->k == TK::Any && vi->type->name == "@fn") {
				if (TypeP ft = rowAsValue("@" + vi->module, v->name, expected)) {
					e->res = newRes(Resolved::ModuleFunction, v->name, vi->module);
					return ft;
				}
				err("unsupported-in-strict", "the library function '" + v->name + "' has several signatures: it cannot be used as a value", e->line, e->col, v->name, "library function").helps.push_back("wrap it in a lambda: `define lambda function(x: T) -> R: { return " + v->name + "(x) }`");
				return tInvalid();
			}
			return varType(v->name, vi);
		}
		// built-in function used as a value
		if (!strictRows("", v->name).empty()) {
			if (TypeP ft = rowAsValue("", v->name, expected)) {
				e->res = newRes(Resolved::Builtin, v->name, "");
				return ft;
			}
			err("unsupported-in-strict", "the built-in function '" + v->name + "' has several signatures: it cannot be used as a value in a strict file", e->line, e->col, v->name, "built-in").helps.push_back("wrap it in a lambda: `define lambda function(x: T) -> R: { return " + v->name + "(x) }`");
			return tInvalid();
		}
		for (auto &k : knownBuiltins)
			if (k == v->name) {
				err("no-signature", "'" + v->name + "' is a built-in without a strict signature yet", e->line, e->col, v->name, "no signature");
				return tInvalid();
			}
		if (dynImport) return tInvalid(); // may come from the file imported without types
		Diagnostic &d = err("unknown-name", "'" + v->name + "' is not defined", e->line, e->col, v->name, "not declared");
		std::vector<std::string> names;
		for (auto &sc : scopes)
			for (auto &kv : sc)
				names.push_back(kv.first);
		std::string guess = closestMatch(v->name, names);
		d.helps.push_back(guess.empty() ? "declare it first: `let " + v->name + " := ...`" : "did you mean '" + guess + "'?");
		return tInvalid();
	}
	case ExprType::OWNERSHIP: {
		auto *o = static_cast<OwnershipExpr *>(e);
		return expr(o->expr, expected);
	}
	case ExprType::TERNARY: {
		auto *t = static_cast<TernaryExpr *>(e);
		checkCondition(t->condition);
		std::map<std::string, TypeP> pos, neg;
		narrowFor(t->condition, pos, neg);
		auto branch = [&](Expr *x, std::map<std::string, TypeP> &narrowed, TypeP want) {
			push();
			applyNarrow(narrowed);
			TypeP r = expr(x, want);
			pop();
			return r;
		};
		// `xs if c else []`: the empty literal takes the type of the other branch
		const bool emptyFirst = !expected && isEmptyLiteral(t->trueBranch);
		TypeP b = emptyFirst ? branch(t->falseBranch, neg, nullptr) : nullptr;
		TypeP a = branch(t->trueBranch, pos, emptyFirst && b->k != TK::Invalid ? b : expected);
		if (!b)
			b = branch(t->falseBranch, neg, !expected && isEmptyLiteral(t->falseBranch) && a->k != TK::Invalid ? a : expected);
		if (a->k == TK::Invalid || b->k == TK::Invalid)
			return tInvalid();
		if (expected && strictAssignable(a, expected) && strictAssignable(b, expected))
			return expected;
		if (TypeP j = strictJoin(a, b))
			return j;
		return tUnion({a, b});
	}
	case ExprType::LIST: return list(static_cast<ListExpr *>(e), expected);
	case ExprType::SET: return setLit(static_cast<SetExpr *>(e), expected);
	case ExprType::DICT: return dictLit(static_cast<DictExpr *>(e), expected);
	case ExprType::TUPLE: return tupleLit(static_cast<TupleExpr *>(e), expected);
	case ExprType::VECTOR: {
		TypeP el = nullptr;
		for (auto *x : static_cast<VectorExpr *>(e)->elements) {
			TypeP t = expr(x);
			if (t->k == TK::Invalid)
				continue;
			if (!t->isNum()) {
				err("type-mismatch", "a vector holds numbers, found " + t->str(), x->line, x->col, "", t->str());
				continue;
			}
			el = el ? (strictJoin(el, t) ? strictJoin(el, t) : tFloat()) : t;
		}
		if (expected && expected->k == TK::Vector && (!el || strictAssignable(el, expected->args[0])))
			return expected;
		if (!el)
			return expected && expected->k == TK::Vector ? expected : tInvalid();
		return tVector(el == tInt() ? tInt() : el);
	}
	case ExprType::COMPREHENSION: return comprehension(static_cast<CompExpr *>(e), expected);
	case ExprType::RANGE: {
		auto *r = static_cast<RangeExpr *>(e);
		bool anyFloat = false, unsure = false;
		for (Expr *x : {r->start, r->end, r->step})
			if (x) {
				TypeP t = strictEnumUnder(expr(x));
				if (t->k != TK::Invalid && !t->isNum() && t->k != TK::Bool)
					err("type-mismatch", "range bounds must be numbers, found " + t->str(), x->line, x->col, "", t->str());
				if (t->k == TK::Float) anyFloat = true;
				else if (t->k != TK::Int && t->k != TK::Bool && t->k != TK::BigInt) unsure = true;
			}
		return anyFloat ? tRangeOf(tFloat()) : unsure ? tRange() : tRangeOf(tInt());
	}
	case ExprType::INDEX: return index(static_cast<IndexExpr *>(e));
	case ExprType::SLICE: return tInvalid(); // only inside an IndexExpr
	case ExprType::GET: {
		getExpected = expected;
		return get(static_cast<GetExpr *>(e));
	}
	case ExprType::BINARY: {
		auto *b = static_cast<BinExpr *>(e);
		TypeP t = binary(b, expected);
		long long n = 0;
		if (b->op == TokenType::STAR && !b->unary && !b->res && b->left && b->left->type == ExprType::LIST && static_cast<ListExpr *>(b->left)->elements.size() == 1 && t && t->k == TK::List && foldInt(b->right, n) && n >= 1 && n <= 1024)
			b->repN = n;
		return t;
	}
	case ExprType::INC_DEC: {
		auto *i = static_cast<IncDecExpr *>(e);
		TypeP t = expr(i->expr);
		std::string cw;
		if (isConstTarget(i->expr, &cw))
			err("const-write", "cannot change '" + cw + "': it is const (ConstError at run time)", e->line, e->col, "", "const");
		if (i->expr->type == ExprType::VAR)
			killNarrow(static_cast<VarExpr *>(i->expr)->name);
		if (t->k == TK::Invalid || t->isNum() || t->k == TK::Fixed)
			return t;
		if (t->k == TK::Class) {
			const char *d = i->isIncrement ? "__increment__" : "__decrement__";
			if (findMethods(t->name, d) || findMethods(t->name, i->isIncrement ? "__plus__" : "__minus__"))
				return t;
		}
		err("operator-type", std::string("'") + (i->isIncrement ? "++" : "--") + "' needs a number, found " + t->str(), e->line, e->col, "", t->str());
		return tInvalid();
	}
	case ExprType::SPREAD: {
		auto *s = static_cast<SpreadExpr *>(e);
		return expr(s->expr);
	}
	case ExprType::LAMBDA: return lambda(static_cast<LambdaExpr *>(e), expected);
	case ExprType::CALL: return call(static_cast<CallExpr *>(e), expected);
	case ExprType::METHOD_CALL: return methodCall(static_cast<MethodCallExpr *>(e), expected);
	case ExprType::OMIT_MARKER_EXPR: return tAny("omit");
	}
	return tInvalid();
}

// a member that only a subclass has: how to get at it
std::string StrictTc::subclassHelp(const std::string &cls, const std::string &member, Expr *object) {
	std::string sub;
	for (auto &kv : classes)
		if (sub.empty() && kv.first != cls && !gen::instOf(kv.first) && descends(kv.first, cls) && (findField(kv.first, member) || findMethods(kv.first, member)))
			sub = kv.first;
	if (sub.empty())
		return "";
	const std::string v = object && object->type == ExprType::VAR ? static_cast<VarExpr *>(object)->name : "x";
	return "its subclass '" + sub + "' has it: `if " + v + " is " + sub + " as s: { ... s." + member + " ... }` (`is` alone does not change the type of `" + v + "`, `as` gives the checked value a name of type " + sub + ")";
}

// ------------------------------------------------------------------ literals
bool isEmptyLiteral(Expr *e) {
	switch (e->type) {
	case ExprType::LIST: return static_cast<ListExpr *>(e)->elements.empty();
	case ExprType::SET: return static_cast<SetExpr *>(e)->elements.empty();
	case ExprType::DICT: return static_cast<DictExpr *>(e)->items.empty();
	default: return false;
	}
}

// D198: a collection literal against a union (`list[int] | list[str] | int`) is checked against the member of its kind that it fits: the members of that
// kind are tried in declared order, quietly. Nothing fits, or the literal is empty (ambiguous): the last member of that kind, as before, which reports the error.
TypeP StrictTc::unionMemberFor(Expr *lit, TypeP expected, TK kind) {
	if (!expected || expected->k != TK::Union)
		return expected;
	std::vector<TypeP> mem;
	for (TypeP a : expected->args)
		if (a->k == kind)
			mem.push_back(a);
	if (mem.empty())
		return expected;
	if (mem.size() > 1 && !isEmptyLiteral(lit))
		for (TypeP m : mem) {
			int before = quietErrs;
			quiet++;
			if (kind == TK::List) list(static_cast<ListExpr *>(lit), m);
			else if (kind == TK::Set) setLit(static_cast<SetExpr *>(lit), m);
			else dictLit(static_cast<DictExpr *>(lit), m);
			quiet--;
			bool fits = quietErrs == before;
			quietErrs = before;
			if (fits)
				return m;
		}
	return mem.back();
}

TypeP StrictTc::list(ListExpr *e, TypeP expected) {
	if (expected && expected->k == TK::Any && expected->name.empty()) expected = tList(expected); // a literal for a library's `any`: each element is what it is
	if (expected && isStackArray(expected))
		return stackLiteral(e, expected);
	if (expected && (isBitset(expected) || isSpan(expected)))
		expected = nullptr; // a list literal is a list: the assignment reports the mismatch
	if (expected && expected->k == TK::Json)
		expected = tList(tJson()); // a list literal where json is wanted holds json values
	expected = unionMemberFor(e, expected, TK::List);
	TypeP want = expected && expected->k == TK::List ? expected->args[0] : nullptr;
	if (e->elements.empty()) {
		if (want)
			return expected;
		err("cannot-infer-type", "the element type of `[]` cannot be inferred", e->line, e->col, "", "empty list")
			.helps.push_back("write the type where the list is stored: `let xs: list[int] = []`, or pass it where a `list[int]` is expected");
		return tInvalid();
	}
	TypeP el = nullptr;
	bool bad = false;
	std::vector<TypeP> seenTypes;
	for (auto *x : e->elements) {
		if (want && x->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(x)->mode == CopyMode::REF) { // S15 F3: the VM refuses a reference in a typed list
			expr(static_cast<OwnershipExpr *>(x)->expr);
			err("type-mismatch", "a reference (@x) cannot be put in a list: a typed list holds values (the VM raises TypeError)", x->line, x->col, "", "reference value");
			bad = true;
			continue;
		}
		TypeP t = expr(x, want);
		if (t->k == TK::Invalid) {
			bad = true;
			continue;
		}
		if (isStackArray(t) || isBitset(t) || isOrdered(t)) {
			err("native-collection", "a " + t->str() + " cannot be an element of a list: version 1 keeps stack_array, bitset and ordered_map out of collections (the sharing rule would need a heap cell per element)", x->line, x->col, "", t->str())
				.helps.push_back("use a class with the fields, a flat list[T] indexed 3 * i + k, or a stack_array of a constant size of plain numbers");
			bad = true;
			continue;
		}
		if (want) {
			if (!strictAssignable(t, want))
				mismatch("put this in a " + expected->str(), t, want, x);
			continue;
		}
		if (!el) {
			el = t;
			seenTypes.push_back(t);
		} else if (el != t && isSimpleOrUnion(el) && isSimpleScalar(t) && allSimple(seenTypes)) { // S17: int, float, bool, str, None only: the element type is their union
			seenTypes.push_back(t);
			el = tUnion(seenTypes);
			continue;
		} else if (el != t) {
			err("cannot-infer-type", "the elements of this list have different types (" + el->str() + " and " + t->str() + ")", x->line, x->col, "", t->str())
				.helps.push_back("make them one type, or declare the list `list[" + el->str() + " | " + t->str() + "]`" + (el->isNum() && t->isNum() ? "; write 1.0 instead of 1 for a list of floats" : ""));
			bad = true;
		}
	}
	if (want)
		return expected;
	return bad || !el ? tInvalid() : tList(el);
}
TypeP StrictTc::setLit(SetExpr *e, TypeP expected) {
	expected = unionMemberFor(e, expected, TK::Set);
	TypeP want = expected && expected->k == TK::Set ? expected->args[0] : nullptr;
	if (e->elements.empty()) {
		if (want)
			return expected;
		err("cannot-infer-type", "the element type of `{,}` cannot be inferred", e->line, e->col, "", "empty set")
			.helps.push_back("write the type where the set is stored: `let s: set[int] = {,}`");
		return tInvalid();
	}
	TypeP el = nullptr;
	bool bad = false;
	for (auto *x : e->elements) {
		TypeP t = expr(x, want);
		if (t->k == TK::Invalid) {
			bad = true;
			continue;
		}
		if (want) {
			if (!strictAssignable(t, want))
				mismatch("put this in a " + expected->str(), t, want, x);
			continue;
		}
		if (!el)
			el = t;
		else if (el != t) {
			err("cannot-infer-type", "the elements of this set have different types (" + el->str() + " and " + t->str() + ")", x->line, x->col, "", t->str());
			bad = true;
		}
	}
	if (want)
		return expected;
	return bad || !el ? tInvalid() : tSet(el);
}
TypeP StrictTc::dictLit(DictExpr *e, TypeP expected) {
	if (expected && isOrdered(expected)) {
		for (auto &kv : e->items) { expr(kv.first); expr(kv.second); }
		err("type-mismatch", "a dict literal is a dict, not an " + expected->str() + ": make the map with `ordered_map[K, V]()` and fill it with `m[k] = v`", e->line, e->col, "", "dict literal")
			.helps.push_back("an ordered_map keeps its keys sorted; a dict keeps insertion order");
		return tInvalid();
	}
	if (expected && expected->k == TK::Any && expected->name.empty()) expected = tDict(expected, expected); // (as in a list)
	if (expected && expected->k == TK::Json)
		expected = tDict(tStr(), tJson());
	expected = unionMemberFor(e, expected, TK::Dict);
	TypeP wk = expected && expected->k == TK::Dict ? expected->args[0] : nullptr;
	TypeP wv = expected && expected->k == TK::Dict ? expected->args[1] : nullptr;
	if (e->items.empty()) {
		if (wk)
			return expected;
		err("cannot-infer-type", "the key and value types of `{}` cannot be inferred", e->line, e->col, "", "empty dict")
			.helps.push_back("write the type where the dict is stored: `let d: dict[str, int] = {}`");
		return tInvalid();
	}
	TypeP kt = nullptr, vt = nullptr;
	bool bad = false;
	std::vector<TypeP> seenVals;
	for (auto &kv : e->items) {
		TypeP k = expr(kv.first, wk), v = expr(kv.second, wv);
		if (k->k == TK::Invalid || v->k == TK::Invalid) {
			bad = true;
			continue;
		}
		if (wk) {
			if (!strictAssignable(k, wk))
				mismatch("use this key in a " + expected->str(), k, wk, kv.first);
			if (!strictAssignable(v, wv))
				mismatch("use this value in a " + expected->str(), v, wv, kv.second);
			continue;
		}
		if (!kt) {
			kt = k;
			vt = v;
			seenVals.push_back(v);
		} else {
			if (kt != k) {
				err("cannot-infer-type", "the keys of this dict have different types (" + kt->str() + " and " + k->str() + ")", kv.first->line, kv.first->col, "", k->str());
				bad = true;
			}
			if (vt != v && isSimpleOrUnion(vt) && isSimpleScalar(v) && allSimple(seenVals)) { // S17: scalar values of several types: the value type is their union
				seenVals.push_back(v);
				vt = tUnion(seenVals);
			} else if (vt != v) {
				err("cannot-infer-type", "the values of this dict have different types (" + vt->str() + " and " + v->str() + ")", kv.second->line, kv.second->col, "", v->str())
					.helps.push_back("declare the dict `dict[" + kt->str() + ", " + vt->str() + " | " + v->str() + "]`");
				bad = true;
			}
		}
	}
	if (wk)
		return expected;
	return bad || !kt ? tInvalid() : tDict(kt, vt);
}
TypeP StrictTc::tupleLit(TupleExpr *e, TypeP expected) {
	std::vector<TypeP> el;
	bool bad = false;
	for (size_t k = 0; k < e->elements.size(); k++) {
		TypeP want = expected && expected->k == TK::Tuple && k < expected->args.size() ? expected->args[k] : nullptr;
		TypeP t = expr(e->elements[k], want);
		if (t->k == TK::Invalid)
			bad = true;
		el.push_back(want && strictAssignable(t, want) ? want : t);
	}
	if (bad)
		return tInvalid();
	return tTuple(el);
}

TypeP StrictTc::comprehension(CompExpr *c, TypeP expected) {
	if (expected && expected->k == TK::Json && !c->valueExpr && c->typeToken == TokenType::LBRACKET)
		expected = tList(tJson()); // as a list literal: where json is wanted the elements are json values
	push();
	std::vector<TypeP> vts;
	auto bindVars = [&](const std::string &names, Expr *iterable) {
		TypeP it = expr(iterable);
		std::vector<std::string> vs;
		size_t p = 0;
		while (true) {
			size_t q = names.find(',', p);
			vs.push_back(names.substr(p, q == std::string::npos ? q : q - p));
			if (q == std::string::npos)
				break;
			p = q + 1;
		}
		std::vector<TypeP> types(vs.size(), tInvalid());
		if (it->k != TK::Invalid) {
			if (vs.size() == 1) {
				TypeP el = strictIterElem(it);
				if (!el) {
					{ Diagnostic &d = err("bad-subscript", "cannot loop over a value of type " + it->str(), iterable->line, iterable->col, "", it->str()); if (it->k == TK::Json) d.helps.push_back("narrow it first: `if v is dict as d:`, `is list as l`, `is int as n`, ... (docs/json-type.md)"); }
					el = tInvalid();
				}
				types[0] = el;
			} else if (it->k == TK::Dict && vs.size() == 2) {
				types[0] = it->args[0];
				types[1] = it->args[1];
			} else {
				TypeP el = strictIterElem(it);
				if (el && el->k == TK::Tuple && !el->flex && el->args.size() == vs.size())
					types = el->args;
				else if (el && el->k == TK::List)
					types.assign(vs.size(), el->args[0]);
				else
					err("bad-subscript", "cannot unpack the elements of " + it->str() + " into " + std::to_string(vs.size()) + " variables", iterable->line, iterable->col, "", it->str());
			}
		}
		for (size_t k = 0; k < vs.size(); k++) {
			VarInfo vi;
			vi.type = types[k];
			declare(vs[k], vi);
			vts.push_back(types[k]);
			if (dumping && !quiet)
				dumpLocals[curFn].push_back({c->line, "for " + vs[k] + ": " + types[k]->str()});
		}
	};
	int scopes = 1; // the filter `if y is not None` holds for everything after it
	auto narrowBy = [&](Expr *cond) {
		checkCondition(cond);
		std::map<std::string, TypeP> pos, neg;
		narrowFor(cond, pos, neg);
		push();
		scopes++;
		applyNarrow(pos);
	};
	bindVars(c->varName, c->iterable);
	if (c->filter)
		narrowBy(c->filter);
	for (auto &cl : c->rest) {
		if (!cl.var.empty())
			bindVars(cl.var, cl.iterable);
		else
			narrowBy(cl.cond);
	}
	c->varStys = vts;
	TypeP wantEl = nullptr;
	if (expected && (expected->k == TK::List || expected->k == TK::Set))
		wantEl = expected->args[0];
	TypeP result = tInvalid();
	TypeP et = expr(c->expression, c->valueExpr ? (expected && expected->k == TK::Dict ? expected->args[0] : nullptr) : wantEl);
	if (c->valueExpr) {
		TypeP vt = expr(c->valueExpr, expected && expected->k == TK::Dict ? expected->args[1] : nullptr);
		if (et->k != TK::Invalid && vt->k != TK::Invalid)
			result = tDict(et, vt);
		if (expected && expected->k == TK::Dict && result->k != TK::Invalid && strictAssignable(et, expected->args[0]) && strictAssignable(vt, expected->args[1]))
			result = expected;
	} else if (c->typeToken == TokenType::LBRACKET || c->typeToken == TokenType::LBRACE) {
		if (et->k != TK::Invalid) {
			result = c->typeToken == TokenType::LBRACKET ? tList(et) : tSet(et);
			if (wantEl && strictAssignable(et, wantEl) && expected->k == (c->typeToken == TokenType::LBRACKET ? TK::List : TK::Set) && expected->name.empty())
				result = expected;
		}
	} else if (et->k != TK::Invalid) {
		result = tVarTuple(et); // `(x for x in xs)`: a tuple whose length is a run-time fact
	}
	while (scopes--)
		pop();
	return result;
}

// ------------------------------------------------------------------ index, slice, fields
TypeP StrictTc::index(IndexExpr *e) {
	TypeP base = unbound(expr(e->base));
	if (base->k == TK::Var) {
		refuseVar(base, "an index", e);
		if (e->index) expr(e->index);
		return tInvalid();
	}
	if (e->index && e->index->type == ExprType::SLICE) {
		auto *s = static_cast<SliceExpr *>(e->index);
		for (Expr *x : {s->start, s->end, s->step})
			if (x) {
				TypeP t = strictEnumUnder(expr(x));
				if (t->k != TK::Invalid && t->k != TK::Int)
				{
					Diagnostic &d = err("bad-subscript", "a slice bound must be an int, found " + t->str(), x->line, x->col, "", t->str());
					if (t->k == TK::BigInt)
						d.helps.push_back("a bigint never becomes an int by itself, even when its value is small: write `int(x)` (it raises OverflowError when the value does not fit 64 bits)");
				}
			}
		e->index->sty = tSlice();
		if (base->k == TK::Invalid)
			return base;
		if (isStackArray(base) || isBitset(base) || isSpan(base) || isOrdered(base)) {
			err("native-operation", "a " + base->str() + " cannot be sliced (a slice has a run-time length)", e->line, e->col, "", base->str()).helps.push_back("use `a.to_list()[a:b]` for a copy");
			return tInvalid();
		}
		if (base->k == TK::Class) { // a class with `__at__(s: slice)`: the VM hands it the slice object
			auto *ms = findMethods(base->name, "__at__");
			if (ms)
				for (auto &m : *ms)
					if (!m->params.empty() && strictAssignable(tSlice(), m->params[0].type)) {
						e->res = newRes(Resolved::Magic, "__at__", m->owner, m->decl, m->index);
						return m->ret;
					}
			err("bad-subscript", ms ? "no __at__ of class '" + base->name + "' takes a slice" : "class '" + base->name + "' cannot be sliced: it has no __at__", e->index->line, e->index->col, "", "slice")
				.helps.push_back("declare `__at__(s: slice)`");
			return tInvalid();
		}
		if (base->k == TK::List || base->k == TK::Str || base->k == TK::Vector || base->k == TK::Bytes)
			return base;
		if (base->k == TK::Range)
			return tList(tInt());
		if (base->k == TK::Tuple) { // the length of a slice is a run-time fact
			if (base->flex)
				return base;
			TypeP el = strictIterElem(base);
			return el ? tVarTuple(el) : tInvalid();
		}
		if (base->hasNone())
			err("possibly-none", "cannot slice a value that may be None (" + base->str() + ")", e->line, e->col, "", base->str()).helps.push_back("test `x is not None` first");
		else
			err("bad-subscript", "a " + base->str() + " cannot be sliced", e->line, e->col, "", base->str());
		return tInvalid();
	}
	TypeP idx = expr(e->index, base->k == TK::Dict ? base->args[0] : nullptr);
	if (base->k == TK::Invalid)
		return base;
	if (isStackArray(base) || isBitset(base))
		stackIndexCheck(e, base);
	if (idx->k == TK::Range && (base->k == TK::List || base->k == TK::Str || base->k == TK::Vector || base->k == TK::Bytes)) {
		if (isStackArray(base) || isBitset(base) || isSpan(base)) {
			err("native-operation", "a " + base->str() + " cannot be sliced (a slice has a run-time length)", e->line, e->col, "", base->str()).helps.push_back("use `a.to_list()[a..b]` for a copy");
			return tInvalid();
		}
		return base; // `xs[0..mid]` is a slice by a range
	}
	switch (base->k) {
	case TK::List:
	case TK::Vector:
	case TK::Range:
	case TK::Bytes:
	case TK::Str:
	case TK::Tuple: {
		if (idx->k != TK::Invalid && strictEnumUnder(idx)->k != TK::Int && idx->k != TK::Bool)
		{
			Diagnostic &d = err("bad-subscript", "an index must be an int, found " + idx->str(), e->index->line, e->index->col, "", idx->str());
			if (idx->k == TK::BigInt)
				d.helps.push_back("a bigint never becomes an int by itself, even when its value is small: write `int(x)` (it raises OverflowError when the value does not fit 64 bits)");
		}
		if (base->k == TK::Str)
			return tStr();
		if (base->k == TK::Bytes)
			return tFixed("uint8");
		if (base->k == TK::Range) // a float range (S22) holds floats; a bare `range` is unknown, as before
			return base->args.size() == 1 && base->args[0]->k == TK::Float ? tFloat() : tInt();
		if (base->k == TK::Tuple) {
			if (base->flex)
				return base->args[0];
			Expr *ie = e->index;
			bool neg = false;
			long long v = 0;
			if (ie->type == ExprType::NUMBER && !static_cast<NumberExpr *>(ie)->isFloat)
				v = (long long)static_cast<NumberExpr *>(ie)->val;
			else if (ie->type == ExprType::BINARY && static_cast<BinExpr *>(ie)->unary && static_cast<BinExpr *>(ie)->right->type == ExprType::NUMBER) {
				v = (long long)static_cast<NumberExpr *>(static_cast<BinExpr *>(ie)->right)->val;
				neg = true;
			} else
				return strictIterElem(base) ? strictIterElem(base) : tInvalid();
			long long n = (long long)base->args.size();
			long long at = neg ? n - v : v;
			if (at < 0 || at >= n) {
				err("bad-subscript", "the index " + std::string(neg ? "-" : "") + std::to_string(v) + " is outside " + base->str(), e->index->line, e->index->col, "", "out of range");
				return tInvalid();
			}
			return base->args[(size_t)at];
		}
		return base->args[0];
	}
	case TK::Dict:
		if (idx->k != TK::Invalid && !strictAssignable(idx, base->args[0]))
			mismatch("use this key on a " + base->str(), idx, base->args[0], e->index);
		return base->args[1];
	case TK::Module: {
		auto mit = base->name.compare(0, 5, "file:") == 0 ? modules.find(base->name.substr(5)) : modules.end();
		if (mit != modules.end() && !mit->second && e->index && e->index->type == ExprType::STRING) { // a module that is not strict
			privateDynName(static_cast<StringExpr *>(e->index)->val, base->name.substr(5), e->index->line, e->index->col);
			return tInvalid();
		}
		if (mit == modules.end() || !mit->second || !e->index || e->index->type != ExprType::STRING) {
			err("bad-subscript", "a module can only be indexed by a string literal naming one of its names", e->line, e->col, "", base->str());
			return tInvalid();
		}
		const std::string &key = static_cast<StringExpr *>(e->index)->val;
		auto &mod = mit->second;
		if (mod && privateModuleName(*mod, key, base->name.substr(5), e->index->line, e->index->col))
			return tInvalid();
		if (mod->globals.count(key))
			return mod->globals[key];
		if (mod->funcs.count(key) && mod->funcs[key].size() == 1)
			return mod->funcs[key][0]->type;
		if (mod->classes.count(key)) {
			classes[key] = mod->classes[key];
			return tClassObj(key);
		}
		err("no-such-member", "the module \"" + base->name.substr(5) + "\" has no name '" + key + "' with a strict type", e->index->line, e->index->col, key, "unknown");
		return tInvalid();
	}
	case TK::Class: {
		auto *ms = findMethods(base->name, "__at__");
		if (!ms) {
			err("bad-subscript", "class '" + base->name + "' cannot be indexed: it has no __at__", e->line, e->col, "", base->str());
			return tInvalid();
		}
		bool dyn;
		if (FuncInfo *m = overloadFor(*ms, "__at__", idx, e->line, e->col, dyn)) {
			auto *r = newRes(Resolved::Magic, "__at__", m->owner, m->decl, m->index);
			r->atRunTime = dyn;
			e->res = r;
			return m->ret;
		}
		err("bad-subscript", "no __at__ of class '" + base->name + "' takes an index of type " + idx->str(), e->index->line, e->index->col, "", idx->str());
		return tInvalid();
	}
	default:
		if (base->hasNone())
			err("possibly-none", "cannot index a value that may be None (" + base->str() + ")", e->line, e->col, "", base->str()).helps.push_back("test `x is not None` first");
		else
			{ Diagnostic &d = err("bad-subscript", "a " + base->str() + " cannot be indexed", e->line, e->col, "", base->str()); if (base->k == TK::Json) d.helps.push_back("narrow it first: `if v is dict as d:`, `is list as l`, `is int as n`, ... (docs/json-type.md)"); }
		return tInvalid();
	}
}

// a built-in or library function used as a value: its signature row that fits the function type the context wants (`function[(int) -> int]` takes `abs`);
// with no such context the function must have exactly ONE signature (ruling 2026-12-19: `let f = length`, `Math.Sqrt` as an argument), typed from that row
TypeP StrictTc::rowAsValue(const std::string &scope, const std::string &name, TypeP expected) {
	std::function<bool(TypeP)> concrete = [&](TypeP t) {
		if (!t || t->k == TK::Invalid)
			return false;
		if (t->k == TK::Any)
			return t->name == "num" || t->name == "xnum" || t->name == "sized"; // shown below as int | float (num) or kept (sized)
		for (TypeP a : t->args)
			if (!concrete(a))
				return false;
		return !t->ret || concrete(t->ret);
	};
	auto valueType = [&](TypeP t) { return t->k == TK::Any && (t->name == "num" || t->name == "xnum") ? tUnion({tInt(), tFloat()}) : t; };
	std::vector<TypeP> cands; // the non-variadic rows as function types; a row that is a prefix of a longer one with the same result (optional parameters) is dropped
	bool variadic = false;
	for (const SigRow *r : strictRows(scope, name)) {
		if (r->variadic) {
			if (expected && expected->k == TK::Func && r->params.size() == 1 && r->params[0]->k == TK::Any && r->params[0]->name.empty() && r->ret && r->ret->k == TK::None && strictAssignable(tNone(), expected->ret))
				return tFunc(expected->args, tNone());
			variadic = true;
			continue;
		}
		bool ok = r->ret && concrete(r->ret);
		for (size_t k = 0; k < r->params.size(); k++)
			ok = ok && concrete(r->params[k]);
		if (!ok)
			continue;
		std::vector<TypeP> ps;
		ps.reserve(r->params.size());
		for (TypeP p : r->params)
			ps.push_back(valueType(p));
		TypeP ft = tFunc(ps, valueType(r->ret));
		if (scope.empty() && expected && expected->k == TK::Func && expected->args.size() == ft->args.size())
			ft = tFunc(ft->args, strictNumResult(name, expected->args, ft->ret));
		if (expected && expected->k == TK::Func && expected->args.size() == ft->args.size() && strictAssignable(ft->ret, expected->ret)) {
			bool fits = true;
			for (size_t k = 0; k < ft->args.size(); k++)
				fits = fits && strictAssignable(expected->args[k], ft->args[k]);
			if (fits)
				return tFunc(expected->args, ft->ret); // the parameter types the context wants (`float` for a row that takes any number)
		}
		cands.push_back(ft);
	}
	if (variadic)
		return nullptr;
	for (size_t i = 0; i < cands.size(); i++)
		for (size_t j = 0; j < cands.size(); j++)
			if (i != j && cands[i]->args.size() < cands[j]->args.size() && cands[i]->ret->str() == cands[j]->ret->str()) {
				bool prefix = true;
				for (size_t k = 0; k < cands[i]->args.size(); k++)
					prefix = prefix && cands[i]->args[k]->str() == cands[j]->args[k]->str();
				if (prefix) {
					cands.erase(cands.begin() + i);
					i--;
					break;
				}
			}
	return cands.size() == 1 ? cands[0] : nullptr;
}

// the static type of a reflection value (design R19): the tables of names have a type; the values a class or an object holds are the `json` value type (docs/json-type.md),
// narrowed with `is list as l` / `is dict as d` before use (ruling 2026-12-19)
static TypeP reflectionType(const std::string &name) {
	static const std::map<std::string, TypeP> refl = {
		{"__class_name__", tStr()}, {"__mro__", tList(tStr())}, {"__parents__", tVarTuple(tStr())}, {"__var_names__", tSet(tStr())}, {"__ordered_var_names__", tList(tStr())}, {"__function_count__", tInt()}, {"__var_count__", tInt()}, {"__all_count__", tInt()},
		{"__all_names__", tSet(tStr())}, {"__function_names__", tDict(tStr(), tList(tStr()))}, {"__variable_names__", tDict(tStr(), tDict(tStr(), tList(tStr())))},
		{"__var_values__", tJson()}, {"__var_pairs__", tJson()}, {"__var_reverse_pairs__", tJson()}, {"__variable_pairs__", tDict(tStr(), tDict(tStr(), tJson()))}};
	auto r = refl.find(name);
	return r == refl.end() ? nullptr : r->second;
}

TypeP StrictTc::get(GetExpr *g) {
	TypeP ot = unbound(expr(g->object));
	if (ot->k == TK::Invalid)
		return ot;
	if (refuseVar(ot, "the member '" + g->name + "'", g))
		return tInvalid();
	if (ot->k == TK::Module && ot->name.compare(0, 5, "file:") == 0) {
		auto mit = modules.find(ot->name.substr(5));
		auto mod = mit == modules.end() ? nullptr : mit->second;
		if (!mod) {
			privateDynName(g->name, ot->name.substr(5), g->line, g->col);
			return tInvalid();
		}
		if (privateModuleName(*mod, g->name, ot->name.substr(5), g->line, g->col))
			return tInvalid();
		if (mod->globals.count(g->name))
			return mod->globals[g->name];
		if (mod->funcs.count(g->name) && mod->funcs[g->name].size() == 1)
			return mod->funcs[g->name][0]->type;
		if (mod->classes.count(g->name)) {
			classes[g->name] = mod->classes[g->name];
			return tClassObj(g->name);
		}
		err("no-such-member", "the module \"" + ot->name.substr(5) + "\" has no name '" + g->name + "' with a strict type", g->line, g->col, g->name, "unknown");
		return tInvalid();
	}
	if (ot->k == TK::Module) {
		auto &consts = strictModuleConstants(ot->name);
		auto it = consts.find(g->name);
		if (it != consts.end())
			return it->second;
		if (g->name.size() > 4 && g->name.compare(0, 2, "__") == 0 && strictRows("@" + ot->name, g->name).empty())
			if (TypeP rt = reflectionType(g->name))
				return rt; // `Math.__function_names__`: the same tables as for a class (what the VM gives a library)
		if (!strictRows("@" + ot->name, g->name).empty()) {
			if (TypeP ft = rowAsValue("@" + ot->name, g->name, getExpected)) {
				g->res = newRes(Resolved::ModuleFunction, g->name, ot->name);
				return ft;
			}
			err("unsupported-in-strict", "the library function '" + ot->name + "." + g->name + "' has several signatures: it cannot be used as a value", g->line, g->col, g->name, "library function").helps.push_back("wrap it in a lambda: `define lambda function(x: T) -> R: { return " + ot->name + "." + g->name + "(x) }`");
		}
		else
			err("no-such-member", "the library '" + ot->name + "' has no '" + g->name + "' with a strict signature", g->line, g->col, g->name, "unknown");
		return tInvalid();
	}
	if (ot->k == TK::ClassObj || ot->k == TK::Class) {
		ClassData *cd = findClass(ot->name);
		if (!cd && ot->k == TK::Class && ot->name == "object" && !(g->name.size() > 4 && g->name.compare(0, 2, "__") == 0)) {
			err("unnarrowed-object", "'." + g->name + "' on an `object()`: its class is not known; narrow it first with `if o is C as v:`", g->line, g->col, g->name, "object()")
				.helps.push_back("the VM looks the member up by name at run time; a strict file asks `if o is C as v:` and uses `v`");
			return tInvalid();
		}
		if (!cd && ot->k == TK::Class && strictOpaqueClass(ot->name)) { // a property of a library object (the kit's `properties`)
			bool ro = false;
			if (TypeP pt = strictLibField(ot->name, g->name, &ro)) {
				if (ro && g == assignTargetNode)
					err("const-write", "'" + g->name + "' is a read-only property of " + ot->name, g->line, g->col, g->name, "read-only");
				return pt;
			}
		}
		if (!cd)
			return tInvalid();
		std::string where;
		const FieldInfo *f = findField(ot->name, g->name, &where);
		if (!f && g->name.size() > 4 && g->name.compare(0, 2, "__") == 0 && !findMethods(ot->name, g->name)) { // reflection (design R19): static tables of names
			if (TypeP rt = reflectionType(g->name))
				return rt;
			if (g->name == "__super__") { // the first parent class; a class with no parent raises AttributeError at run time
				ClassData *pd = cd->parents.empty() ? nullptr : findClass(cd->parents[0]);
				if (pd)
					return tClassObj(pd->name);
				err("no-such-member", "class '" + ot->name + "' has no parent class: `__super__` raises AttributeError", g->line, g->col, g->name, "no parent");
				return tInvalid();
			}
			err("no-signature", "the reflection value '" + g->name + "' has no static type (its length or its value types depend on run-time values)", g->line, g->col, g->name, "no signature");
			return tInvalid();
		}
		if (ot->k == TK::ClassObj && cd->isEnum && !f) {
			err("no-such-member", "the enum '" + ot->name + "' has no member '" + g->name + "'", g->line, g->col, g->name, "no such member");
			return tInvalid();
		}
		if (f) {
			if (!accessible(f->access, where)) {
				err("access-violation", std::string("'") + g->name + "' is " + (f->access == AccessLevel::PRIVATE ? "private" : "protected") + " in class '" + where + "'", g->line, g->col, g->name, f->access == AccessLevel::PRIVATE ? "private" : "protected")
					.helps.push_back(f->access == AccessLevel::PRIVATE ? "only methods of '" + where + "' may use it" : "only methods of '" + where + "' and its subclasses may use it");
				return f->type ? f->type : tInvalid();
			}
			if (ot->k == TK::ClassObj && cd->isEnum) {
				g->res = newRes(Resolved::EnumMember, g->name, where);
			}
			return f->type ? (ot->k == TK::Class ? pathNarrowed(g, f->type) : f->type) : tInvalid();
		}
		if (g == assignTargetNode) { // a store: adding a field (S0009) or replacing a method (S0010) is refused for every receiver of a known class
			if (findMethods(ot->name, g->name))
				err("method-assignment", "'" + g->name + "' is a method of '" + ot->name + "': assigning it replaces the method on this object", g->line, g->col, g->name)
					.helps.push_back("methods cannot be replaced in a strict file; call it, or keep the function in a field declared with a function type");
			else
				err("undeclared-field-assignment", "class '" + ot->name + "' does not declare a field '" + g->name + "': this assignment would add one", g->line, g->col, g->name)
					.helps.push_back("declare it in the class body (`let self." + g->name + ": T = value`) or in the constructor");
			return tInvalid();
		}
		if (auto *ms = findMethods(ot->name, g->name)) {
			std::string mw;
			findMethods(ot->name, g->name, &mw);
			// a method as a value (ruling 2026-12-19): `t.get` is a function bound to t, `T.get` takes the instance as its first argument (the VM does the same)
			if (ms->size() == 1 && (*ms)[0]->type && accessible((*ms)[0]->access, mw)) {
				if (ot->k == TK::Class) {
					g->res = newRes(Resolved::BoundMethod, g->name, ot->name, (*ms)[0]->decl, (*ms)[0]->index);
					recordSelfWrites(g, ot->name, g->name);
					return (*ms)[0]->type;
				}
				std::vector<TypeP> ps{tClass(ot->name)};
				for (TypeP a : (*ms)[0]->type->args)
					ps.push_back(a);
				g->res = newRes(Resolved::UnboundMethod, g->name, ot->name, (*ms)[0]->decl, (*ms)[0]->index);
				recordSelfWrites(g, ot->name, g->name);
				return tFunc(ps, (*ms)[0]->type->ret ? (*ms)[0]->type->ret : tInvalid());
			}
			if (ms->size() > 1)
				err("overload-resolution", "'" + g->name + "' has several overloads: it cannot be used as a value", g->line, g->col, g->name, "overloaded")
					.helps.push_back("wrap the overload you want in a lambda: `define lambda function(x: T) -> R: { return obj." + g->name + "(x) }`");
			else
				err("access-violation", "'" + g->name + "' is not accessible here", g->line, g->col, g->name, "method");
			return tInvalid();
		}
		std::vector<std::string> names;
		for (auto &c : mro(ot->name))
			if (ClassData *x = findClass(c)) {
				for (auto &kv : x->fields)
					names.push_back(kv.first);
				for (auto &kv : x->methods)
					names.push_back(kv.first);
			}
		std::string guess = closestMatch(g->name, names);
		Diagnostic &d = err("no-such-member", "class '" + ot->name + "' has no field '" + g->name + "'", g->line, g->col, g->name, "no such field");
		const std::string sub = subclassHelp(ot->name, g->name, g->object);
		if (!sub.empty())
			d.helps.push_back(sub);
		else if (!guess.empty())
			d.helps.push_back("did you mean '" + guess + "'?");
		return tInvalid();
	}
	if (ot->k == TK::Union && !ot->hasNone() && g != assignTargetNode) { // ruling 2026-12-19: a read without narrowing when every class of the union has this field, with the same type
		TypeP common = nullptr;
		bool ok = !ot->args.empty();
		for (TypeP a : ot->args) {
			const FieldInfo *f = a->k == TK::Class && findClass(a->name) ? findField(a->name, g->name, nullptr) : nullptr;
			std::string where;
			if (f)
				findField(a->name, g->name, &where);
			ok = ok && f && f->type && !f->isStatic && accessible(f->access, where) && (!common || common == f->type);
			if (!ok)
				break;
			common = f->type;
		}
		if (ok && common)
			return common;
	}
	if (ot->hasNone() && ot->k == TK::Union) {
		err("possibly-none", "'." + g->name + "' on a value that may be None (" + ot->str() + ")", g->line, g->col, g->name, "may be None")
			.helps.push_back("test `x is not None` first");
		return tInvalid();
	}
	err("no-such-member", "a " + ot->str() + " has no field '" + g->name + "'", g->line, g->col, g->name, ot->str())
		.helps.push_back("built-in types have methods, not fields: call `" + g->name + "()` if it is one");
	return tInvalid();
}

TypeP StrictTc::lambda(LambdaExpr *l, TypeP expected) {
	std::vector<TypeP> pts;
	for (size_t i = 0; i < l->params.size(); i++) {
		auto &p = l->params[i];
		TypeP t = p.spec || p.written ? resolveSpec(p.spec.get(), p.type, true, p.line, p.col, "parameter '" + p.name + "' of the lambda") : tInvalid();
		// a lambda handed to a function-typed parameter may leave its types out only in dynamic files; strict files write them
		p.sty = t;
		pts.push_back(t);
	}
	TypeP ret = l->retWritten ? resolveSpec(l->returnSpec.get(), l->returnType, true, l->line, l->col, "the result of the lambda") : tInvalid();
	l->retSty = ret;
	TypeP ft = tFunc(pts, ret);
	// the body sees only globals and what its capture list names
	auto caps = captureVars(l->captures, l->params, l->body, l->line, l->col);
	FnCtx saved = fn;
	auto savedScopes = std::move(scopes); // moved, not copied: pointers into the outer scopes stay valid
	auto savedNarrows = std::move(narrows);
	scopes.assign(1, savedScopes[0]);
	narrows.assign(1, Narrow());
	fn = FnCtx();
	fn.name = "lambda";
	assignedIn(l->body, fn.assigned);
	fn.isLambda = true;
	fn.ret = ret;
	std::vector<TypeP> collected;
	if (l->spawnBody && !l->retWritten)
		fn.retCollect = &collected;
	push();
	for (size_t i = 0; i < l->params.size(); i++) {
		auto &p = l->params[i];
		VarInfo vi;
		vi.kind = VarInfo::Param;
		vi.type = p.isVariadic ? tVarTuple(pts[i]) : p.isKwargs ? tDict(tStr(), pts[i]) : pts[i];
		vi.isConst = p.isConst;
		declare(p.name, vi);
	}
	for (auto &cv : caps)
		declare(cv.first, cv.second);
	std::string saveCur = curFn;
	for (auto &p : l->params)
		if (p.defaultValue) {
			expr(p.defaultValue, p.sty);
			if (p.sty && p.sty->k != TK::Invalid)
				checkAgainst(p.defaultValue, p.sty, "use as the default of '" + p.name + "'");
		}
	block(l->body, false);
	if (ret->k != TK::None && ret->k != TK::Invalid && !blockLeaves(l->body))
		err("missing-return-value", "the lambda is declared `-> " + ret->str() + "` but can reach its end without returning a value", l->line, l->col, "", "may fall off the end");
	pop();
	curFn = saveCur;
	savedScopes[0] = std::move(scopes[0]);
	scopes = std::move(savedScopes);
	narrows = std::move(savedNarrows);
	fn = saved;
	(void)expected;
	if (!collected.empty()) { // `spawn<<>>` body that returns a value: its result type is that of its returns
		TypeP r = collected[0];
		for (TypeP t : collected) {
			TypeP j = strictJoin(r, t);
			r = j ? j : tUnion({r, t});
		}
		l->retSty = r;
		ft = tFunc(pts, r);
	}
	return ft;
}

// ------------------------------------------------------------------ operators
static int numRank(TypeP t) { return t->k == TK::Bool ? 1 : t->k == TK::Int ? 1 : t->k == TK::BigInt ? 2 : t->k == TK::Float ? 3 : 0; }
const char *opText(TokenType op) {
	switch (op) {
	case TokenType::PLUS: return "+";
	case TokenType::MINUS: return "-";
	case TokenType::STAR: return "*";
	case TokenType::SLASH: return "/";
	case TokenType::FLOOR_DIV: return "//";
	case TokenType::MOD: return "%";
	case TokenType::POW: return "**";
	case TokenType::BITWISE_AND: return "&&";
	case TokenType::BITWISE_OR: return "||";
	case TokenType::BITWISE_XOR: return "^^";
	case TokenType::BITWISE_SHL: return "<<";
	case TokenType::BITWISE_SHR: return ">>";
	case TokenType::LT: return "<";
	case TokenType::GT: return ">";
	case TokenType::LTE: return "<=";
	case TokenType::GTE: return ">=";
	case TokenType::AND: return "and";
	case TokenType::OR: return "or";
	case TokenType::XOR: return "xor";
	case TokenType::NAND: return "nand";
	case TokenType::NOR: return "nor";
	case TokenType::NXOR: return "nxor";
	case TokenType::EQ: return "==";
	case TokenType::NEQ: return "!=";
	case TokenType::STRICT_EQ: return "===";
	case TokenType::STRICT_NEQ: return "!==";
	case TokenType::IS: return "is";
	case TokenType::IS_NOT: return "is not";
	case TokenType::IS_IN: return "is in";
	case TokenType::IS_NOT_IN: return "is not in";
	case TokenType::NOT: return "!";
	case TokenType::BITWISE_NOT: return "!!";
	default: return "?";
	}
}
static const char *dunderFor(TokenType op) {
	switch (op) {
	case TokenType::PLUS: return "__plus__";
	case TokenType::MINUS: return "__minus__";
	case TokenType::STAR: return "__times__";
	case TokenType::SLASH: return "__divide__";
	case TokenType::FLOOR_DIV: return "__int_divide__";
	case TokenType::MOD: return "__modulo__";
	case TokenType::POW: return "__power__";
	case TokenType::BITWISE_AND: return "__bit_and__";
	case TokenType::BITWISE_OR: return "__bit_or__";
	case TokenType::BITWISE_XOR: return "__bit_xor__";
	case TokenType::BITWISE_SHL: return "__bit_shl__";
	case TokenType::BITWISE_SHR: return "__bit_shr__";
	case TokenType::XOR: return "__xor__";
	case TokenType::NXOR: return "__nxor__";
	case TokenType::NAND: return "__nand__";
	case TokenType::NOR: return "__nor__";
	default: return nullptr;
	}
}
static const char *inplaceFor(TokenType op) {
	switch (op) {
	case TokenType::PLUS: return "__plus_eq__";
	case TokenType::MINUS: return "__minus_eq__";
	case TokenType::STAR: return "__times_eq__";
	case TokenType::SLASH: return "__divide_eq__";
	case TokenType::MOD: return "__modulo_eq__";
	case TokenType::POW: return "__power_eq__";
	case TokenType::FLOOR_DIV: return "__int_divide_eq__";
	default: return nullptr;
	}
}

// the operator method that takes this operand, chosen as for a call
FuncInfo *StrictTc::overloadFor(const std::vector<std::shared_ptr<FuncInfo>> &ms, const std::string &name, TypeP arg, int line, int col, bool &atRunTime, Expr *operand) {
	atRunTime = false;
	bool fits = false;
	for (auto &m : ms)
		fits = fits || (!m->params.empty() && strictAssignable(arg, m->params[0].type));
	if (!fits)
		return nullptr;
	if (ms.size() == 1)
		return ms[0].get();
	const std::vector<Expr *> args{operand};
	const int ci = chooseOverload(ms, {arg}, {""}, atRunTime, operand ? &args : nullptr);
	if (ci >= 0)
		return ms[ci].get();
	if (arg->k != TK::Invalid)
		err("overload-resolution", ci == -1 ? "the operand fits several overloads of " + name + " equally well" : "which overload of " + name + " runs depends on the operand at run time, and they return different types", line, col, "", "ambiguous")
			.helps.push_back("cast or narrow the operand to the type of the wanted one");
	return ms[0].get();
}

// an operator on an object of a library (`Raylib.Vector2 + Raylib.Vector2`): its operator method, by the row of the description; null when it has none
TypeP StrictTc::libOperator(const char *name, TypeP obj, std::vector<Expr *> args, BinExpr *node) {
	if (obj->k != TK::Class || obj->name.find('.') == std::string::npos) return nullptr;
	const std::string key = strictScopeKey(obj);
	bool found = false;
	TypeP r = sigCall(key, name, obj->str() + "." + name + "()", args, obj, node, &found, Resolved::BuiltinMethod, key, false);
	return found ? r : nullptr;
}

// operator on a class operand: __plus__ on the left, or __r_plus__ on the right when the left is not a class
TypeP StrictTc::magicBinary(TokenType op, TypeP L, TypeP R, BinExpr *node, bool *handled, bool inplace) {
	*handled = false;
	if (op == TokenType::SLASH && !inplace) { // FileStream.Path: `path / "name"`, `"dir" / path`, `path / path`
		auto isPath = [](TypeP t) { return t->k == TK::Class && t->name == "path"; };
		if ((isPath(L) && (isPath(R) || R->k == TK::Str)) || (L->k == TK::Str && isPath(R))) {
			*handled = true;
			return tClass("path");
		}
	}
	const char *d = dunderFor(op);
	std::string base = d ? std::string(d).substr(2) : "";
	auto pick = [&](const std::string &cls, const std::string &name, TypeP arg, Resolved::Kind kind) -> TypeP {
		auto *ms = findMethods(cls, name);
		if (!ms)
			return nullptr;
		*handled = true;
		bool dyn;
		if (FuncInfo *m = overloadFor(*ms, name, arg, node ? node->line : 0, node ? node->col : 0, dyn, !node ? nullptr : kind == Resolved::MagicReverse ? node->left : node->right)) {
			if (node) {
				auto *r = newRes(kind, name, m->owner, m->decl, m->index);
				r->atRunTime = dyn;
				node->res = r;
				checkOverrides(cls, name, r, nullptr, {arg}, {""}, node->line, node->col);
			}
			return m->ret ? m->ret : tInvalid();
		}
		return tInvalid(); // the dunder exists, no overload takes this argument
	};
	if (L->k == TK::Class) {
		if (inplace)
			if (const char *ip = inplaceFor(op))
				if (TypeP r = pick(L->name, ip, R, Resolved::Magic)) {
					if (r->k == TK::Invalid) {
						err("operator-type", std::string("no ") + ip + " of class '" + L->name + "' takes a " + R->str(), node ? node->line : 0, node ? node->col : 0, "", R->str());
						return tInvalid();
					}
					if (r->k == TK::Str || r->isNum() || r->k == TK::Bool || r->k == TK::List || r->k == TK::Dict || r->k == TK::Set || r->k == TK::Tuple) // the VM stores what it returns (nothing: the object stays)
						err("operator-type", std::string(ip) + " of class '" + L->name + "' returns " + r->str() + ", which replaces the object in the variable", node ? node->line : 0, node ? node->col : 0, "", r->str())
							.helps.push_back("return `self`, or nothing");
					return L; // changes the object in place; the variable keeps its class
				}
		if (d) {
			TypeP r = pick(L->name, d, R, Resolved::Magic);
			if (*handled) {
				if (r->k == TK::Invalid && node)
					err("operator-type", std::string("no ") + d + " of class '" + L->name + "' takes a " + R->str(), node->line, node->col, "", R->str())
						.helps.push_back("the right operand's type must match a parameter of the dunder");
				return r;
			}
		}
	}
	if (d && node && node->left && !inplace)
		if (TypeP r = libOperator(d, L, {node->right}, node)) {
			*handled = true;
			return r;
		}
	if (R->k == TK::Class && L->k != TK::Class && d) {
		TypeP r = pick(R->name, "__r_" + base, L, Resolved::MagicReverse);
		if (*handled) {
			if (r->k == TK::Invalid && L->k != TK::Invalid && node)
				err("operator-type", "no __r_" + base + " of class '" + R->name + "' takes a " + L->str(), node->line, node->col, "", L->str())
					.helps.push_back("the left operand's type must match a parameter of the dunder");
			return r;
		}
	}
	return nullptr;
}

TypeP StrictTc::binaryTypes(TokenType op, TypeP L, TypeP R, BinExpr *node, bool inplace) {
	int line = node ? node->line : 0, col = node ? node->col : 0;
	auto bad = [&](const std::string &why = "") {
		if (L->k != TK::Invalid && R->k != TK::Invalid) {
			Diagnostic &d = err("operator-type", std::string("'") + opText(op) + "' does not work on " + L->str() + " and " + R->str(), line, col, opText(op), "unsupported operands");
			if (!why.empty())
				d.helps.push_back(why);
			else
				d.helps.push_back("the VM raises TypeError for these operand types");
		}
		return tInvalid();
	};
	if (L->k == TK::Invalid || R->k == TK::Invalid)
		return tInvalid();
	if (isBitset(L) || isBitset(R) || isOrdered(L) || isOrdered(R)) // D187: the operators of the native bitset / ordered_map
		if (TypeP nr = nativeBinary(op, L, R, node)) return nr;
	if (L->k == TK::Var && !varHas(L).empty()) { // `t += x` with `[T: has __plus__]`
		if (TypeP h = hasOperation(op, L, R, node, !quiet)) return h;
	}
	if (inplace && L->k == TK::Var && unbound(L)->k != TK::Var) { // `t += x` with `[T: int | float]`: as `t + x`, a T again when both are one
		TypeP bound = unbound(L), r = binaryTypes(op, bound, unbound(R), node, inplace);
		return L == R && r == bound ? L : r;
	}
	// two enum values are compared only within one enum: across enums they would compare the underlying numbers / strings (a bug)
	if (L->k == TK::Enum && R->k == TK::Enum && !strictAssignable(L, R) && !strictAssignable(R, L))
		switch (op) {
		case TokenType::EQ: case TokenType::NEQ: case TokenType::STRICT_EQ: case TokenType::STRICT_NEQ:
		case TokenType::LT: case TokenType::GT: case TokenType::LTE: case TokenType::GTE:
			return bad("these are members of different enums; compare " + L->str() + " with " + L->str() + " (or convert one side to an int / str on purpose)");
		default:
			break;
		}
	// the logical operators keep either operand
	switch (op) {
	case TokenType::AND:
	case TokenType::OR: {
		const bool barOp = (node && node->bar) || inplace;
		if (barOp && L->k == TK::Set && R->k != TK::Set)
			return bad("a set on the left of `|` / `&` needs a set on the right (TypeError at run time); use `or` / `and` for a logical test");
		if (L == R)
			return L;
		if (barOp && L->k == TK::Set && R->k == TK::Set && !L->args.empty() && !R->args.empty())
			return tSet(tUnion({L->args[0], R->args[0]})); // `|` / `&` of two sets: a new set (union / intersection)
		return tUnion({L, R});
	}
	case TokenType::XOR:
		if (((node && node->bar) || inplace) && L->k == TK::Set) { // `^` of two sets: symmetric difference
			if (R->k != TK::Set)
				return bad("a set on the left of `^` needs a set on the right (TypeError at run time); use `xor` for a logical test");
			if (L == R || L->args.empty() || R->args.empty())
				return L;
			return tSet(tUnion({L->args[0], R->args[0]}));
		}
		[[fallthrough]];
	case TokenType::NAND:
	case TokenType::NOR:
	case TokenType::NXOR:
		if (L->k == TK::Class || R->k == TK::Class) {
			bool h;
			TypeP m = magicBinary(op, L, R, node, &h, false);
			if (h)
				return m;
		}
		return tBool();
	case TokenType::EQ:
	case TokenType::NEQ:
	case TokenType::STRICT_EQ:
	case TokenType::STRICT_NEQ:
		if (L->k == TK::Class || R->k == TK::Class) { // the left object's method, else the right one's; without any the objects are compared by identity
			const char *n = op == TokenType::EQ ? "__equals__" : op == TokenType::NEQ ? "__differs__" : op == TokenType::STRICT_EQ ? "__identical__" : "__distinct__";
			auto *lm = L->k == TK::Class ? findMethods(L->name, n) : nullptr;
			auto *rm = !lm && R->k == TK::Class ? findMethods(R->name, n) : nullptr;
			TypeP arg = lm ? R : L;
			bool dyn;
			if ((lm || rm) && !overloadFor(lm ? *lm : *rm, n, arg, line, col, dyn) && arg->k != TK::Invalid)
				err("operator-type", std::string("no ") + n + " of class '" + (lm ? L : R)->name + "' takes a " + arg->str(), line, col, opText(op), arg->str())
					.helps.push_back("the VM calls it for every operand of '" + std::string(opText(op)) + "'; give its parameter a type that holds this one, or ask `is None` first");
		}
		return tBool();
	case TokenType::IS:
	case TokenType::IS_NOT:
		return tBool();
	case TokenType::IS_IN:
	case TokenType::IS_NOT_IN: {
		if (R->k == TK::Class) { // the VM calls __has__; a class with only __lacks__ answers `is in` with its negation; a class with neither answers false
			if (node && findMethods(R->name, "__has__"))
				node->res = newRes(Resolved::Magic, "__has__", R->name);
			else if (node && findMethods(R->name, "__lacks__"))
				node->res = newRes(Resolved::Magic, "__lacks__", R->name);
			else if (node)
				node->res = newRes(Resolved::Magic, "__has__", R->name); // neither: refused natively (no such method), the VM answers false
			return tBool();
		}
		if (R->k == TK::List || R->k == TK::Set || R->k == TK::Tuple || R->k == TK::Dict || R->k == TK::Str || R->k == TK::Range || R->k == TK::Vector || R->k == TK::Bytes)
			return tBool();
		if (R->hasNone() && R->k == TK::Union) {
			err("possibly-none", "'is in' on a value that may be None (" + R->str() + ")", line, col, "", R->str());
			return tBool();
		}
		bad("the right side of `is in` must be a list, set, tuple, dict, str or range");
		return tBool();
	}
	default:
		break;
	}
	L = strictEnumUnder(L); // arithmetic, ordering and `+` work on the underlying int / str
	R = strictEnumUnder(R);
	if (op == TokenType::PLUS && ((L->k == TK::None && R->k == TK::Str) || (R->k == TK::None && L->k == TK::Str)))
		return tStr(); // "x" + None is "xNone": `+` with a str joins the text of the other side
	if (L->k == TK::None || R->k == TK::None)
		return bad("None has no operators; test `x is not None` first");
	if (isWideningUnion(L) || isWideningUnion(R)) {
		TypeP u = isWideningUnion(L) ? L : R, o = u == L ? R : L;
		bool arithOp = op == TokenType::PLUS || op == TokenType::MINUS || op == TokenType::STAR || op == TokenType::POW || op == TokenType::BITWISE_SHL;
		bool partner = o == u || o->k == TK::BigInt || o->k == TK::Int || (o->k == TK::Fixed && std::find(u->args.begin(), u->args.end(), o) != u->args.end());
		if (arithOp && partner)
			return u; // widening: the result is again `T | bigint`
	}
	// unions: apply to every combination
	if (L->k == TK::Union || R->k == TK::Union) {
		if (L->hasNone() || R->hasNone()) {
			err("possibly-none", std::string("'") + opText(op) + "' on a value that may be None (" + (L->hasNone() ? L : R)->str() + ")", line, col, opText(op), "may be None")
				.helps.push_back("test `x is not None` first");
			return tInvalid();
		}
		std::vector<TypeP> res;
		auto alts = [](TypeP t) { return t->k == TK::Union ? t->args : std::vector<TypeP>{t}; };
		bool flex = (L->k == TK::Union && L->flex) || (R->k == TK::Union && R->flex);
		bool isCmp = op == TokenType::LT || op == TokenType::GT || op == TokenType::LTE || op == TokenType::GTE;
		for (TypeP x : alts(L))
			for (TypeP y : alts(R)) {
				TypeP r = binaryTypes(op, x, y, node, inplace);
				if (r->k == TK::Invalid)
					return tInvalid();
				res.push_back(r);
			}
		if (isCmp)
			return tBool();
		return tUnion(res, flex);
	}
	bool cmp = op == TokenType::LT || op == TokenType::GT || op == TokenType::LTE || op == TokenType::GTE;
	if (cmp) {
		if (L->k == TK::Class || R->k == TK::Class) {
			const char *n = op == TokenType::LT ? "__less__" : op == TokenType::GT ? "__greater__" : op == TokenType::LTE ? "__less_eq__" : "__greater_eq__";
			const char *alt = op == TokenType::LT ? "__greater__" : op == TokenType::GT ? "__less__" : op == TokenType::LTE ? "__greater_eq__" : "__less_eq__";
			// as the VM: the left object's own method, else the mirrored one of the right object, else `__less__`: a > b is b < a, a <= b is !(b < a), a >= b is !(a < b)
			auto viaMethod = [&](TypeP obj, const char *name, TypeP arg) -> TypeP {
				auto *ms = obj->k == TK::Class ? findMethods(obj->name, name) : nullptr;
				if (!ms)
					return nullptr;
				bool dyn;
				FuncInfo *m = overloadFor(*ms, name, arg, line, col, dyn);
				if (m && node) {
					auto *r = newRes(Resolved::Magic, name, m->owner, m->decl, m->index);
					r->atRunTime = dyn;
					node->res = r;
				}
				if (!m && arg->k != TK::Invalid)
					err("operator-type", std::string("no ") + name + " of class '" + obj->name + "' takes a " + arg->str(), line, col, "", arg->str());
				return tBool();
			};
			if (TypeP r = viaMethod(L, n, R)) return r;
			if (TypeP r = viaMethod(R, alt, L)) return r;
			if (op != TokenType::LT)
				if (TypeP r = op == TokenType::GTE ? viaMethod(L, "__less__", R) : viaMethod(R, "__less__", L)) return r;
			return bad("the class of the operand defines no " + std::string(n) + (L->k == TK::Class ? "" : " or " + std::string(alt)) + " for it");
		}
		std::string why;
		if (!orderable(L, R, &why))
			return bad(why.empty() ? "only numbers with numbers, str with str, lists, tuples (by first element) and objects with __less__ can be ordered" : why);
		return tBool();
	}
	if (L->k == TK::Class || R->k == TK::Class) {
		bool h;
		TypeP m = magicBinary(op, L, R, node, &h, inplace);
		if (h)
			return m;
		// `str + object` and `object + str` build a string
		if (op == TokenType::PLUS && (L->k == TK::Str || R->k == TK::Str))
			return tStr();
		const char *dn = dunderFor(op);
		return bad(std::string("class '") + (L->k == TK::Class ? L : R)->name + "' defines no " + (!dn ? "operator method" : L->k == TK::Class ? dn : "__r_" + std::string(dn + 2)));
	}
	if ((L->k == TK::Fixed && L->name == "ptr") || (R->k == TK::Fixed && R->name == "ptr")) // an address: compared with === / !==, nothing else (docs/ffi.md)
		return bad("a ptr has no arithmetic or ordering: only === and !== work on it");
	if (L->k == TK::Fixed || R->k == TK::Fixed) { // fixed-width numbers: same kind with same kind; anything else needs a cast (a fitting literal already took the kind)
		bool cmpOp = op == TokenType::LT || op == TokenType::GT || op == TokenType::LTE || op == TokenType::GTE;
		TypeP other = L->k == TK::Fixed ? R : L, fx = L->k == TK::Fixed ? L : R;
		bool intKind = !fwIsFloat(fwFromName(fx->name));
		if (other->k == TK::Str && (op == TokenType::PLUS || (op == TokenType::STAR && intKind && L->k == TK::Str)))
			return tStr();
		if (cmpOp && (other->isNum() || other->k == TK::Fixed || other->k == TK::Bool))
			return tBool(); // ordering is exact across kinds, so no cast is needed
		if (L->k != TK::Fixed || R->k != TK::Fixed)
			return bad("a fixed-width number and a plain " + other->str() + " do not mix: write an explicit cast (`" + fx->str() + "(x)` or `" + (other->k == TK::Float ? "float" : "int") + "(y)`); a literal that fits needs none");
		if (L != R)
			return bad("mixing " + L->str() + " and " + R->str() + " needs an explicit cast: write `" + L->str() + "(y)` or `" + R->str() + "(x)`");
		bool flt = fwIsFloat(fwFromName(L->name));
		switch (op) {
		case TokenType::PLUS: case TokenType::MINUS: case TokenType::STAR: case TokenType::MOD: case TokenType::POW:
			return L;
		case TokenType::SLASH: return tFixed("float64");
		case TokenType::FLOOR_DIV: return tFixed("int64");
		case TokenType::BITWISE_AND: case TokenType::BITWISE_OR: case TokenType::BITWISE_XOR: case TokenType::BITWISE_SHL: case TokenType::BITWISE_SHR:
			return flt ? bad("bit operators need an integer kind") : L;
		default: return bad();
		}
	}
	bool ln = L->isNum() || L->k == TK::Bool, rn = R->isNum() || R->k == TK::Bool;
	switch (op) {
	case TokenType::PLUS:
		if (L->k == TK::Str || R->k == TK::Str)
			return tStr();
		if (ln && rn) {
			int r = std::max(numRank(L), numRank(R));
			return r == 3 ? tFloat() : r == 2 ? tBigInt() : tInt();
		}
		if ((isStackArray(L) || isStackArray(R) || isBitset(L) || isBitset(R)) && (L->k == TK::List && R->k == TK::List)) {
			err("native-operation", "a " + (isStackArray(L) || isBitset(L) ? L : R)->str() + " has a fixed size: `+` would make a longer one", node ? node->line : 0, node ? node->col : 0, "", "fixed size").helps.push_back("convert with `a.to_list()` and add lists");
			return tInvalid();
		}
		if (L->k == TK::List && R->k == TK::List)
			return L == R ? L : bad("the lists have different element types (" + L->args[0]->str() + " and " + R->args[0]->str() + ")");
		if (L->k == TK::Bytes && R->k == TK::Bytes)
			return L;
		if (L->k == TK::Set && R->k == TK::Set)
			return L == R ? L : bad("the sets have different element types");
		if (L->k == TK::Tuple && R->k == TK::Tuple && (L->flex || R->flex)) {
			TypeP le = strictIterElem(L), re = strictIterElem(R);
			if (!le || !re)
				return bad();
			return tVarTuple(le == re ? le : strictJoin(le, re) ? strictJoin(le, re) : tUnion({le, re}));
		}
		if (L->k == TK::Tuple && R->k == TK::Tuple) {
			std::vector<TypeP> el = L->args;
			el.insert(el.end(), R->args.begin(), R->args.end());
			return tTuple(el);
		}
		if (L->k == TK::Vector && R->k == TK::Vector)
			return L == R ? L : tVector(tFloat()); // an int vector and a float vector give floats (ruling 11)
		return bad();
	case TokenType::MINUS:
		if (ln && rn) {
			int r = std::max(numRank(L), numRank(R));
			return r == 3 ? tFloat() : r == 2 ? tBigInt() : tInt();
		}
		if (L->k == TK::Set && R->k == TK::Set)
			return L == R ? L : bad("the sets have different element types");
		if (L->k == TK::Vector && R->k == TK::Vector)
			return L == R ? L : tVector(tFloat()); // an int vector and a float vector give floats (ruling 11)
		return bad();
	case TokenType::STAR:
		if (ln && rn) {
			int r = std::max(numRank(L), numRank(R));
			return r == 3 ? tFloat() : r == 2 ? tBigInt() : tInt();
		}
		if (L->k == TK::Str && (R->k == TK::Int || R->k == TK::Bool))
			return tStr();
		if (L->k == TK::List && (R->k == TK::Int || R->k == TK::Bool)) {
			if (isStackArray(L) || isBitset(L)) {
				err("native-operation", "a " + L->str() + " has a fixed size: `*` would make a longer one", node ? node->line : 0, node ? node->col : 0, "", "fixed size").helps.push_back("`[v] * N` makes a stack_array where one is expected; use `a.to_list()` for lists");
				return tInvalid();
			}
			return L;
		}
		if ((L->k == TK::Bytes && R->k == TK::Int) || (R->k == TK::Bytes && L->k == TK::Int))
			return tBytes();
		if (L->k == TK::Vector && R->k == TK::Vector) // vector * vector is the dot product: a number
			return L->args[0]->k == TK::Int && R->args[0]->k == TK::Int ? tInt() : tFloat();
		if (L->k == TK::Vector && rn)
			return R->k == TK::Float && L->args[0]->k != TK::Float ? tVector(tFloat()) : L; // int elements times a float are floats
		if (R->k == TK::Vector && ln)
			return L->k == TK::Float && R->args[0]->k != TK::Float ? tVector(tFloat()) : R;
		if (R->k == TK::Str && L->k == TK::Int)
			return bad("write the string first: `s * 3`");
		return bad();
	case TokenType::SLASH:
		if (ln && rn)
			return tFloat();
		if (L->k == TK::Vector && rn)
			return tVector(tFloat()); // a vector divided by a number is a float vector (ruling 11, 2026-12-14)
		return bad();
	case TokenType::FLOOR_DIV:
		if (ln && rn) {
			if (L->k == TK::Float || R->k == TK::Float)
				return tInt(); // `//` with a float gives an int (the VM: 7.5 // 2 is 3)
			return numRank(L) == 2 || numRank(R) == 2 ? tBigInt() : tInt();
		}
		return bad();
	case TokenType::MOD:
		if (ln && rn) {
			int r = std::max(numRank(L), numRank(R));
			return r == 3 ? tFloat() : r == 2 ? tBigInt() : tInt();
		}
		return bad();
	case TokenType::POW: {
		if (!ln || !rn)
			return bad();
		if (L->k == TK::Float || R->k == TK::Float)
			return tFloat();
		TypeP baseT = numRank(L) == 2 ? tBigInt() : tInt();
		// int ** int is an int unless the exponent is negative (then a float): known for a literal exponent only
		Expr *ex = node ? node->right : nullptr;
		if (ex && ex->type == ExprType::NUMBER) {
			// literal ** literal: the VM grows into a BigInt when the result does not fit 64 bits
			if (node->left->type == ExprType::NUMBER && baseT == tInt()) {
				double b = static_cast<NumberExpr *>(node->left)->val, e = static_cast<NumberExpr *>(ex)->val;
				if (std::fabs(b) > 1 && e * std::log2(std::fabs(b)) >= 63)
					return tBigInt();
			}
			return baseT;
		}
		if (ex && ex->type == ExprType::BINARY && static_cast<BinExpr *>(ex)->unary && static_cast<BinExpr *>(ex)->right->type == ExprType::NUMBER)
			return tFloat();
		if (R->k == TK::Bool)
			return baseT;
		return tUnion({baseT, tFloat()}, true);
	}
	case TokenType::BITWISE_SHL:
	case TokenType::BITWISE_SHR:
	case TokenType::BITWISE_AND:
	case TokenType::BITWISE_OR:
	case TokenType::BITWISE_XOR:
		if ((op == TokenType::BITWISE_AND || op == TokenType::BITWISE_OR || op == TokenType::BITWISE_XOR) && L->k == TK::Set && R->k == TK::Set) // `||` union, `&&` intersection, `^^` symmetric difference
			return L == R ? L : bad("the sets have different element types");
		if (L->k != TK::Float && R->k != TK::Float && ln && rn)
			return numRank(L) == 2 || numRank(R) == 2 ? tBigInt() : tInt();
		return bad("bit operations need ints");
	default:
		return tInvalid();
	}
}

TypeP StrictTc::binary(BinExpr *b, TypeP expected) {
	if (expected && isStackArray(expected) && b->op == TokenType::STAR && !b->unary && b->left && b->left->type == ExprType::LIST && static_cast<ListExpr *>(b->left)->elements.size() == 1)
		return stackRepeat(b, expected); // `[v] * N` (the form `[0] * 4`)
	// unary forms
	if (b->op == TokenType::NOT) {
		TypeP t = unbound(expr(b->right));
		if (refuseVar(t, "'not'", b))
			return tInvalid();
		return tBool();
	}
	if (b->op == TokenType::BITWISE_NOT) {
		TypeP t = strictEnumUnder(unbound(expr(b->right)));
		if (t->k == TK::Invalid)
			return t;
		if (refuseVar(t, "'!!'", b))
			return tInvalid();
		if (t->k == TK::Fixed && !fwIsFloat(fwFromName(t->name)))
			return t;
		if (t->k == TK::Int || t->k == TK::Bool)
			return tInt();
		if (t->k == TK::BigInt)
			return t;
		if (isBitset(t))
			return t;
		if (t->k == TK::Class) {
			if (auto *ms = findMethods(t->name, "__invert__")) {
				b->res = newRes(Resolved::Magic, "__invert__", (*ms)[0]->owner, (*ms)[0]->decl, (*ms)[0]->index);
				return (*ms)[0]->ret ? (*ms)[0]->ret : tInvalid();
			}
		}
		err("operator-type", "'!!' needs an int, found " + t->str(), b->line, b->col, "!!", t->str());
		return tInvalid();
	}
	if (b->unary && b->op == TokenType::MINUS) {
		if (b->right && b->right->type == ExprType::NUMBER && expected) // `-300` for an int16: the sign belongs to the literal
			for (TypeP alt : expected->k == TK::Union ? expected->args : std::vector<TypeP>{expected})
				if (alt->k == TK::Fixed && (fwIsSigned(fwFromName(alt->name)) || fwIsFloat(fwFromName(alt->name))) && fixedLiteralFits(static_cast<NumberExpr *>(b->right), alt->name, true)) {
					b->left->sty = b->right->sty = alt;
					return alt;
				}
		b->left->sty = tInt();
		TypeP t0 = expr(b->right), t = strictEnumUnder(unbound(t0));
		if (t->k == TK::Fixed) {
			uint8_t fk = fwFromName(t->name);
			if (fwIsSigned(fk) || fwIsFloat(fk))
				return t;
			err("operator-type", "unary '-' on " + t->str() + ": an unsigned value has no negative", b->line, b->col, "-", t->str()).helps.push_back("convert first: `-int64(x)`");
			return tInvalid();
		}
		if (t->k == TK::Invalid)
			return t;
		if (t->k == TK::Var) { // `[T: has __negative__]` (or `__minus__`: the VM runs 0 - x)
			auto h = varHas(t);
			if (std::find(h.begin(), h.end(), "__negative__") != h.end()) return t;
		}
		if (refuseVar(t, "unary '-'", b))
			return tInvalid();
		if (t->k == TK::Int || t->k == TK::Bool)
			return t0->k == TK::Var && t->k == TK::Int ? t0 : tInt();
		if (t->k == TK::Float || t->k == TK::BigInt || t->k == TK::Vector) // -<1, 2> negates every element
			return t0->k == TK::Var ? t0 : t;
		if (t->k == TK::Union && !t->hasNone()) {
			std::vector<TypeP> r;
			for (TypeP a : t->args) {
				if (a->k == TK::Bool) r.push_back(tInt());
				else if (a->isNum()) r.push_back(a);
				else {
					err("operator-type", "unary '-' needs a number, found " + t->str(), b->line, b->col, "-", t->str());
					return tInvalid();
				}
			}
			TypeP res = tUnion(r, t->flex);
			return t0->k == TK::Var && res == t ? t0 : res; // -x of a constrained T is a T
		}
		if (t->k == TK::Class) {
			if (auto *ms = findMethods(t->name, "__negative__")) {
				b->res = newRes(Resolved::Magic, "__negative__", (*ms)[0]->owner, (*ms)[0]->decl, (*ms)[0]->index);
				return (*ms)[0]->ret ? (*ms)[0]->ret : tInvalid();
			}
			if (TypeP r = libOperator("__negative__", t, {}, b)) return r;
			if (findMethods(t->name, "__r_minus__")) // no __negative__: the VM runs 0 - x, that is __r_minus__
				return binaryTypes(TokenType::MINUS, tInt(), t, b, false);
		}
		if (t->hasNone() && t->k == TK::Union) {
			err("possibly-none", "unary '-' on a value that may be None (" + t->str() + ")", b->line, b->col, "-", "may be None").helps.push_back("test `x is not None` first");
			return tInvalid();
		}
		err("operator-type", "unary '-' needs a number, found " + t->str(), b->line, b->col, "-", t->str());
		return tInvalid();
	}
	TypeP L = expr(b->left);
	TypeP R;
	if (b->op == TokenType::AND || b->op == TokenType::OR) {
		std::map<std::string, TypeP> pos, neg;
		narrowFor(b->left, pos, neg);
		int decided = genInst ? decideTest(b->left) : -1; // generics 3: `x is int and x > 3` in an instance where T is not int
		if ((b->op == TokenType::AND && decided == 0) || (b->op == TokenType::OR && decided == 1)) {
			auto *dead = new BoolExpr(false);
			dead->line = b->right->line;
			dead->col = b->right->col;
			dead->sty = tBool();
			b->right = dead;
			R = tBool();
		} else {
			push();
			applyNarrow(b->op == TokenType::AND ? pos : neg);
			R = expr(b->right);
			pop();
		}
	} else if ((b->op == TokenType::IS || b->op == TokenType::IS_NOT) && b->right && b->right->type == ExprType::VAR && ylang_tt::isTypeName(static_cast<VarExpr *>(b->right)->name)) {
		R = tBool(); // `x is int`: a type, not a value
		b->right->sty = R;
		if (auto &sp = static_cast<VarExpr *>(b->right)->isSpec) { // generics 6: `x is list[int]`: the element types are written types (reported here) and must be testable at run time
			TypeP tt = resolveSpec(sp.get(), ValueType::NOTYPE, false, b->right->line, b->right->col, "the tested type");
			std::string why;
			static_cast<VarExpr *>(b->right)->isTy = tt;
			if (tt->k != TK::Invalid && !testableElems(tt, why))
				err("generic-narrow", "a type test with the type " + tt->str() + ": " + why, b->right->line, b->right->col, "", tt->str())
					.helps.push_back("test the elements yourself (`for const e in x do: { ... }`), or use a type the test can check: numbers, str, bool, None, classes, and lists, dicts, sets and tuples of them");
		}
	} else {
		bool hint = isEmptyLiteral(b->right) && (L->k == TK::List || L->k == TK::Set || L->k == TK::Dict);
		R = expr(b->right, hint || L->k == TK::Fixed || isWideningUnion(L) ? L : nullptr); // a literal next to a fixed-width operand takes its type
		auto literal = [](Expr *e) { auto *m = e->type == ExprType::BINARY ? static_cast<BinExpr *>(e) : nullptr; return e->type == ExprType::NUMBER || (m && m->unary && m->op == TokenType::MINUS && m->right && m->right->type == ExprType::NUMBER); };
		if (R->k == TK::Fixed && L->k != TK::Fixed && literal(b->left)) // (`-3 * k`: the sign belongs to the literal)
			L = expr(b->left, R);
	}
	(void)expected;
	if (b->op == TokenType::IS || b->op == TokenType::IS_NOT) {
		if (TypeP lib = b->right ? testedLibClass(b->right) : nullptr) b->right->sty = tClassObj(lib->name);
		if (L->k == TK::Var) {
			TestInfo ti;
			if (!parseTest(b, ti) || !genericTestType(ti)) refuseVar(L, "a type test", b, "generic-narrow");
			return tBool();
		}
	} else if (b->op != TokenType::STRICT_EQ && b->op != TokenType::STRICT_NEQ) {
		TypeP L0 = L, R0 = R; // a constrained T: the operation must be valid for every allowed type (checked on the constraint)
		if (TypeP h = hasOperation(b->op, L, R, b, true)) return h; // `[T: has __plus__]`: T op T
		L = unbound(L);
		R = unbound(R);
		if (L->k == TK::Var || R->k == TK::Var) {
			refuseVar(L->k == TK::Var ? L : R, std::string("'") + opText(b->op) + "'", b);
			return tInvalid();
		}
		TypeP res = binaryTypes(b->op, L, R, b);
		bool arith = b->op == TokenType::PLUS || b->op == TokenType::MINUS || b->op == TokenType::STAR || b->op == TokenType::SLASH || b->op == TokenType::FLOOR_DIV || b->op == TokenType::MOD || b->op == TokenType::POW;
		if (arith && L0 == R0 && L0->k == TK::Var && res == L) return L0; // T op T is a T
		return res;
	}
	return binaryTypes(b->op, L, R, b);
}
