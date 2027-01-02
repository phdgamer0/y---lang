// Stage S2 of `#mode=strict`: calls (functions, methods, constructors, built-ins, function values) resolved at compile time.
#include "strict_internal.hpp"
#include "ylang/ffi.hpp"
#include "strict_generic.hpp"
#include "strict_walk.hpp"
#include "ylang/str_twins.hpp"
#include <algorithm>

const std::vector<std::string> &builtinMethodNames(const std::string &kind); // src/methods.cpp

std::string StrictTc::describeFn(const FuncInfo &f) {
	std::string s = f.name + "(";
	for (size_t i = 0; i < f.params.size(); i++)
		s += (i ? ", " : "") + std::string(f.params[i].variadic ? "*" : f.params[i].kwargs ? "**" : "") + f.params[i].name + ": " + (f.params[i].type ? f.params[i].type->str() : "?") + (f.params[i].hasDefault ? " = ..." : "");
	return s + ")" + (f.ret && f.name != "__construct__" ? " -> " + f.ret->str() : "");
}

static bool hasVars(TypeP t) {
	if (t->k == TK::Any)
		return true;
	for (TypeP a : t->args)
		if (hasVars(a))
			return true;
	return t->ret && hasVars(t->ret);
}
static bool mentionsVar(TypeP t, const std::string &name) { // is the type variable `name` (T, V, self) part of this pattern?
	if (t->k == TK::Any && t->name == name)
		return true;
	for (TypeP a : t->args)
		if (mentionsVar(a, name))
			return true;
	return false;
}
static bool isNamedArg(Expr *a) { return a && a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON; }
static bool isPctArg(Expr *a) { return isNamedArg(a) && static_cast<BinExpr *>(a)->argForm == '%'; }
static std::string argNameOf(Expr *a) { Expr *k = static_cast<BinExpr *>(a)->left; return k->type == ExprType::STRING ? static_cast<StringExpr *>(k)->val : ""; }

static bool isSliceOf(Expr *e) { return e && e->type == ExprType::INDEX && static_cast<IndexExpr *>(e)->index && static_cast<IndexExpr *>(e)->index->type == ExprType::SLICE; }

// bind the arguments of a call to the parameters of `fi`; false with `problem` set when the call cannot fit
bool StrictTc::bindArgs(FuncInfo &fi, std::vector<Expr *> &args, std::vector<TypeP> &argTypes, std::string &problem, std::vector<int> *map) {
	size_t np = fi.params.size();
	std::vector<int> bound(np, 0);
	size_t pos = 0;
	bool spreadSeen = false, kwSpread = false;
	size_t spreadFrom = 0; // the parameter the first `*xs` starts at
	if (map)
		map->assign(args.size(), -1);
	// first the positional ones
	size_t positionalParams = 0;
	for (auto &p : fi.params)
		if (!p.variadic && !p.kwargs)
			positionalParams++;
	int variadicIdx = -1, kwargsIdx = -1;
	for (size_t i = 0; i < np; i++) {
		if (fi.params[i].variadic) variadicIdx = (int)i;
		if (fi.params[i].kwargs) kwargsIdx = (int)i;
	}
	// what follows a `*xs` may land in any parameter from the one `*xs` starts at up to the `*rest` parameter
	auto fitsAfterSpread = [&](const TypeP &t, const std::string &what) {
		for (size_t k = spreadFrom; k <= (size_t)variadicIdx; k++)
			if (t->k != TK::Invalid && fi.params[k].type && !strictAssignable(t, fi.params[k].type)) {
				problem = what + t->str() + " but '" + fi.params[k].name + "' is " + fi.params[k].type->str();
				return false;
			}
		return true;
	};
	for (size_t i = 0; i < args.size(); i++) {
		Expr *a = args[i];
		TypeP at = argTypes[i];
		if (a->type == ExprType::SPREAD) {
			auto *sp = static_cast<SpreadExpr *>(a);
			if (sp->isDict) {
				if (at->k != TK::Invalid && !(at->k == TK::Dict && strictAssignable(at->args[0], tStr()))) {
					problem = "`**` needs a dict with str keys, found " + at->str();
					return false;
				}
				kwSpread = true;
				continue;
			}
			// `*xs`: a list/tuple/set whose elements fit the remaining positional parameters; the count is a run-time fact
			TypeP el = at->k == TK::Invalid ? tInvalid() : strictIterElem(at);
			if (!el) {
				problem = "`*` needs a list, tuple or set, found " + at->str();
				return false;
			}
			if (spreadSeen && variadicIdx >= 0) { // another `*ys`: how many parameters the first one filled is a run-time fact
				if (!fitsAfterSpread(el, "the elements of the `*` argument are "))
					return false;
				continue;
			}
			spreadSeen = true;
			spreadFrom = pos;
			for (size_t k = pos; k < np; k++) {
				if (fi.params[k].kwargs)
					break;
				if (el->k != TK::Invalid && fi.params[k].type && !strictAssignable(el, fi.params[k].type) && !(at->k == TK::Tuple)) {
					problem = "the elements of the `*` argument are " + el->str() + " but '" + fi.params[k].name + "' is " + fi.params[k].type->str();
					return false;
				}
				if (at->k == TK::Tuple && k - pos < at->args.size() && at->args[k - pos]->k != TK::Invalid && fi.params[k].type && !strictAssignable(at->args[k - pos], fi.params[k].type)) {
					problem = "element " + std::to_string(k - pos) + " of the `*` argument is " + at->args[k - pos]->str() + " but '" + fi.params[k].name + "' is " + fi.params[k].type->str();
					return false;
				}
				bound[k] = 1;
				if (fi.params[k].variadic)
					break;
			}
			pos = np;
			continue;
		}
		if (isNamedArg(a)) {
			auto *b = static_cast<BinExpr *>(a);
			std::string name = b->left && b->left->type == ExprType::STRING ? static_cast<StringExpr *>(b->left)->val : "";
			int idx = -1;
			for (size_t k = 0; k < np; k++)
				if (fi.params[k].name == name && !fi.params[k].variadic && !fi.params[k].kwargs)
					idx = (int)k;
			if (idx < 0) {
				if (kwargsIdx >= 0) {
					TypeP want = fi.params[kwargsIdx].type;
					if (at->k != TK::Invalid && want && !strictAssignable(at, want)) {
						problem = "the argument '" + name + "' is " + at->str() + " but '**" + fi.params[kwargsIdx].name + "' takes " + want->str();
						return false;
					}
					bound[kwargsIdx] = 1;
					continue;
				}
				problem = "'" + fi.name + "' has no parameter named '" + name + "'";
				return false;
			}
			if (bound[idx]) {
				problem = "the parameter '" + name + "' is given twice";
				return false;
			}
			if (at->k != TK::Invalid && fi.params[idx].type && !strictAssignable(at, fi.params[idx].type)) {
				problem = "the argument '" + name + "' is " + at->str() + " but the parameter is " + fi.params[idx].type->str();
				return false;
			}
			bound[idx] = 1;
			if (map)
				(*map)[i] = idx;
			continue;
		}
		// a positional argument
		if (spreadSeen && variadicIdx >= 0 && a->type != ExprType::OMIT_MARKER_EXPR) {
			if (!fitsAfterSpread(at, "argument " + std::to_string(i + 1) + " is "))
				return false;
			if (map)
				(*map)[i] = variadicIdx;
			continue;
		}
		if (pos >= np || (kwargsIdx >= 0 && (int)pos == kwargsIdx && variadicIdx < 0)) {
			problem = "'" + fi.name + "' takes " + std::to_string(positionalParams) + " argument" + (positionalParams == 1 ? "" : "s") + ", got more";
			return false;
		}
		size_t k = pos;
		if (fi.params[k].kwargs) {
			problem = "'" + fi.name + "' takes " + std::to_string(positionalParams) + " argument" + (positionalParams == 1 ? "" : "s") + ", got more";
			return false;
		}
		if (a->type == ExprType::OMIT_MARKER_EXPR) {
			if (!fi.params[k].hasDefault) {
				problem = "'omit' needs a default: '" + fi.params[k].name + "' has none";
				return false;
			}
		} else if (at->k != TK::Invalid && fi.params[k].type && !strictAssignable(at, fi.params[k].type)) {
			problem = "argument " + std::to_string(i + 1) + " ('" + fi.params[k].name + "') is " + at->str() + " but the parameter is " + fi.params[k].type->str();
			return false;
		}
		if (fi.params[k].isRef && !fi.params[k].isConst && !lvalue(a)) { // `@const x` takes a plain value too (the VM binds a temporary)
			problem = "'" + fi.params[k].name + "' is a reference parameter (@" + fi.params[k].name + "): pass a variable";
			return false;
		}
		if (auto *ix = a->type == ExprType::INDEX ? static_cast<IndexExpr *>(a) : nullptr; ix && fi.params[k].isRef && !fi.params[k].isConst && !(fi.params[k].type && isSpan(fi.params[k].type)) &&
			 (isSliceOf(a) || (ix->base->sty && (ix->base->sty->k == TK::Str || ix->base->sty->k == TK::Tuple || ix->base->sty->k == TK::Bytes)))) { // no place: the function would change a copy
			problem = "'" + fi.params[k].name + "' is a reference parameter (@" + fi.params[k].name + ") and " + (isSliceOf(a) ? "a slice is a copy" : "an element of " + ix->base->sty->str() + " cannot be changed") + ": put the value in a variable and pass that";
			return false;
		}
		if (fi.params[k].type && isSpan(fi.params[k].type) && (isSliceOf(a) || (a->type == ExprType::OWNERSHIP && isSliceOf(static_cast<OwnershipExpr *>(a)->expr)))) { // the `@` of an argument is in the call's copy modes, not in the expression
			err("span-position", "a slice cannot be passed as a span: the VM copies a slice, so the callee would not see the caller's list (a view of a slice is not built)", a->line, a->col, "", "slice as a span")
				.helps.push_back("pass the whole list `@xs`, or give the callee the bounds: `f(@xs, 1, 3)`");
		}
		bound[k] = 1;
		if (map)
			(*map)[i] = (int)k;
		if (!fi.params[k].variadic)
			pos++;
	}
	if (!spreadSeen) {
		for (size_t k = 0; k < np; k++)
			if (!bound[k] && !fi.params[k].hasDefault && !fi.params[k].variadic && !fi.params[k].kwargs && !kwSpread) {
				problem = "'" + fi.name + "' is missing the argument '" + fi.params[k].name + "'";
				return false;
			}
	}
	return true;
}

// How well a value whose type at run time is `v` fits a parameter, as the VM ranks it when it chooses an overload (typeFitScore, fitDistance in vm_ops.cpp).
static int overloadScore(StrictTc &ck, TypeP p, TypeP v) {
	if (p && p->k == TK::Union && v) { // 27 Dec 2026: a union that holds the argument's own type ranks as exact, just below a single exact type (the VM: fit 9)
		const TypeP uv = strictEnumUnder(v);
		for (const TypeP &m : p->args)
			if (m == v || m == uv || (m->k == TK::Class && uv->k == TK::Class && strictAssignable(uv, m) && !ck.mro(uv->name).empty() && std::find(ck.mro(uv->name).begin(), ck.mro(uv->name).end(), m->name) != ck.mro(uv->name).end()))
				return 900;
	}
	if (!p || p->k == TK::Any || p->k == TK::Union || p->k == TK::Json)
		return !p || p->k == TK::Any || strictAssignable(v, p) ? 200 : -1;
	const TypeP u = strictEnumUnder(v); // a member of an Enum is its plain int or str
	if (p->k == TK::Enum)
		return strictEnumUnder(p) == u ? 600 : -1;
	if (p->k == TK::Class) {
		if (u->k != TK::Class || !strictAssignable(u, p))
			return -1;
		const auto chain = ck.mro(u->name);
		for (size_t i = 0; i < chain.size(); i++)
			if (chain[i] == p->name)
				return 1000 - (int)std::min<size_t>(i, 98);
		return 901; // `object`
	}
	if (p == u)
		return 1000;
	if (u->k == TK::Bool)
		return p->k == TK::Int ? 400 : p->k == TK::Float ? 300 : -1;
	if (u->k == TK::Int)
		return p->k == TK::Float || p->k == TK::BigInt ? 500 : -1;
	if (u->k == TK::Float)
		return p->k == TK::Int ? 400 : -1; // a whole float converts
	if (p->k == u->k && (p->k == TK::List || p->k == TK::Set || p->k == TK::Dict || p->k == TK::Tuple || p->k == TK::Vector))
		return p->args.empty() || p->args[0]->k == TK::Any ? 901 : strictAssignable(u, p) ? 999 : -1;
	return strictAssignable(u, p) ? 1000 : -1;
}

// The overload the VM runs for arguments of these static types; -1 when several fit equally well. A union or a class with subclasses can choose another one at
// run time: atRunTime is set then, and the answer is -2 when those return different types.
int StrictTc::chooseOverload(const std::vector<std::shared_ptr<FuncInfo>> &cands, const std::vector<TypeP> &types, const std::vector<std::string> &names, bool &atRunTime, const std::vector<Expr *> *args) {
	auto paramOf = [&](const FuncInfo &f, size_t i) -> const ParamInfo * {
		for (size_t k = 0; k < f.params.size(); k++)
			if (names[i].empty() ? k == i : f.params[k].name == names[i])
				return f.params[k].variadic || f.params[k].kwargs ? nullptr : &f.params[k];
		return nullptr;
	};
	std::vector<std::vector<TypeP>> forms(types.size()); // what each argument can be at run time, its static type first
	size_t combos = 1;
	for (size_t i = 0; i < types.size(); i++) {
		const Expr *made = args ? (isNamedArg((*args)[i]) ? static_cast<BinExpr *>((*args)[i])->right : (*args)[i]) : nullptr;
		const bool exact = made && made->res && made->res->kind == Resolved::Constructor; // `f(Circle(1))`: no subclass
		bool differs = false;
		for (auto &c : cands) {
			const ParamInfo *a = paramOf(*c, i), *b = paramOf(*cands[0], i);
			differs = differs || (a ? a->type : nullptr) != (b ? b->type : nullptr);
		}
		for (TypeP t : differs && types[i]->k == TK::Union ? types[i]->args : std::vector<TypeP>{types[i]}) {
			forms[i].push_back(t);
			if (differs && !exact && t->k == TK::Class)
				for (auto &kv : classes)
					if (kv.first != t->name && kv.second && !kv.second->isEnum && descends(kv.first, t->name))
						forms[i].push_back(tClass(kv.first));
		}
		combos *= forms[i].size();
		if (combos > 4096) { // too many to look at
			atRunTime = true;
			forms[i].resize(1);
			combos = 1;
			for (size_t k = 0; k <= i; k++) combos *= forms[k].size();
		}
	}
	int first = -1;
	std::set<int> all;
	std::vector<size_t> at(types.size(), 0);
	for (size_t n = 0; n < combos; n++) {
		int best = -1, bestScore = -1;
		for (size_t ci = 0; ci < cands.size(); ci++) {
			const FuncInfo &f = *cands[ci];
			size_t need = 0;
			bool open = false;
			for (auto &p : f.params) {
				open = open || p.variadic || p.kwargs;
				need += !p.variadic && !p.kwargs && !p.hasDefault;
			}
			if (types.size() < need || (!open && types.size() > f.params.size()))
				continue;
			int score = 0;
			for (size_t i = 0; i < types.size() && score >= 0; i++)
				if (const ParamInfo *p = paramOf(f, i)) {
					const int s = overloadScore(*this, p->type, forms[i][at[i]]);
					score = s < 0 ? -1 : score + s;
				}
			if (score > bestScore)
				best = (int)ci, bestScore = score;
			else if (score >= 0 && score == bestScore)
				best = -1;
		}
		if (n == 0)
			first = best;
		all.insert(best);
		for (size_t i = 0; i < at.size() && ++at[i] == forms[i].size(); i++)
			at[i] = 0;
	}
	if (all.size() == 1)
		return first;
	atRunTime = true;
	TypeP ret = nullptr;
	for (int ci : all) {
		if (ci < 0)
			continue;
		if (first < 0)
			first = ci;
		TypeP r = cands[ci]->ret ? cands[ci]->ret : tInvalid();
		if (ret && ret != r)
			return -2;
		ret = r;
	}
	return first;
}

// the one overload of `cands` that fits; reports when none or several do
TypeP strictUserCall(StrictTc &ck, Expr *node, std::vector<Expr *> &args, std::vector<std::shared_ptr<FuncInfo>> &cands, const std::string &shown, Resolved::Kind kind, std::vector<CopyMode> *modes) {
	(void)modes;
	// hints for the arguments: one candidate, or all agreeing at a position
	std::vector<TypeP> types(args.size(), tInvalid());
	for (size_t i = 0; i < args.size(); i++) {
		Expr *a = args[i];
		Expr *val = isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a;
		TypeP hint = nullptr;
		if (!isNamedArg(a) && a->type != ExprType::SPREAD) {
			bool agree = true;
			for (auto &c : cands) {
				size_t k = i;
				TypeP pt = k < c->params.size() && !c->params[k].variadic && !c->params[k].kwargs ? c->params[k].type : (!c->params.empty() && c->params.back().variadic ? c->params.back().type : nullptr);
				if (!pt)
					agree = false;
				else if (!hint)
					hint = pt;
				else if (hint != pt)
					agree = false;
			}
			if (!agree)
				hint = nullptr;
		} else if (isNamedArg(a) && static_cast<BinExpr *>(a)->left->type == ExprType::STRING) {
			const std::string &nm = static_cast<StringExpr *>(static_cast<BinExpr *>(a)->left)->val;
			bool agree = true;
			for (auto &c : cands) {
				TypeP pt = nullptr;
				for (auto &p : c->params)
					if (p.name == nm)
						pt = p.type;
				if (!pt)
					agree = false;
				else if (!hint)
					hint = pt;
				else if (hint != pt)
					agree = false;
			}
			if (!agree)
				hint = nullptr;
		}
		if (a->type == ExprType::OMIT_MARKER_EXPR) {
			types[i] = tAny("omit");
			a->sty = types[i];
		} else {
			types[i] = ck.expr(val, hint);
			a->sty = types[i];
		}
	}
	std::vector<std::string> problems;
	std::vector<int> okIdx;
	for (size_t ci = 0; ci < cands.size(); ci++) {
		std::string problem;
		if (ck.bindArgs(*cands[ci], args, types, problem, nullptr))
			okIdx.push_back((int)ci);
		else
			problems.push_back(problem);
	}
	if (okIdx.empty()) {
		bool anyInvalid = false;
		for (TypeP t : types)
			anyInvalid |= t->k == TK::Invalid;
		if (anyInvalid)
			return cands[0]->ret ? cands[0]->ret : tInvalid();
		std::string sigs;
		for (auto &c : cands)
			sigs += "  " + ck.describeFn(*c) + "\n";
		if (cands.size() == 1) {
			bool arity = problems[0].find(" but ") == std::string::npos;
			std::string varianceHelp; // generics 4: `Box[Circle]` passed for `Box[Shape]`
			for (size_t i = 0; i < types.size() && i < cands[0]->params.size() && !arity && varianceHelp.empty(); i++) {
				TypeP a = types[i], p = cands[0]->params[i].type;
				if (a->k != TK::Class || p->k != TK::Class || a == p) continue;
				const GenInst *gi = gen::instOf(a->name), *wi = gen::instOf(p->name);
				if (!gi || !wi || gi->generic != wi->generic || gi->args.size() != wi->args.size()) continue;
				for (size_t k = 0; k < gi->args.size(); k++)
					if (gi->args[k] != wi->args[k] && (strictAssignable(gi->args[k], wi->args[k]) || strictAssignable(wi->args[k], gi->args[k])))
						varianceHelp = "`" + a->str() + "` and `" + p->str() + "` are different types (as `list[Circle]` is not a `list[Shape]`): the value can be changed through either name, and natively they are two classes. Make the value with the wanted type (`let b: " + p->str() + " = " + gi->generic + "(...)` takes the type argument from the declaration), or give the function a type parameter: `[S](b: " + gi->generic + "[S])` (a constraint such as `[S: Shape]` gives it the members it needs)";
			}
			Diagnostic &d = ck.err(arity ? "bad-call" : varianceHelp.empty() ? "type-mismatch" : "generic-variance", "cannot call " + shown + ": " + problems[0] + (varianceHelp.empty() ? "" : ": a generic class is invariant"), node->line, node->col, "", "");
			if (!varianceHelp.empty()) d.helps.push_back(varianceHelp);
			d.helps.push_back("the definition is " + ck.describeFn(*cands[0]));
			if (problems[0].find(" is bigint but ") != std::string::npos && problems[0].find("is int") != std::string::npos)
				d.helps.push_back("a bigint never becomes an int by itself, even when its value is small: write `int(x)` (it raises OverflowError when the value does not fit 64 bits)");
		} else {
			std::string argl;
			for (size_t i = 0; i < types.size(); i++)
				argl += (i ? ", " : "") + (isNamedArg(args[i]) ? static_cast<StringExpr *>(static_cast<BinExpr *>(args[i])->left)->val + "=" : "") + types[i]->str();
			Diagnostic &d = ck.err("overload-resolution", "no overload of " + shown + " takes (" + argl + ")", node->line, node->col, "", "no matching overload");
			d.helps.push_back("the overloads are:\n" + sigs.substr(0, sigs.size() - 1));
		}
		return tInvalid();
	}
	int chosen = okIdx[0];
	bool atRunTime = false;
	if (cands.size() > 1) {
		std::vector<std::string> names(args.size());
		bool spread = false;
		for (size_t i = 0; i < args.size(); i++) {
			spread = spread || args[i]->type == ExprType::SPREAD;
			if (isNamedArg(args[i]) && static_cast<BinExpr *>(args[i])->left->type == ExprType::STRING)
				names[i] = static_cast<StringExpr *>(static_cast<BinExpr *>(args[i])->left)->val;
		}
		int best = spread ? okIdx[0] : ck.chooseOverload(cands, types, names, atRunTime, &args);
		atRunTime = atRunTime || spread;
		if (best == -2) {
			ck.err("overload-resolution", "which overload of " + shown + " runs depends on the value at run time, and they return different types", node->line, node->col, "", "decided at run time")
				.helps.push_back("test the value with `is ... as` first and call with the narrowed name, or give the overloads one return type");
			return tInvalid();
		}
		if (best < 0) {
			std::string sigs;
			for (int ci : okIdx)
				sigs += "  " + ck.describeFn(*cands[ci]) + "\n";
			ck.err("overload-resolution", "the call to " + shown + " is ambiguous: several overloads fit equally well", node->line, node->col, "", "ambiguous")
				.helps.push_back("the candidates are:\n" + sigs.substr(0, sigs.size() - 1) + "\ncast an argument or rename an overload");
			return tInvalid();
		}
		chosen = best;
	}
	FuncInfo &fi = *cands[chosen];
	if (fi.decl && !fi.decl->ffiKey.empty()) { // an extern function: a callback the library keeps needs the pointer of an Ffi.callback, not a bare function (its trampoline would be freed under the library)
		ffi::Sig sig;
		ffi::parseKey(fi.decl->ffiKey, sig);
		size_t pi = 0;
		for (size_t i = 0; i < args.size() && !isNamedArg(args[i]) && args[i]->type != ExprType::SPREAD; i++, pi++)
			if (pi < sig.params.size() && sig.params[pi].second.k == ffi::K::Callback && sig.params[pi].second.retained && types[i]->k == TK::Func)
				ck.err("ffi-callback", "the parameter '" + sig.params[pi].first + "' of " + shown + " is a `retained` callback: the library keeps it after the call returns, so a bare function cannot be passed", args[i]->line, args[i]->col, "", "a bare function")
					.helps.push_back("make it with `Ffi.callback(fn, \"(...) -> ...\")`, pass its `.pointer`, and call `.release()` when the library no longer uses it");
	}
	if (fi.decl && fi.decl->params.size() == fi.params.size()) { // generics 3: an int passed for a `T` that is float here: the VM keeps the int in the erased parameter, so convert at the call (the native instance widens)
		size_t pi = 0;
		for (size_t i = 0; i < args.size(); i++) {
			if (args[i]->type == ExprType::SPREAD) break;
			Expr *&slot = args[i];
			bool named = isNamedArg(slot);
			size_t k = pi;
			if (named) {
				k = fi.params.size();
				if (static_cast<BinExpr *>(slot)->left->type == ExprType::STRING)
					for (size_t q = 0; q < fi.params.size(); q++)
						if (fi.params[q].name == static_cast<StringExpr *>(static_cast<BinExpr *>(slot)->left)->val) k = q;
			} else
				pi++;
			if (k >= fi.decl->params.size() || !fi.decl->params[k].viaTvar || k >= fi.params.size()) continue;
			Expr *&val = named ? static_cast<BinExpr *>(slot)->right : slot;
			if (!val || !val->sty) continue;
			if (ck.widenErased(val, fi.params[k].type)) {
				types[i] = val->sty;
				slot->sty = types[i];
			}
		}
	}
	node->res = ck.newRes(kind, fi.name, fi.owner.empty() ? fi.modulePath : fi.owner, fi.decl, fi.index, ck.describeFn(fi));
	const_cast<Resolved *>(node->res)->atRunTime = atRunTime;
	if (fi.module)
		const_cast<Resolved *>(node->res)->kind = kind == Resolved::UserFunction ? Resolved::ImportedFunction : kind;
	return fi.ret ? fi.ret : tInvalid();
}

// generics 4: the VM keeps what a `T` parameter, field or element is given. In an instance where T is float an int stored there must become a float
// in the program (the native instance widens by itself): a scalar int is converted (a literal becomes the float literal), a literal list, set,
// dict or tuple converts its elements. A variable of a collection type cannot be an int collection here (collections are invariant).
bool StrictTc::widenErased(Expr *&val, TypeP target) {
	if (!val || !val->sty || !target) return false;
	TypeP vt = val->sty;
	auto hasFloat = [](TypeP t) {
		if (t->k == TK::Float) return true;
		if (t->k == TK::Union) for (TypeP a : t->args) if (a->k == TK::Float) return true;
		return false;
	};
	auto hasInt = [](TypeP t) {
		if (t->k == TK::Int) return true;
		if (t->k == TK::Union) for (TypeP a : t->args) if (a->k == TK::Int) return true;
		return false;
	};
	if (vt->k == TK::Int && hasFloat(target) && !hasInt(target)) {
		if (val->type == ExprType::NUMBER && !static_cast<NumberExpr *>(val)->isFloat) {
			auto *n = static_cast<NumberExpr *>(val);
			auto *f = new NumberExpr(n->val, true, n->raw.empty() ? std::string() : n->raw + ".0");
			f->lit = n->lit;
			f->line = n->line;
			f->col = n->col;
			f->sty = tFloat();
			val = f;
			return true;
		}
		std::vector<CopyMode> wm(1, CopyMode::SHALLOW);
		auto *w = new CallExpr("float", {val}, wm);
		w->line = val->line;
		w->col = val->col;
		val = w;
		expr(w);
		return true;
	}
	bool did = false;
	TypeP el = target->k == TK::List || target->k == TK::Set || target->k == TK::Vector ? target->args[0] : nullptr;
	if ((val->type == ExprType::LIST && target->k == TK::List) || (val->type == ExprType::SET && target->k == TK::Set)) {
		auto &els = val->type == ExprType::LIST ? static_cast<ListExpr *>(val)->elements : static_cast<SetExpr *>(val)->elements;
		for (auto &x : els) did = widenErased(x, el) || did;
	} else if (val->type == ExprType::DICT && target->k == TK::Dict) {
		for (auto &kv : static_cast<DictExpr *>(val)->items) {
			did = widenErased(kv.first, target->args[0]) || did;
			did = widenErased(kv.second, target->args[1]) || did;
		}
	} else if (val->type == ExprType::TUPLE && target->k == TK::Tuple) {
		auto &els = static_cast<TupleExpr *>(val)->elements;
		for (size_t i = 0; i < els.size(); i++)
			if (target->flex) did = widenErased(els[i], target->args[0]) || did;
			else if (i < target->args.size()) did = widenErased(els[i], target->args[i]) || did;
	}
	if (did) val->sty = target;
	return did;
}

TypeP StrictTc::funcValueCall(Expr *node, TypeP fty, std::vector<Expr *> &args, const std::string &what) {
	std::vector<TypeP> types;
	for (size_t i = 0; i < args.size(); i++) {
		Expr *a = args[i];
		if (isNamedArg(a) || a->type == ExprType::SPREAD) {
			err("bad-call", "a call through a function value takes plain positional arguments", a->line, a->col, "", "")
				.helps.push_back("the value has the type " + fty->str() + ", which has no parameter names");
			expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : static_cast<SpreadExpr *>(a)->expr);
			return fty->ret;
		}
		types.push_back(expr(a, i < fty->args.size() ? fty->args[i] : nullptr));
	}
	if (args.size() != fty->args.size()) {
		err("bad-call", "cannot call " + what + ": it has the type " + fty->str() + ", which takes " + std::to_string(fty->args.size()) + " argument" + (fty->args.size() == 1 ? "" : "s") + ", got " + std::to_string(args.size()), node->line, node->col, "", "");
		return fty->ret;
	}
	for (size_t i = 0; i < args.size(); i++)
		if (types[i]->k != TK::Invalid && !strictAssignable(types[i], fty->args[i]))
			mismatch("pass this to " + what, types[i], fty->args[i], args[i]);
	node->res = newRes(Resolved::FunctionValue, what, "");
	return fty->ret;
}

TypeP StrictTc::constructorCall(CallExpr *c, ClassData *cd) {
	if (cd->isEnum) {
		err("bad-call", "the enum '" + cd->name + "' cannot be created: its members are `" + cd->name + ".NAME`", c->line, c->col, cd->name, "enum");
		for (auto *a : c->args)
			expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
		return tInvalid();
	}
	bool errorBase = cd->isBuiltinError || (!findMethods(cd->name, "__construct__") && descends(cd->name, "Error"));
	if (errorBase) {
		// Error(message = "", code): both optional
		std::vector<TypeP> ts;
		for (size_t i = 0; i < c->args.size(); i++) {
			Expr *a = c->args[i];
			Expr *val = isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a;
			TypeP t = expr(val);
			std::string nm = isNamedArg(a) && static_cast<BinExpr *>(a)->left->type == ExprType::STRING ? static_cast<StringExpr *>(static_cast<BinExpr *>(a)->left)->val : "";
			TypeP want = nm == "code" ? tInt() : nm == "message" ? tStr() : i == 0 ? tStr() : tInt();
			if (t->k != TK::Invalid && !strictAssignable(t, want) && !(want->k == TK::Str && true && false))
				mismatch(std::string("pass this as the ") + (want->k == TK::Str ? "message" : "code") + " of " + cd->name, t, want, val);
		}
		if (c->args.size() > 2)
			err("bad-call", cd->name + "(message, code) takes at most 2 arguments, got " + std::to_string(c->args.size()), c->line, c->col, "", "");
		c->res = newRes(Resolved::Constructor, "__construct__", cd->name);
		return tClass(cd->name);
	}
	std::string ctorOwner;
	auto *ms = findMethods(cd->name, "__construct__", &ctorOwner);
	if (ms)
		for (auto &mi : *ms)
			if (!accessible(mi->access, ctorOwner)) { // the VM raises AccessError (`Cannot create 'C': its constructor is protected`)
				bool priv = mi->access == AccessLevel::PRIVATE;
				err("access-violation", "cannot create '" + cd->name + "': its constructor is " + (priv ? "private" : "protected"), c->line, c->col, cd->name, priv ? "private" : "protected")
					.helps.push_back(priv ? "only methods of '" + ctorOwner + "' may create it" : "only methods of '" + ctorOwner + "' and its subclasses may create it");
				for (auto *a : c->args)
					expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
				return tInvalid();
			}
	if (!ms) {
		for (auto *a : c->args)
			expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
		if (!c->args.empty())
			err("bad-call", "class '" + cd->name + "' has no constructor: it takes no arguments, got " + std::to_string(c->args.size()), c->line, c->col, cd->name, "")
				.helps.push_back("add a `__construct__` that takes them");
		c->res = newRes(Resolved::Constructor, "__construct__", cd->name);
		return tClass(cd->name);
	}
	std::vector<std::shared_ptr<FuncInfo>> cands = *ms;
	// the constructor of a parent may be private/protected: not our concern here (same rule as methods)
	TypeP r = strictUserCall(*this, c, c->args, cands, "the constructor of '" + cd->name + "'", Resolved::Constructor, &c->modes);
	if (c->res)
		const_cast<Resolved *>(c->res)->owner = cd->name;
	(void)r;
	return tClass(cd->name);
}

// `kind()` where `kind: class[Shape]`: the constructor of Shape is checked (a subclass may take other arguments: the VM decides then); a bare `class` gives an `object`
TypeP StrictTc::callClassValue(CallExpr *c, TypeP ct) {
	ClassData *cd = ct->name.empty() ? nullptr : findClass(ct->name);
	if (cd && !cd->isEnum) {
		TypeP r = constructorCall(c, cd);
		c->res = newRes(Resolved::FunctionValue, c->name, ""); // not a plain constructor call: the class is only known at run time
		return r;
	}
	for (auto *a : c->args)
		expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
	return tClass("object");
}

// the result of `max(a, b)`, `sorted(xs)`, `list(obj)`, `length(obj)` ... on objects that define the hook the VM calls; null when no hook fits
TypeP StrictTc::classHookResult(CallExpr *c) {
	const std::string &n = c->name;
	auto cls = [&](size_t i) -> const std::string * { return i < c->args.size() && c->args[i]->sty && c->args[i]->sty->k == TK::Class ? &c->args[i]->sty->name : nullptr; };
	auto ordered = [&](const std::string &k) { return findMethods(k, "__less__") || findMethods(k, "__greater__"); };
	if ((n == "max" || n == "min") && c->args.size() >= 2) { // max(a, b, ...) of one class
		const std::string *k = cls(0);
		for (size_t i = 0; k && i < c->args.size(); i++)
			if (!cls(i) || *cls(i) != *k)
				k = nullptr;
		return k && ordered(*k) ? tClass(*k) : nullptr;
	}
	if ((n == "max" || n == "min" || n == "sorted") && !c->args.empty() && c->args[0]->sty && c->args.size() <= (n == "sorted" ? 2u : 1u)) { // over a list / tuple / set of objects
		TypeP el = strictIterElem(c->args[0]->sty);
		if (el && el->k == TK::Class && ordered(el->name))
			return n == "sorted" ? tList(el) : el;
		return nullptr;
	}
	if (c->args.size() != 1 || !cls(0))
		return nullptr;
	const std::string &k = *cls(0);
	auto hook = [&](const char *m) { auto *ms = findMethods(k, m); return ms && !ms->empty() ? (*ms)[0] : nullptr; };
	if (n == "length")
		return hook("__count__") ? tInt() : nullptr;
	static const std::map<std::string, std::pair<const char *, TK>> conv = {{"list", {"__to_list__", TK::List}}, {"set", {"__to_set__", TK::Set}}, {"tuple", {"__to_tuple__", TK::Tuple}}, {"dict", {"__to_dict__", TK::Dict}}, {"range", {"__to_range__", TK::Range}}, {"vector", {"__to_vector__", TK::Vector}}};
	auto it = conv.find(n);
	if (it != conv.end()) {
		auto h = hook(it->second.first);
		return h && h->ret && h->ret->k == it->second.second ? h->ret : nullptr;
	}
	return nullptr;
}

TypeP StrictTc::call(CallExpr *c, TypeP expected) {
	if (c->nativeSpec)
		return nativeCtor(c);
	if (c->callee) {
		TypeP ft = expr(c->callee);
		if (ft->k == TK::Func)
			return funcValueCall(c, ft, c->args, "this function value");
		if (ft->k == TK::Class) {
			if (auto *ms = findMethods(ft->name, "__call__")) {
				std::vector<std::shared_ptr<FuncInfo>> cands = *ms;
				return strictUserCall(*this, c, c->args, cands, "'" + ft->name + ".__call__'", Resolved::Magic, &c->modes);
			}
		}
		if (ft->k == TK::ClassObj) // a class held in a value: calling it makes an instance of the class (or a subclass)
			return callClassValue(c, ft);
		for (auto *a : c->args)
			expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
		if (refuseVar(ft, "a call", c))
			return tInvalid();
		if (ft->k != TK::Invalid)
			err("not-callable", "a value of type " + ft->str() + " is not callable", c->line, c->col, "", ft->str());
		return tInvalid();
	}
	const std::string &name = c->name;
	{
		TypeP cr;
		if (concCall(c, expected, &cr))
			return cr;
	}
	std::string gname = name; // generics 5: inside an instance of an imported generic the bare name of another generic of its module (registered `m.g` for the namespace form)
	if (inImported && !gen::decl(name) && !lookup(name)) { std::string q = gen::bareAlias(name); if (!q.empty()) gname = q; }
	if (const GenericDecl *gd = gen::decl(gname)) {
		if (gd->priv && !inImported) {
			err("private-name", "'" + name + "' is private in the module \"" + gd->importPath + "\"", c->line, c->col, name, "private")
				.helps.push_back("a name under `#private:` is for the module's own code: use a public name, or move '" + name + "' above `#private:` in the module");
			for (auto *a : c->args)
				expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
			return tInvalid();
		}
		VarInfo *plain = lookup(name);
		if (!plain && bareNamespaceClass(gd, name, c->line, c->col)) {
			for (auto *a : c->args)
				expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
			return tInvalid();
		}
		if (!plain && !gd->isClass && gen::overloads(gname).size() > 1)
			return genericOverloadCall(c, gen::overloads(gname), expected);
		if (!plain)
			return genericCall(c, *gd, expected);
		if (!gd->isClass && plain->kind == VarInfo::Function) // a generic function next to a plain one of its name
			return genericOverloadCall(c, gen::overloads(gname), expected);
	}
	if (name == "cppCompile") { // S0013 reports it
		for (auto *a : c->args)
			expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
		return tInvalid();
	}
	if (name == "super") {
		for (auto *a : c->args)
			expr(a);
		return tAny("super");
	}
	VarInfo *vi = lookup(name);
	if (vi) {
		switch (vi->kind) {
		case VarInfo::Function: {
			std::vector<std::shared_ptr<FuncInfo>> cands = vi->funcs; // a copy: checking the arguments may rebuild the scopes
			return strictUserCall(*this, c, c->args, cands, "'" + name + "'", Resolved::UserFunction, &c->modes);
		}
		case VarInfo::Class: {
			ClassData *cd = findClass(vi->cls);
			if (cd)
				return constructorCall(c, cd);
			break;
		}
		case VarInfo::Import:
		case VarInfo::Local:
		case VarInfo::Param:
		case VarInfo::Global: {
			if (vi->type && vi->type->k == TK::Any && vi->type->name == "@fn") {
				bool found = false;
				TypeP r = sigCall("@" + vi->module, name, vi->module + "." + name, c->args, nullptr, c, &found, Resolved::ModuleFunction, vi->module, false);
				return r;
			}
			TypeP t = varType(name, vi);
			if (t->k == TK::Func)
				return funcValueCall(c, t, c->args, "'" + name + "'");
			if (t->k == TK::Class)
				if (auto *ms = findMethods(t->name, "__call__")) {
					std::vector<std::shared_ptr<FuncInfo>> cands = *ms;
					return strictUserCall(*this, c, c->args, cands, "'" + name + "'", Resolved::Magic, &c->modes);
				}
			if (t->k == TK::ClassObj)
				return callClassValue(c, t);
			for (auto *a : c->args)
				expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
			if (refuseVar(t, "a call", c))
				return tInvalid();
			if (t->k != TK::Invalid)
				err("not-callable", "'" + name + "' is a " + t->str() + ", not a function", c->line, c->col, name, t->str());
			return tInvalid();
		}
		default:
			break;
		}
	}
	if (name == "vector" && vectorLib) { // S19 library Vector: `vector(1, 2, 3)`; no arguments gives [0.0, 0.0, 0.0]
		TypeP el = c->args.empty() ? tFloat() : nullptr;
		for (auto *a : c->args) {
			if (isNamedArg(a)) {
				expr(static_cast<BinExpr *>(a)->right);
				err("bad-call", "'vector' does not take named arguments", a->line, a->col, "", "named argument");
				return tInvalid();
			}
			TypeP t = expr(a);
			if (t->k == TK::Invalid)
				continue;
			if (t->k == TK::Class && c->args.size() == 1)
				if (TypeP h = classHookResult(c)) { // vector(obj) with the object's vector hook
					c->res = newRes(Resolved::Builtin, name, "", nullptr, 0, "vector(object) -> " + h->str());
					return h;
				}
			if (!t->isNum()) {
				err("type-mismatch", "a vector holds numbers, found " + t->str(), a->line, a->col, "", t->str());
				continue;
			}
			el = el ? (strictJoin(el, t) ? strictJoin(el, t) : tFloat()) : t;
		}
		if (!el)
			return tInvalid();
		TypeP r = tVector(el);
		c->res = newRes(Resolved::Builtin, name, "", nullptr, 0, "vector(...) -> " + r->str());
		return r;
	}
	// built-in functions
	if (name == "list" || name == "dict" || name == "set" || name == "tuple" || name == "vector") {
		if (c->args.empty()) {
			if (name == "tuple") { // tuple() is the empty tuple: no element, so nothing to infer
				c->res = newRes(Resolved::Builtin, name, "", nullptr, 0, "tuple() -> tuple[]");
				return tTuple({});
			}
			if (expected && ((name == "list" && expected->k == TK::List) || (name == "dict" && expected->k == TK::Dict) || (name == "set" && expected->k == TK::Set) || (name == "vector" && expected->k == TK::Vector))) {
				c->res = newRes(Resolved::Builtin, name, "", nullptr, 0, name + "() -> " + expected->str());
				return expected;
			}
			err("cannot-infer-type", name + "() creates an empty " + name + " whose element type cannot be inferred", c->line, c->col, name, "empty " + name)
				.helps.push_back("write the type where it is stored: `let x: " + std::string(name == "dict" ? "dict[str, int]" : name + "[int]") + " = " + name + "()`");
			return tInvalid();
		}
	}
	if (name == "dict" && !c->args.empty() && std::all_of(c->args.begin(), c->args.end(), [](Expr *a) { return isNamedArg(a); })) { // `dict("a": 1, "b": 2)` / `dict(a: 1)`: typed like the dict literal {"a": 1, "b": 2}
		DictExpr de({});
		de.line = c->line;
		de.col = c->col;
		for (auto *a : c->args) {
			auto *b = static_cast<BinExpr *>(a);
			if (b->left->type == ExprType::VAR) { // the VM takes the name as the key (a string)
				auto *k = new StringExpr(static_cast<VarExpr *>(b->left)->name);
				k->line = b->left->line;
				k->col = b->left->col;
				b->left = k;
			}
			de.items.push_back({b->left, b->right});
		}
		TypeP t = dictLit(&de, expected);
		c->res = newRes(Resolved::Builtin, name, "", nullptr, 0, "dict(k: v, ...) -> " + t->str());
		return t;
	}
	bool known = !strictRows("", name).empty();
	if (!known) {
		for (auto *a : c->args)
			expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
		if (name == "dict")
			if (TypeP h = classHookResult(c)) { // dict(obj) with `__to_dict__`
				c->res = newRes(Resolved::Builtin, name, "", nullptr, 0, name + "(object) -> " + h->str());
				return h;
			}
		for (auto &k : knownBuiltins)
			if (k == name) {
				err("no-signature", "the built-in '" + name + "' has no strict signature yet", c->line, c->col, name, "no signature")
					.helps.push_back("covered built-ins: " + std::string("println print eprintln eprint length input int float bool bigint string list set typeof isConst isLocked repr exit range max min sum abs round chr ord divmod clamp sorted reversed enumerate any all zip swap"));
				return tInvalid();
			}
		if (dynImport) return tInvalid();
		Diagnostic &d = err("unknown-name", "'" + name + "' is not defined", c->line, c->col, name, "not declared");
		std::vector<std::string> names;
		for (auto &sc : scopes)
			for (auto &kv : sc)
				names.push_back(kv.first);
		for (auto &k : knownBuiltins)
			names.push_back(k);
		std::string guess = closestMatch(name, names);
		d.helps.push_back(guess.empty() ? "declare the function first" : "did you mean '" + guess + "'?");
		return tInvalid();
	}
	for (auto *a : c->args)
		if (isNamedArg(a) && !isPctArg(a)) {
			err("bad-call", "the built-in '" + name + "' got a pair `" + argNameOf(a) + " = ...`, not a named argument", a->line, a->col, "", "named argument")
				.helps.push_back("a named argument is written `%" + argNameOf(a) + " = value`");
			return tInvalid();
		}
	bool found = true;
	size_t before = out.size();
	TypeP r = sigCall("", name, "'" + name + "'", c->args, nullptr, c, &found, Resolved::Builtin, "", false);
	if (name == "typeof" && c->args.size() == 1 && c->args[0]->sty) { // D191: a native container has its own name (the VM holds it as a list / instance)
		TypeP at = c->args[0]->sty;
		c->nativeTag = isStackArray(at) ? "stack_array" : isSpan(at) ? "span" : isBitset(at) ? "bitset" : isOrdered(at) ? "ordered_map" : "";
	}
	if (out.size() > before) { // a built-in handed an object: the VM runs the object's hook (`__less__`, `__to_list__`, `__count__`)
		if (TypeP h = classHookResult(c)) {
			out.resize(before);
			c->res = newRes(Resolved::Builtin, name, "", nullptr, 0, name + "(object) -> " + h->str());
			return h;
		}
	}
	if (name == "range" && r->k == TK::Range) { // S22: the element type follows the arguments (as for `a..b..s`)
		bool anyFloat = false, unsure = false;
		for (auto *a : c->args) {
			TypeP t = a->sty ? strictEnumUnder(a->sty) : tInvalid();
			if (t->k == TK::Float) anyFloat = true;
			else if (t->k != TK::Int && t->k != TK::Fixed && t->k != TK::Bool && t->k != TK::BigInt) unsure = true;
		}
		return anyFloat ? tRangeOf(tFloat()) : unsure ? r : tRangeOf(tInt());
	}
	return r;
}


// D211: `%name = value` arguments of a built-in call. Every row that can take the names gives a binding (a position for each argument); the rows with
// the same binding stay candidates, and `args` is rewritten into the positional call (a skipped parameter gets its default as a literal), so the type check,
// the VM bytecode and the native code are those of the positional call.
bool StrictTc::bindNamedArgs(const std::vector<const SigRow *> &rows, const std::string &shown, std::vector<Expr *> &args, std::vector<const SigRow *> &chosen, Expr *node) {
	std::vector<std::string> given;
	given.reserve(args.size());
	for (auto *a : args) given.push_back(isPctArg(a) ? argNameOf(a) : "");
	NamedBind first;
	std::vector<NamedBind> binds;
	std::string problem, pname;
	std::string kind0;
	for (const SigRow *r : rows) {
		NamedBind nb = strictBindNames(r, given);
		if (nb.ok) {
			if (chosen.empty()) first = nb;
			if (chosen.empty() || (nb.src == first.src && nb.fill == first.fill)) chosen.push_back(r);
		} else {
			auto rank = [](const std::string &k) { return k == "arity" || k == "nonames" ? 0 : k == "unknown" ? 1 : 2; }; // the row that came closest tells what is wrong
			if (problem.empty() || rank(nb.kind) > rank(kind0)) { problem = nb.problem; kind0 = nb.kind; pname = nb.name; }
		}
	}
	if (chosen.empty()) {
		for (auto *a : args) if (isPctArg(a)) expr(static_cast<BinExpr *>(a)->right); else expr(a);
		if (kind0 == "arity") { err("bad-call", "wrong number of arguments for " + shown + ": got " + std::to_string(args.size()), node->line, node->col, "", ""); return false; }
		if (kind0 == "unknown") problem = strictUnknownName(rows, given, pname);
		Diagnostic &d = err("bad-call", shown + " " + problem, node->line, node->col, pname, "named argument");
		if (kind0 == "unknown" && !pname.empty()) {
			std::string guess = closestMatch(pname, strictParamNames(rows));
			if (!guess.empty()) d.helps.push_back("did you mean '%" + guess + "'?");
		}
		std::string cands;
		for (const SigRow *r : rows) cands += "  " + (r->text[0] == '.' ? r->text.substr(1) : r->text) + "\n";
		d.helps.push_back("the signatures are:\n" + cands.substr(0, cands.size() - 1));
		return false;
	}
	// the order of evaluation is the order written: moving an argument that can run code past another is refused
	std::vector<Expr *> pos;
	int lastSrc = -1;
	bool moved = false;
	for (size_t p = 0; p < first.src.size(); p++) {
		int s = first.src[p];
		if (s < 0) continue;
		if (s < lastSrc) moved = true;
		lastSrc = std::max(lastSrc, s);
	}
	if (moved)
		for (auto *a : args) {
			bool impure = false;
			sw::visit(isPctArg(a) ? static_cast<BinExpr *>(a)->right : a, [&](Expr *x) { impure |= x->type == ExprType::CALL || x->type == ExprType::METHOD_CALL || x->type == ExprType::INC_DEC; });
			if (impure) {
				err("bad-call", "the named arguments of " + shown + " are written in another order than the parameters, and one of them runs code: its order of evaluation would change", node->line, node->col, "", "named argument")
					.helps.push_back("write them in the order of the parameters, or compute the value first with `let`");
				for (auto *b : args) if (isPctArg(b)) expr(static_cast<BinExpr *>(b)->right); else expr(b);
				return false;
			}
		}
	for (size_t p = 0; p < first.src.size(); p++) {
		int s = first.src[p];
		if (s >= 0) { pos.push_back(isPctArg(args[s]) ? static_cast<BinExpr *>(args[s])->right : args[s]); continue; }
		std::string text;
		char k = strictDefaultKind(first.fill[p], &text);
		Expr *lit = k == 'b' ? (Expr *)new BoolExpr(text == "true") : k == 's' ? (Expr *)new StringExpr(text) : k == 'n' ? (Expr *)new VarExpr("None") : (Expr *)new NumberExpr(atof(text.c_str()), k == 'f', text);
		lit->line = node->line;
		lit->col = node->col;
		pos.push_back(lit);
	}
	for (auto *a : args) // `println(a, b, %sep = ", ")`: stays a named argument, sigCall checks its type
		if (isPctArg(a) && std::find(chosen[0]->kwNames.begin(), chosen[0]->kwNames.end(), argNameOf(a)) != chosen[0]->kwNames.end()) pos.push_back(a);
	args = std::move(pos);
	return true;
}

TypeP StrictTc::sigCall(const std::string &scope, const std::string &name, const std::string &shown, std::vector<Expr *> &args, TypeP recv, Expr *node, bool *found, Resolved::Kind kind, const std::string &owner, bool constRecv) {
	auto &all = strictRows(scope, name);
	*found = !all.empty();
	if (!all.empty() && std::any_of(args.begin(), args.end(), isPctArg)) {
		std::vector<const SigRow *> chosen;
		if (!bindNamedArgs(all, shown, args, chosen, node)) return tInvalid();
		const std::vector<Expr *> byName(std::find_if(args.begin(), args.end(), isPctArg), args.end());
		args.resize(args.size() - byName.size());
		TypeP r = sigCallRows(chosen, all, scope, name, shown, args, recv, node, found, kind, owner, constRecv);
		for (auto *a : byName) {
			auto *b = static_cast<BinExpr *>(a);
			const size_t k = std::find(chosen[0]->kwNames.begin(), chosen[0]->kwNames.end(), argNameOf(a)) - chosen[0]->kwNames.begin();
			TypeP want = chosen[0]->kwTypes[k], got = expr(b->right, want->k == TK::Any ? nullptr : want);
			Bindings none;
			none.lib = chosen[0]->lib;
			if (got->k != TK::Invalid && !strictUnify(want, got, none) && !strictAssignable(got, want) && !(chosen[0]->lib && got->k == TK::None))
				err("type-mismatch", "'" + argNameOf(a) + "' of " + shown + " takes " + want->str() + ", not " + got->str(), b->right->line, b->right->col, "", got->str());
			a->sty = tAny();
			args.push_back(a);
		}
		return r;
	}
	return sigCallRows(all, all, scope, name, shown, args, recv, node, found, kind, owner, constRecv);
}

// Can this literal be a value of type t, as far as its shape tells (`[[x, 1.5]]` is a list[list[float]], not a list[list[list[float]]])?
bool StrictTc::literalFits(Expr *e, TypeP t) {
	if (t->k == TK::Any || hasVars(t)) return true;
	if (t->k == TK::Union) return std::any_of(t->args.begin(), t->args.end(), [&](TypeP m) { return literalFits(e, m); });
	const bool list = e->type == ExprType::LIST, box = t->k == TK::List || t->k == TK::Dict || t->k == TK::Set || t->k == TK::Tuple;
	if (list && t->k == TK::List) return static_cast<ListExpr *>(e)->elements.empty() || literalFits(static_cast<ListExpr *>(e)->elements[0], t->args[0]);
	if (list || e->type == ExprType::DICT || e->type == ExprType::SET) return e->type == ExprType::DICT ? t->k == TK::Dict : e->type == ExprType::SET && t->k == TK::Set;
	if (e->type == ExprType::NUMBER) return !box && t->k != TK::Str && !(t->k == TK::Int && static_cast<NumberExpr *>(e)->isFloat);
	if (e->type == ExprType::STRING) return !box && t->k != TK::Int && t->k != TK::Float;
	if (VarInfo *v = e->type == ExprType::VAR ? lookup(static_cast<VarExpr *>(e)->name) : nullptr; v && v->type && v->type->k != TK::Invalid) return strictAssignable(varType(static_cast<VarExpr *>(e)->name, v), t);
	return true;
}

TypeP StrictTc::sigCallRows(const std::vector<const SigRow *> &rows, const std::vector<const SigRow *> &all, const std::string &scope, const std::string &name, const std::string &shown, std::vector<Expr *> &args, TypeP recv, Expr *node, bool *found, Resolved::Kind kind, const std::string &owner, bool constRecv) {
	*found = !rows.empty();
	if (rows.empty()) {
		for (auto *a : args)
			expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
		return tInvalid();
	}
	// the argument types (empty literals and lambdas take their type from the first row of matching arity)
	std::vector<TypeP> types(args.size(), tInvalid());
	std::vector<size_t> empties;
	const std::string from = recv && recv->k == TK::Class ? recv->name : scope.compare(0, 1, "@") == 0 ? scope.substr(1) : scope;
	const bool ofLibrary = strictLibrary(from.substr(0, from.find('.'))) != nullptr;
	for (size_t i = 0; i < args.size(); i++) {
		Expr *a = args[i];
		if (a->type == ExprType::SPREAD) {
			err("bad-call", "a spread argument cannot be passed to the built-in " + shown, a->line, a->col, "", "");
			return tInvalid();
		}
		TypeP hint = nullptr, asIs = nullptr;
		if (a->type == ExprType::LIST || a->type == ExprType::DICT || a->type == ExprType::SET || a->type == ExprType::LAMBDA) {
			auto fits = [&](const SigRow *r) { return i < r->params.size() && literalFits(a, r->params[i]); };
			const bool byShape = ofLibrary && rows.size() > 1 && a->type != ExprType::LAMBDA && std::any_of(rows.begin(), rows.end(), fits); // the forms of a library function: the first one the literal fits
			for (const SigRow *r : rows)
				if ((i < r->params.size() || r->variadic) && (!byShape || fits(r))) {
					Bindings b;
					if (recv)
						strictUnify(r->recv, recv, b);
					TypeP pt = r->params[std::min(i, r->params.size() - 1)];
					if (recv && recv->k == TK::List && (name == "append" || name == "insert")) { // the VM stores `rows.append([6])` in a list[list[float]] as [6.0]
						hint = strictSubst(pt, b, recv);
						break;
					}
					if (a->type == ExprType::DICT && !static_cast<DictExpr *>(a)->items.empty()) { // `{"on_change": f, "width": 3}` for a library's bare `dict`, alone or in a union: each value is what it is
						auto bare = [](TypeP m) { return m->k == TK::Dict && m->args[1]->k == TK::Any && m->args[1]->name.empty(); };
						if (bare(pt)) asIs = pt;
						else if (pt->k == TK::Union)
							for (TypeP m : pt->args) if (bare(m)) asIs = m;
						if (asIs) break;
					}
					if (pt->k == TK::Any && pt->name.empty() && (a->type == ExprType::DICT || a->type == ExprType::LIST) && ofLibrary) { // a library's `any` (`Json.stringify({"a": 1, "b": [1, "x"]})`): the same, at every level of the literal
						asIs = pt;
						break;
					}
					if (r->lib && pt->k == TK::Union) // `Pt | dict[str, int | str]`: the literal is typed by the member it can be
						for (TypeP m : pt->args)
							if (m->k == (a->type == ExprType::LIST ? TK::List : a->type == ExprType::DICT ? TK::Dict : a->type == ExprType::SET ? TK::Set : TK::Func) && !hint) hint = m;
					if (hint && hint->k != TK::Func && !hint->args.empty() && hint->args[0]->k != TK::Any) break;
					hint = nullptr;
					if (pt->k == TK::Any || pt->k == TK::Union || pt->k == TK::Func)
						break;
					Bindings b2 = b;
					hint = pt;
					break;
				}
			// a library's bare `dict` or `list`: an empty literal says nothing about its elements, and needs not
			if (hint && hint->k == TK::Dict && hint->args[1]->k == TK::Any && a->type == ExprType::DICT && static_cast<DictExpr *>(a)->items.empty())
				hint = tDict(tNone(), tNone());
			if (hint && hint->k == TK::List && hint->args[0]->k == TK::Any)
				hint = a->type == ExprType::LIST && static_cast<ListExpr *>(a)->elements.empty() ? tList(tNone()) : nullptr;
		}
		if (!hint && scope.empty() && (isPrintFn(name) || name == "string" || name == "repr" || name == "typeof")) {
			// an empty `[]`, `{}`, `{,}`, `list()`, `set()`, `dict()` handed to print: nothing is ever stored in it, so its element type is `None` (prints as the empty collection)
			std::string cn = a->type == ExprType::CALL && static_cast<CallExpr *>(a)->args.empty() && !static_cast<CallExpr *>(a)->callee ? static_cast<CallExpr *>(a)->name : "";
			if ((a->type == ExprType::LIST && static_cast<ListExpr *>(a)->elements.empty()) || cn == "list")
				hint = tList(tNone());
			else if ((a->type == ExprType::SET && static_cast<SetExpr *>(a)->elements.empty()) || cn == "set")
				hint = tSet(tNone());
			else if ((a->type == ExprType::DICT && static_cast<DictExpr *>(a)->items.empty()) || cn == "dict")
				hint = tDict(tNone(), tNone());
		}
		if (a->type == ExprType::NUMBER && recv && recv->k == TK::Fixed) // `a.wrapping_add(10)`: a literal next to a fixed-width receiver takes its kind
			hint = recv;
		if (a->type == ExprType::NUMBER && recv && recv->k == TK::Class && recv->name == "atomic" && !recv->args.empty() && recv->args[0]->k == TK::Fixed) // `a.add(1)` on an Atomic[int8]
			hint = recv->args[0];
		TypeP fnHint = nullptr; // a built-in passed by name (`xs.map(abs)`): the function type the parameter wants picks the row
		if (a->type == ExprType::VAR || a->type == ExprType::GET)
			for (const SigRow *r : rows)
				if (i < r->params.size() && r->params[i]->k == TK::Func) {
					Bindings b;
					if (recv)
						strictUnify(r->recv, recv, b);
					std::vector<TypeP> ps;
					for (TypeP pa : r->params[i]->args)
						ps.push_back(strictSubst(pa, b, recv));
					TypeP rr = strictSubst(r->params[i]->ret, b, recv);
					fnHint = tFunc(ps, rr->k == TK::Invalid ? tAny() : rr);
					break;
				}
		if (!asIs && (!hint || hasVars(hint)) && isEmptyLiteral(a)) { // `groups.get(k, [])`: typed below, from the receiver and the other arguments
			empties.push_back(i);
			continue;
		}
		types[i] = expr(a, asIs ? asIs : fnHint ? fnHint : hint && hint->k != TK::Any && !hasVars(hint) ? hint : nullptr);
	}
	for (size_t i : empties) {
		TypeP hint = nullptr;
		for (const SigRow *r : rows) {
			Bindings b;
			if ((!r->variadic && args.size() > r->params.size()) || (recv && !strictUnify(r->recv, recv, b)))
				continue;
			bool ok = true;
			for (size_t j = 0; j < args.size() && ok; j++)
				ok = strictUnify(r->params[std::min(j, r->params.size() - 1)], types[j], b);
			if (!ok)
				continue;
			TypeP want = r->params[std::min(i, r->params.size() - 1)];
			TypeP h = hasVars(want) ? strictSubst(want, b, recv ? recv : tInvalid()) : tInvalid();
			if (h->k != TK::Invalid && h->k != TK::Any && !hasVars(h)) {
				hint = h;
				break;
			}
		}
		types[i] = expr(args[i], hint);
	}
	bool anyInvalid = false;
	for (TypeP t : types)
		anyInvalid |= t->k == TK::Invalid;
	const SigRow *chosen = nullptr;
	Bindings chosenB;
	for (const SigRow *r : rows) {
		size_t req = 0;
		for (size_t i = 0; i < r->params.size(); i++)
			if (!r->optional[i] && !(r->variadic && i + 1 == r->params.size()))
				req++;
		if (args.size() < req || (!r->variadic && args.size() > r->params.size()))
			continue;
		Bindings b;
		b.lib = r->lib;
		if (recv) {
			b.v["$self"] = recv;
			// a concrete scalar receiver pattern (`int`, `float`) must match exactly: `float.round(int)` is not `int.round(int)`
			TypeP rp = r->recv;
			bool scalarPat = rp && (rp->k == TK::Int || rp->k == TK::Float || rp->k == TK::BigInt || rp->k == TK::Str);
			if (scalarPat ? rp != recv : !strictUnify(rp, recv, b))
				continue;
		}
		bool ok = true;
		for (size_t i = 0; i < args.size() && ok; i++) {
			TypeP pat = r->params[std::min(i, r->params.size() - 1)];
			ok = strictUnify(pat, types[i], b);
			if (!ok && r->lib && i < r->optional.size() && (r->optional[i] || (i < r->ref.size() && r->ref[i]))) { // None leaves an optional parameter of a library out; a variable it writes to may hold None before
				if (types[i]->k == TK::None) ok = true;
				else if (types[i]->k == TK::Union && types[i]->hasNone()) {
					std::vector<TypeP> rest;
					for (TypeP m : types[i]->args) if (m->k != TK::None) rest.push_back(m);
					ok = strictUnify(pat, rest.size() == 1 ? rest[0] : tUnion(rest), b);
				}
			}
		}
		if (!ok)
			continue;
		chosen = r;
		chosenB = b;
		break;
	}
	if (!chosen) {
		if (anyInvalid)
			return tInvalid();
		std::string argl;
		for (size_t i = 0; i < types.size(); i++)
			argl += (i ? ", " : "") + types[i]->str();
		std::string cands;
		for (const SigRow *r : rows)
			cands += "  " + r->text + "\n";
		bool arityOnly = true;
		for (const SigRow *r : rows) {
			size_t req = 0;
			for (size_t i = 0; i < r->params.size(); i++)
				if (!r->optional[i] && !(r->variadic && i + 1 == r->params.size()))
					req++;
			if (!(args.size() < req || (!r->variadic && args.size() > r->params.size())))
				arityOnly = false;
		}
		Diagnostic &d = err(arityOnly ? "bad-call" : "overload-resolution", std::string(arityOnly ? "wrong number of arguments for " : "no signature of ") + shown + (arityOnly ? ": got " + std::to_string(args.size()) : " takes (" + argl + ")") + (recv ? " on a " + recv->str() : ""), node->line, node->col, "", "");
		d.helps.push_back("the signatures are:\n" + cands.substr(0, cands.size() - 1));
		return tInvalid();
	}
	for (size_t i = 0; i < args.size() && i < chosen->ref.size(); i++) // a library reference out-parameter: the call writes `@x`, and x must be writable
		if (chosen->ref[i]) {
			Expr *a = args[i];
			if (chosen->lib && chosen->optional[i] && types[i]->k == TK::None) continue; // left out
			if (a->type != ExprType::OWNERSHIP || static_cast<OwnershipExpr *>(a)->mode != CopyMode::REF || !lvalue(static_cast<OwnershipExpr *>(a)->expr)) {
				err("bad-call", "argument " + std::to_string(i + 1) + " of " + shown + " is a reference parameter: pass a variable written `@x`", a->line, a->col, "", "reference parameter");
				return tInvalid();
			}
			auto fits = [](TypeP part, TypeP var) { // the library stores the value as it is: nothing turns an int into a float there
				for (TypeP v : var->k == TK::Union ? var->args : std::vector<TypeP>{var})
					if (v->k == TK::Invalid || v->k == TK::Any || v->k == TK::Json || v->str() == part->str()) return true;
				return false;
			};
			TypeP gives = strictSubst(chosen->params[i], chosenB, recv ? recv : tInvalid());
			for (TypeP part : gives->k == TK::Union ? gives->args : std::vector<TypeP>{gives})
				if (part->k != TK::Any && part->k != TK::Invalid && part->k != TK::Class && !hasVars(part) && !fits(part, types[i])) {
					Diagnostic &d = err("type-mismatch", shown + " writes " + gives->str() + " through argument " + std::to_string(i + 1) + ", which is " + types[i]->str(), a->line, a->col, "", types[i]->str());
					d.helps.push_back("declare the variable as " + gives->str());
					return tInvalid();
				}
			std::string cw;
			if (isConstTarget(static_cast<OwnershipExpr *>(a)->expr, &cw, true))
				err("const-write", shown + " writes through argument " + std::to_string(i + 1) + ", which is const (ConstError at run time)", a->line, a->col, "", "const");
		}
	if (chosen->needsNumeric) {
		auto it = chosenB.v.find("T");
		const bool fixed = it != chosenB.v.end() && it->second->k == TK::Fixed && it->second->name != "ptr" && (name == "sum" || name == "product" || name == "cumsum" || name == "diff"); // (the others work with floats)
		if (it != chosenB.v.end() && it->second->k != TK::Invalid && !it->second->isNum() && !fixed && !(it->second->k == TK::Union && !it->second->hasNone())) {
			err("operator-type", shown + " needs a collection of numbers, found " + recv->str(), node->line, node->col, "", recv->str());
			return tInvalid();
		}
		if (it != chosenB.v.end() && it->second->k == TK::Union) {
			err("operator-type", shown + " needs a collection of one number type, found " + recv->str(), node->line, node->col, "", recv->str());
			return tInvalid();
		}
	}
	auto bound = [&](const char *v) { auto it = chosenB.v.find(v); return it == chosenB.v.end() ? nullptr : it->second; };
	if (TypeP n = recv && recv->k == TK::Fixed && name.find("_shl") != std::string::npos && !types.empty() ? types[0] : nullptr; n && n->k != TK::Int && n->k != TK::Invalid && !(n->k == TK::Fixed && n->name != "ptr" && n->name.compare(0, 5, "float") != 0))
		err("operator-type", shown + " needs an int count, found " + n->str(), args[0]->line, args[0]->col, "", n->str());
	if (TypeP u = name == "sum_by" ? bound("U") : nullptr; u && !u->isNum() && u->k != TK::Fixed && u->k != TK::Invalid && u->k != TK::Union)
		err("operator-type", shown + " needs a function that returns numbers, found " + u->str(), node->line, node->col, "", u->str());
	if (TypeP t = bound("T"), u = recv && recv->k == TK::List && name == "reverse" && args.size() == 2 ? bound("U") : nullptr; t && u && t->str() != u->str() && !(args[0]->type == ExprType::BOOL && !static_cast<BoolExpr *>(args[0])->value))
		err("type-mismatch", shown + " stores what the function returns in the list itself: it returns " + u->str() + ", the list holds " + t->str() + " (TypeError at run time)", node->line, node->col, "", u->str())
			.helps.push_back("`reverse(false, fn)` gives a new list and leaves this one alone");
	if ((chosen->mutating || (name == "flatten" && recv && recv->k == TK::List)) && constRecv) { // (flatten() is not marked in the table: the list takes another type)
		const size_t at = std::find(chosen->names.begin(), chosen->names.end(), "mutate") - chosen->names.begin(); // `xs.sort(true, false)`: a sorted copy
		const bool copyFlag = at < args.size() && args[at]->type == ExprType::BOOL && !static_cast<BoolExpr *>(args[at])->value;
		if (!copyFlag)
			err("const-write", shown + " changes its receiver, which is const (ConstError at run time)", node->line, node->col, "", "const")
				.helps.push_back("work on a copy: `$x`, or drop `const`");
	}
	const bool clamps = name == "clamp" || name == "Clamp";
	if (!quiet && !dynamicFile && (recv || clamps)) // `f.get(9, 1)`, `clamp(x, 0, 1)` on floats: an int argument the call may give back is widened, as `let x: float = 1` is
		for (size_t i = 0; i < args.size(); i++) {
			TypeP pat = chosen->params[std::min(i, chosen->params.size() - 1)];
			const ExprType et = args[i]->type;
			if (recv && (et == ExprType::LIST || et == ExprType::SET || et == ExprType::DICT)) { // `s.union({1, 2})`, `b.items.extend([1])`: the elements of the literal too
				TypeP to = pat;
				if (pat->k == TK::Any && !pat->args.empty() && et != ExprType::DICT)
					to = et == ExprType::LIST ? tList(pat->args[0]) : tSet(pat->args[0]);
				if (pat->k != TK::Any || chosen->mutating || mentionsVar(chosen->ret, "T") || mentionsVar(chosen->ret, "V") || mentionsVar(chosen->ret, "self"))
					widenErased(args[i], strictSubst(to, chosenB, recv));
				continue;
			}
			if (types[i]->k != TK::Int || args[i]->type == ExprType::OWNERSHIP || !(clamps || (pat->k == TK::Any && (chosen->mutating || mentionsVar(chosen->ret, pat->name)))))
				continue;
			if (strictSubst(pat, chosenB, recv ? recv : tInvalid())->k != TK::Float)
				continue;
			Expr *old = args[i], *wide;
			if (old->type == ExprType::NUMBER)
				wide = new NumberExpr(static_cast<NumberExpr *>(old)->val, true);
			else {
				Expr *one = new NumberExpr(1.0, true);
				one->line = old->line, one->col = old->col, one->sty = tFloat();
				wide = new BinExpr(old, one, TokenType::STAR);
			}
			wide->line = old->line, wide->col = old->col, wide->sty = tFloat();
			args[i] = wide;
		}
	TypeP res = strictSubst(chosen->ret, chosenB, recv ? recv : tInvalid());
	if (!recv) res = strictNumResult(name, types, res);
	int idx = 0;
	for (const SigRow *r : all) {
		if (r == chosen)
			break;
		idx++;
	}
	node->res = newRes(kind, name, owner, nullptr, idx, chosen->text);
	return res;
}

TypeP strictNumResult(const std::string &name, const std::vector<TypeP> &args, TypeP res) {
	if (res->k != TK::Union || !(name == "abs" || name == "max" || name == "min" || name == "sum")) return res;
	for (TypeP t : args) {
		TypeP e = t->k == TK::Float ? t : strictIterElem(t);
		if (!e || e->k != TK::Float) return res;
	}
	return tFloat();
}

TypeP StrictTc::enumCall(MethodCallExpr *m, ClassData *cd) {
	for (auto *a : m->args)
		expr(a);
	TypeP v = cd->enumMembers.empty() ? tInt() : cd->enumMembers[0].second;
	// members of the parents count too
	for (auto &c : mro(cd->name))
		if (ClassData *x = findClass(c))
			if (!x->enumMembers.empty()) {
				v = x->enumMembers[0].second;
				break;
			}
	const std::string &n = m->method;
	auto args = [&](size_t k) {
		if (m->args.size() != k)
			err("bad-call", "Enum." + n + "() takes " + std::to_string(k) + " argument" + (k == 1 ? "" : "s") + ", got " + std::to_string(m->args.size()), m->line, m->col, n, "");
		return m->args.size() == k;
	};
	m->res = newRes(Resolved::BuiltinMethod, n, "Enum", nullptr, 0, "Enum." + n);
	if (n == "names") { args(0); return tList(tStr()); }
	TypeP member = tEnum(cd->name); // `Color.values()` holds Colors
	if (n == "values") { args(0); return tList(member); }
	if (n == "items") { args(0); return tList(tTuple({tStr(), member})); }
	if (n == "count") { args(0); return tInt(); }
	if (n == "name") {
		if (args(1) && m->args[0]->sty && !strictAssignable(m->args[0]->sty, v))
			mismatch("pass this to Enum.name", m->args[0]->sty, v, m->args[0]);
		return tStr();
	}
	if (n == "value") {
		if (args(1) && m->args[0]->sty && !strictAssignable(m->args[0]->sty, tStr()))
			mismatch("pass this to Enum.value", m->args[0]->sty, tStr(), m->args[0]);
		return member; // a missing name raises KeyError at run time, it does not return None
	}
	if (n == "has") {
		if (args(1) && m->args[0]->sty && !strictAssignable(m->args[0]->sty, v))
			mismatch("pass this to Enum.has", m->args[0]->sty, v, m->args[0]);
		return tBool();
	}
	err("no-such-member", "the enum '" + cd->name + "' has no method '" + n + "'", m->line, m->col, n, "no such method");
	return tInvalid();
}

TypeP StrictTc::superCall(MethodCallExpr *m) {
	if (!fn.cls) {
		err("no-such-member", "super() is only available inside a class", m->line, m->col, "super", "");
		for (auto *a : m->args)
			expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
		return tInvalid();
	}
	m->object->sty = tAny("super");
	std::vector<std::string> tail = mro(fn.cls->name); // the VM's super(): the next class after this one in the MRO of the object's class (the static class stands in for it)
	tail.erase(tail.begin());
	for (auto &p : tail) {
		ClassData *own = findClass(p);
		auto *ms = own && own->methods.count(m->method) ? &own->methods[m->method] : nullptr;
		if (ms) {
			std::vector<std::shared_ptr<FuncInfo>> cands = *ms;
			TypeP r = strictUserCall(*this, m, m->args, cands, "'super()." + m->method + "'", Resolved::SuperCall, nullptr);
			return m->method == "__construct__" ? tNone() : r;
		}
		ClassData *pd = findClass(p);
		if (pd && pd->isBuiltinError && m->method == "__construct__") {
			for (auto *a : m->args)
				expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
			m->res = newRes(Resolved::SuperCall, "__construct__", p);
			return tNone();
		}
	}
	for (auto *a : m->args)
		expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
	if (m->method == "__construct__" && (fn.cls->parents.empty() || m->args.empty())) // no parent constructor: the VM's super().__construct__() does nothing
		return tNone();
	err("no-such-member", "no parent of '" + fn.cls->name + "' has a method '" + m->method + "'", m->line, m->col, m->method, "no such method");
	return tInvalid();
}

// the root of `self.a.b[i]`-like chains is `self`: the part of the receiver the expression reaches
static bool rootedAtSelf(Expr *e, Expr **direct = nullptr) {
	Expr *prev = nullptr;
	while (e && (e->type == ExprType::INDEX || e->type == ExprType::GET)) {
		prev = e;
		e = e->type == ExprType::INDEX ? static_cast<IndexExpr *>(e)->base : static_cast<GetExpr *>(e)->object;
	}
	if (direct)
		*direct = prev;
	return e && e->type == ExprType::VAR && static_cast<VarExpr *>(e)->name == "self";
}

// D172: does method `name` of class `cls` (or of the class it inherits it from) write to `self`? A call on a const receiver then raises ConstError.
// Provable cases only: a store into self.x / self.x[i] / self.x.y, `self.x++`, `delete self.x`, a mutating list / set / dict / vector method on a field of
// self, and a call of another such method of the same object or of a field's class. A constructor is never asked (it builds the object).
bool StrictTc::methodMutatesSelf(const std::string &cls, const std::string &name, std::set<std::string> &visiting) {
	std::string where;
	auto *ms = findMethods(cls, name, &where);
	if (!ms || ms->empty())
		return false;
	if (!visiting.insert(cls + "." + name).second) // each method once per question: methods that call each other (a recursive descent parser) have exponentially many paths
		return false;
	static const std::set<std::string> mutatingBuiltin = {"append", "extend", "insert", "pop", "remove", "clear", "sort", "reverse", "add", "discard", "update", "setdefault", "popitem", "push", "fill", "swap", "shuffle", "resize"};
	bool any = false;
	for (auto &mi : *ms) {
		if (!mi->decl || any)
			continue;
		sw::visitStmts(mi->decl->body, [&](Stmt *s) {
			if (any)
				return;
			if (s->type == StmtType::ASSIGN) {
				auto *a = static_cast<AssignStmt *>(s);
				if (a->target && a->target->type != ExprType::VAR && rootedAtSelf(a->target))
					any = true;
			} else if (s->type == StmtType::MULTI_ASSIGN) {
				for (auto *t : static_cast<MultiAssignStmt *>(s)->targets)
					if (t && t->type != ExprType::VAR && rootedAtSelf(t))
						any = true;
			} else if (s->type == StmtType::DELETE) {
				auto *d = static_cast<DeleteStmt *>(s);
				if (d->target && d->target->type != ExprType::VAR && rootedAtSelf(d->target))
					any = true;
			}
		}, [&](Expr *x) {
			if (any)
				return;
			if (x->type == ExprType::INC_DEC) {
				Expr *t = static_cast<IncDecExpr *>(x)->expr;
				if (t && t->type != ExprType::VAR && rootedAtSelf(t))
					any = true;
			} else if (x->type == ExprType::METHOD_CALL) {
				auto *c = static_cast<MethodCallExpr *>(x);
				Expr *direct = nullptr;
				if (c->object && c->object->type == ExprType::VAR && static_cast<VarExpr *>(c->object)->name == "self") {
					if (methodMutatesSelf(cls, c->method, visiting))
						any = true;
				} else if (c->object && c->object->type == ExprType::GET && rootedAtSelf(c->object, &direct) && direct == c->object &&
							  static_cast<GetExpr *>(c->object)->object->type == ExprType::VAR) {
					// self.field.method(...): the field's type decides
					const FieldInfo *f = findField(cls, static_cast<GetExpr *>(c->object)->name);
					if (f && f->type) {
						if ((f->type->k == TK::List || f->type->k == TK::Set || f->type->k == TK::Dict || f->type->k == TK::Vector) && mutatingBuiltin.count(c->method))
							any = true;
						else if (f->type->k == TK::Class && findClass(f->type->name) && !strictOpaqueClass(f->type->name) && methodMutatesSelf(f->type->name, c->method, visiting))
							any = true;
					}
				}
			}
		});
	}
	return any;
}

// what the call (or the bound method value) `at` of `cls`.`name` does to its receiver: where the method itself writes to self, or else which subclasses override it with one that does
void StrictTc::recordSelfWrites(const Expr *at, const std::string &cls, const std::string &name) {
	auto where = [&](const std::string &c) {
		std::set<std::string> visiting;
		MutInfo mi;
		return firstSelfMutation(c, name, visiting, mi) ? mi : MutInfo{"Cannot call mutating method '" + name + "' on const object", at->line, at->col};
	};
	std::set<std::string> visiting;
	if (methodMutatesSelf(cls, name, visiting)) { gMutCalls[at] = where(cls); return; }
	std::vector<std::pair<std::string, MutInfo>> writers;
	for (auto *cs : {&classes, &hiddenClasses})
		for (auto &kv : *cs) {
			std::set<std::string> seen;
			if (kv.first != cls && descends(kv.first, cls) && methodMutatesSelf(kv.first, name, seen)) writers.push_back({kv.first, where(kv.first)});
		}
	if (!writers.empty()) gConstOverrideCls[at] = writers;
}

bool StrictTc::overrideMutatesSelf(const std::string &cls, const std::string &name) {
	for (auto *cs : {&classes, &hiddenClasses})
		for (auto &kv : *cs) {
			std::set<std::string> visiting;
			if (kv.first != cls && descends(kv.first, cls) && methodMutatesSelf(kv.first, name, visiting)) return true;
		}
	return false;
}

bool StrictTc::methodReturnsSelfState(const std::string &cls, const std::string &name) {
	std::string where;
	auto *ms = findMethods(cls, name, &where);
	if (!ms || ms->empty())
		return false;
	bool any = false;
	for (auto &mi : *ms) {
		if (!mi->decl) continue;
		sw::visitStmts(mi->decl->body, [&](Stmt *s) {
			if (s->type != StmtType::RETURN) return;
			Expr *v = static_cast<ReturnStmt *>(s)->value;
			if (v && (v->type == ExprType::GET || v->type == ExprType::INDEX || v->type == ExprType::VAR) && rootedAtSelf(v)) any = true; // (also `return self`)
		}, [&](Expr *) {});
	}
	return any;
}

// D190: the first write to `self` in the body of the method, in source order, as the VM words its ConstError (the call site of a const view raises it, where the VM would raise it inside)
bool StrictTc::firstSelfMutation(const std::string &cls, const std::string &name, std::set<std::string> &visiting, MutInfo &out) {
	std::string where;
	auto *ms = findMethods(cls, name, &where);
	if (!ms || ms->empty() || !(*ms)[0]->decl)
		return false;
	if (!visiting.insert(where + "." + name).second)
		return false;
	static const std::set<std::string> mutatingBuiltin = {"append", "extend", "insert", "pop", "remove", "clear", "sort", "reverse", "add", "discard", "update", "setdefault", "popitem", "push", "fill", "swap", "shuffle", "resize"};
	bool found = false;
	auto target = [&](Expr *t, int line, int col) {
		if (found || !t || t->type == ExprType::VAR || !rootedAtSelf(t)) return;
		found = true;
		out.line = line;
		out.col = col;
		if (t->type == ExprType::GET && static_cast<GetExpr *>(t)->object->type == ExprType::VAR) out.msg = "Cannot change property '" + static_cast<GetExpr *>(t)->name + "' of a const object";
		else out.msg = "Cannot modify a const value";
	};
	sw::visitStmts((*ms)[0]->decl->body, [&](Stmt *s) {
		if (found) return;
		if (s->type == StmtType::ASSIGN) target(static_cast<AssignStmt *>(s)->target, s->line, s->col);
		else if (s->type == StmtType::MULTI_ASSIGN) for (auto *t : static_cast<MultiAssignStmt *>(s)->targets) target(t, s->line, s->col);
	}, [&](Expr *x) {
		if (found) return;
		if (x->type == ExprType::INC_DEC) target(static_cast<IncDecExpr *>(x)->expr, x->line, x->col);
		else if (x->type == ExprType::METHOD_CALL) {
			auto *c = static_cast<MethodCallExpr *>(x);
			Expr *direct = nullptr;
			if (c->object && c->object->type == ExprType::VAR && static_cast<VarExpr *>(c->object)->name == "self") {
				std::set<std::string> v2 = visiting;
				MutInfo in;
				if (methodMutatesSelf(cls, c->method, v2)) {
					if (firstSelfMutation(cls, c->method, visiting, in)) { out = std::move(in); found = true; }
				}
			} else if (c->object && c->object->type == ExprType::GET && rootedAtSelf(c->object, &direct) && direct == c->object && static_cast<GetExpr *>(c->object)->object->type == ExprType::VAR) {
				const FieldInfo *f = findField(cls, static_cast<GetExpr *>(c->object)->name);
				if (f && f->type && (f->type->k == TK::List || f->type->k == TK::Set || f->type->k == TK::Dict || f->type->k == TK::Vector) && mutatingBuiltin.count(c->method)) {
					out = MutInfo{"Cannot call mutating method '" + c->method + "' on const object", x->line, x->col};
					found = true;
				}
			}
		}
	});
	visiting.erase(where + "." + name);
	return found;
}

TypeP StrictTc::methodCall(MethodCallExpr *m, TypeP expected) {
	if (m->object && m->object->type == ExprType::CALL && !static_cast<CallExpr *>(m->object)->callee && static_cast<CallExpr *>(m->object)->name == "super")
		return superCall(m);
	{
		TypeP cs;
		if (concStatic(m, &cs))
			return cs;
	}
	TypeP ot = unbound(expr(m->object));
	if (ot->k == TK::Var) { // generics 6: `[T: has size() -> int]`: `x.size()` is typed by the constraint
		for (auto &hm : varHasMethods(ot))
			if (hm.first == m->method) {
				std::map<std::string, TypeP> self{{ot->name, ot}}; // the constraint writes the parameter bare, the value has the constrained one
				TypeP sig = hm.second;
				if (m->args.size() != sig->args.size()) {
					for (auto *a : m->args) expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
					err("bad-call", "the method '" + m->method + "' of " + ot->str() + " takes " + std::to_string(sig->args.size()) + " argument(s) (the constraint says so), got " + std::to_string(m->args.size()), m->line, m->col, m->method, "wrong number of arguments");
					return tInvalid();
				}
				for (size_t i = 0; i < m->args.size(); i++) {
					Expr *a = m->args[i];
					if (isNamedArg(a)) {
						expr(static_cast<BinExpr *>(a)->right);
						err("bad-call", "a method declared by a `has` constraint does not take named arguments", a->line, a->col, "", "named argument");
						continue;
					}
					TypeP want = gen::subst(sig->args[i], self), got = expr(a, want);
					if (got->k != TK::Invalid && !strictAssignable(got, want)) mismatch("pass to the method '" + m->method + "'", got, want, a);
				}
				return gen::subst(sig->ret, self);
			}
	}
	if (ot->k == TK::Invalid || ot->k == TK::Var) {
		for (auto *a : m->args)
			expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
		refuseVar(ot, "the method '" + m->method + "'", m);
		return tInvalid();
	}
	if (ot->k == TK::Module && ot->name.compare(0, 5, "file:") == 0) {
		auto mit = modules.find(ot->name.substr(5));
		auto mod = mit == modules.end() ? nullptr : mit->second;
		if (!mod) {
			privateDynName(m->method, ot->name.substr(5), m->line, m->col);
			for (auto *a : m->args)
				expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
			return tInvalid();
		}
		TypeP r;
		if (privateModuleName(*mod, m->method, ot->name.substr(5), m->line, m->col)) {
			for (auto *a : m->args)
				expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
			return tInvalid();
		}
		if (m->object->type == ExprType::VAR) { // generics 4: `m.first(xs)` of a module imported in the namespace form: the instance is a function of this file
			std::string qn = static_cast<VarExpr *>(m->object)->name + "." + m->method;
			auto gds = gen::overloads(qn);
			if (!gds.empty()) {
				std::vector<CopyMode> md;
				CallExpr tmp(qn, m->args, md);
				tmp.line = m->line;
				tmp.col = m->col;
				tmp.typeArgs = m->typeArgs;
				TypeP gr = gds.size() > 1 ? genericOverloadCall(&tmp, gds, expected) : genericCall(&tmp, *gds[0], expected);
				m->args = tmp.args;
				m->typeArgs.clear();
				m->res = tmp.res;
				return gr;
			}
		}
		if (m->object->type == ExprType::VAR) { // generics 4.1: `m.Stack[int]()` / `m.Stack()` (the type comes from the declaration): a generic class of the module, its instance is a class of this file
			const GenericDecl *cg = gen::decl(m->method);
			if (cg && cg->isClass && cg->imported && !cg->priv) {
				std::vector<CopyMode> md;
				CallExpr tmp(m->method, m->args, md);
				tmp.line = m->line;
				tmp.col = m->col;
				tmp.typeArgs = m->typeArgs;
				TypeP gr = genericCall(&tmp, *cg, expected);
				m->args = tmp.args;
				m->res = tmp.res; // the type arguments stay: a later pass of the checker reads them again
				return gr;
			}
		}
		if (m->method == "keys" && m->args.empty() && !mod->funcs.count("keys")) {
			m->res = nullptr;
			return tList(tStr());
		}
		if (mod->funcs.count(m->method)) {
			std::vector<std::shared_ptr<FuncInfo>> cands = mod->funcs[m->method];
			r = strictUserCall(*this, m, m->args, cands, "'" + m->method + "'", Resolved::UserFunction, nullptr);
		} else if (mod->classes.count(m->method)) {
			ClassData *cd = mod->classes[m->method].get();
			classes[m->method] = mod->classes[m->method];
			auto *ms = findMethods(cd->name, "__construct__");
			if (ms) {
				std::vector<std::shared_ptr<FuncInfo>> cands = *ms;
				strictUserCall(*this, m, m->args, cands, "the constructor of '" + cd->name + "'", Resolved::Constructor, nullptr);
			} else
				for (auto *a : m->args)
					expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
			r = tClass(cd->name);
		} else {
			err("no-such-member", "the module \"" + ot->name.substr(5) + "\" has no function or class '" + m->method + "'", m->line, m->col, m->method, "unknown");
			for (auto *a : m->args)
				expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
			return tInvalid();
		}
		m->res = nullptr; // the call runs as a call on the module object, checked again at run time
		return r;
	}
	if (ot->k == TK::Module) {
		bool found = false;
		TypeP r = sigCall("@" + ot->name, m->method, ot->name + "." + m->method, m->args, nullptr, m, &found, Resolved::ModuleFunction, ot->name, false);
		if (!found) {
			std::vector<std::string> have = moduleNames ? moduleNames(ot->name) : std::vector<std::string>();
			if (!have.empty() && std::find(have.begin(), have.end(), m->method) == have.end()) { // not in the module at all (`Math.sqrt`: the function is `Math.Sqrt`)
				for (auto &n : strictRowNames("@" + ot->name))
					have.push_back(n);
				std::string guess = closestMatch(m->method, have);
				Diagnostic &d = err("no-such-member", "the module '" + ot->name + "' has no function '" + m->method + "'", m->line, m->col, m->method, "no such function");
				if (!guess.empty())
					d.helps.push_back("did you mean '" + ot->name + "." + guess + "'?");
			} else
				err("no-signature", "'" + ot->name + "." + m->method + "' has no strict signature yet", m->line, m->col, m->method, "no signature");
		}
		return r;
	}
	if (ot->k == TK::ClassObj) {
		ClassData *cd = findClass(ot->name);
		if (cd && cd->isEnum && !findMethods(ot->name, m->method))
			return enumCall(m, cd);
		if (cd) {
			std::string where;
			auto *ms = findMethods(ot->name, m->method, &where);
			if (ms) {
				for (auto &mi : *ms)
					if (!accessible(mi->access, where)) {
						err("access-violation", std::string("'") + m->method + "' is " + (mi->access == AccessLevel::PRIVATE ? "private" : "protected") + " in class '" + where + "'", m->line, m->col, m->method, mi->access == AccessLevel::PRIVATE ? "private" : "protected");
						for (auto *a : m->args)
							expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
						return tInvalid();
					}
				bool needsSelf = !ms->empty(); // every overload names `self`: the VM raises TypeError (no instance)
				for (auto &mi : *ms) {
					bool u = false;
					if (mi->decl)
						sw::visitStmts(mi->decl->body, [](Stmt *) {}, [&](Expr *x) { u = u || (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == "self"); });
					needsSelf = needsSelf && u;
				}
				if (needsSelf) {
					err("instance-method-on-class", "instance method '" + m->method + "' of class '" + ot->name + "' called on the class (no instance)", m->line, m->col, m->method, "needs an object")
						.helps.push_back("call it on an object, or write the method without `self`");
					for (auto *a : m->args)
						expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
					return tInvalid();
				}
				std::vector<std::shared_ptr<FuncInfo>> cands = *ms;
				bool genericMethod = !m->typeArgs.empty();
				for (auto &mi : cands) genericMethod = genericMethod || (mi->decl && !mi->decl->typeParams.empty());
				if (genericMethod)
					return genericMethodCall(m, ot->name, cands, expected, "'" + ot->name + "." + m->method + "'", (int)Resolved::StaticMethod);
				return strictUserCall(*this, m, m->args, cands, "'" + ot->name + "." + m->method + "'", Resolved::StaticMethod, nullptr);
			}
			for (auto *a : m->args)
				expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
			err("no-such-member", "class '" + ot->name + "' has no method '" + m->method + "'", m->line, m->col, m->method, "no such method");
		}
		return tInvalid();
	}
	if (ot->k == TK::Class && ot->name == "object" && !findClass("object") && !(m->method.size() > 4 && m->method.compare(0, 2, "__") == 0)) {
		for (auto *a : m->args)
			expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
		err("unnarrowed-object", "'." + m->method + "()' on an `object()`: its class is not known; narrow it first with `if o is C as v:`", m->line, m->col, m->method, "object()")
			.helps.push_back("the VM looks the member up by name at run time; a strict file asks `if o is C as v:` and uses `v`");
		return tInvalid();
	}
	if (ot->k == TK::Class && !strictOpaqueClass(ot->name)) {
		ClassData *cd = findClass(ot->name);
		std::string where;
		auto *ms = findMethods(ot->name, m->method, &where);
		if (ms) {
			for (auto &mi : *ms)
				if (!accessible(mi->access, where)) {
					err("access-violation", std::string("'") + m->method + "' is " + (mi->access == AccessLevel::PRIVATE ? "private" : "protected") + " in class '" + where + "'", m->line, m->col, m->method, mi->access == AccessLevel::PRIVATE ? "private" : "protected")
						.helps.push_back(mi->access == AccessLevel::PRIVATE ? "only methods of '" + where + "' may call it" : "only methods of '" + where + "' and its subclasses may call it");
					for (auto *a : m->args)
						expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
					return tInvalid();
				}
			std::vector<std::shared_ptr<FuncInfo>> cands = *ms;
			{ // D172: a method that writes to self, called on a const receiver (`for const f in xs: { f.mark() }`): ConstError at run time
				std::string cw;
				std::set<std::string> visiting;
				if (m->method != "__construct__" && isConstTarget(m->object, &cw, true) && methodMutatesSelf(ot->name, m->method, visiting))
					err("const-write", "'" + m->method + "' changes its receiver, which is const (ConstError at run time)" + (lastConstHeld ? " (the variable holds a const object)" : ""), m->line, m->col, m->method, "const")
						.helps.push_back(lastConstHeld ? "'" + cw + "' was bound or assigned from a const value: the object stays const (rebinding the name is fine); work on a copy `$x`" : "'" + cw + "' is const, and so is everything reached through it: work on a copy `$x`, or drop `const` where '" + cw + "' is declared");
				else if (m->method != "__construct__" && overrideMutatesSelf(ot->name, m->method)) {
					if (isConstTarget(m->object, &cw, true)) {
						gConstOverrides.insert(m);
						Expr *root = m->object;
						while (root && (root->type == ExprType::INDEX || root->type == ExprType::GET)) root = root->type == ExprType::INDEX ? static_cast<IndexExpr *>(root)->base : static_cast<GetExpr *>(root)->object;
						VarInfo *rv = root && root->type == ExprType::VAR ? lookup(static_cast<VarExpr *>(root)->name) : nullptr;
						if (!lastConstHeld && !(rv && rv->nameOnly)) gConstOverrideSure.insert(m);
					}
				}
			}
			if (m->method != "__construct__") recordSelfWrites(m, ot->name, m->method);
			bool genericMethod = !m->typeArgs.empty();
			for (auto &mi : cands) genericMethod = genericMethod || (mi->decl && !mi->decl->typeParams.empty());
			if (genericMethod)
				return genericMethodCall(m, ot->name, cands, expected, "'" + ot->name + "." + m->method + "'", (int)Resolved::Method);
			TypeP r = strictUserCall(*this, m, m->args, cands, "'" + ot->name + "." + m->method + "'", Resolved::Method, nullptr);
			if (m->res && m->res->decl) {
				std::vector<TypeP> types;
				std::vector<std::string> names;
				for (auto *a : m->args) {
					const bool named = isNamedArg(a) && static_cast<BinExpr *>(a)->left->type == ExprType::STRING;
					types.push_back(a->sty ? a->sty : tInvalid());
					names.push_back(named ? static_cast<StringExpr *>(static_cast<BinExpr *>(a)->left)->val : "");
				}
				checkOverrides(ot->name, m->method, const_cast<Resolved *>(m->res), &m->args, types, names, m->line, m->col);
			}
			return r;
		}
		// a field that holds a function
		if (const FieldInfo *f = findField(ot->name, m->method))
			if (f->type && f->type->k == TK::Func)
				return funcValueCall(m, f->type, m->args, "the field '" + m->method + "'");
		for (auto *a : m->args)
			expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
		std::vector<std::string> names;
		for (auto &c : mro(ot->name))
			if (ClassData *x = findClass(c)) {
				for (auto &kv : x->methods)
					names.push_back(kv.first);
				for (auto &kv : x->fields)
					names.push_back(kv.first);
			}
		std::string guess = closestMatch(m->method, names);
		Diagnostic &d = err("no-such-member", "class '" + ot->name + "' has no method '" + m->method + "'", m->line, m->col, m->method, "no such method");
		const std::string sub = subclassHelp(ot->name, m->method, m->object);
		if (!sub.empty())
			d.helps.push_back(sub);
		else if (!guess.empty())
			d.helps.push_back("did you mean '" + guess + "'?");
		(void)cd;
		return tInvalid();
	}
	if (ot->k == TK::Func) {
		for (auto *a : m->args)
			expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
		err("no-such-member", "a function value has no method '" + m->method + "'", m->line, m->col, m->method, "");
		return tInvalid();
	}
	if (ot->k == TK::Union && !ot->hasNone() && !ot->args.empty()) { // ruling 2026-12-20: a method call without narrowing when every class of the union has exactly this method (same parameters and result)
		std::vector<std::shared_ptr<FuncInfo>> first;
		bool ok = true;
		auto sig = [](const FuncInfo &f) {
			std::string s = f.ret ? f.ret->str() : "";
			for (auto &p : f.params)
				s += "|" + p.name + ":" + (p.type ? p.type->str() : "") + (p.hasDefault ? "=" : "") + (p.variadic ? "*" : "") + (p.kwargs ? "**" : "") + (p.isRef ? "@" : "") + (p.isConst ? "c" : "");
			return s;
		};
		for (TypeP a : ot->args) {
			std::string where;
			auto *ms = a->k == TK::Class && findClass(a->name) && !strictOpaqueClass(a->name) ? findMethods(a->name, m->method, &where) : nullptr;
			ok = ok && ms && ms->size() == 1 && (*ms)[0]->decl && (*ms)[0]->decl->typeParams.empty() && accessible((*ms)[0]->access, where) && (first.empty() || sig(*first[0]) == sig(*(*ms)[0]));
			if (!ok)
				break;
			if (first.empty())
				first = *ms;
		}
		if (ok && !first.empty())
			return strictUserCall(*this, m, m->args, first, "'" + m->method + "'", Resolved::Method, nullptr);
	}
	if (ot->k == TK::Union || ot->k == TK::None) {
		for (auto *a : m->args)
			expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
		if (ot->hasNone())
			err("possibly-none", "'." + m->method + "()' on a value that may be None (" + ot->str() + ")", m->line, m->col, m->method, "may be None")
				.helps.push_back("test `x is not None` first");
		else
		{
			TypeP alt = ot->args.empty() ? ot : ot->args[0];
			for (auto *a : ot->args)
				if (a->k == TK::List || a->k == TK::Set || a->k == TK::Dict || a->k == TK::Class) { alt = a; break; }
			std::string kind = alt->str().substr(0, alt->str().find('[')); // `is` takes the bare kind: `is list`, not `is list[int]`
			std::string how = "`if x is " + kind + ": { ... }` or `if x is " + kind + " as v: { ... }`";
			err("no-such-member", "'." + m->method + "()' on a value of the union type " + ot->str() + ": the alternatives have different methods; narrow it first: " + how, m->line, m->col, m->method, ot->str())
				.helps.push_back("narrow the value first: " + how);
		}
		return tInvalid();
	}
	return builtinMethod(m, ot, expected);
}

// The object can be of a subclass that redefines the method. The VM then runs that one: it must take the same arguments. When its parameters differ from the
// chosen method's, or it has other overloads, the choice is made at run time (refused natively: a C++ virtual function has one signature).
void StrictTc::checkOverrides(const std::string &cls, const std::string &name, Resolved *res, std::vector<Expr *> *args, const std::vector<TypeP> &types, const std::vector<std::string> &names, int line, int col) {
	auto *base = findMethods(cls, name);
	if (!base || !res || !res->decl)
		return;
	FuncInfo *chosen = nullptr;
	for (auto &m : *base)
		if (m->decl == res->decl)
			chosen = m.get();
	if (!chosen)
		return;
	bool named = false;
	for (auto &n : names)
		named = named || !n.empty();
	for (auto &kv : classes) {
		if (kv.first == cls || !kv.second || (kv.second->parents.size() < 2 && !kv.second->methods.count(name)) || !descends(kv.first, cls))
			continue;
		auto *ms = findMethods(kv.first, name);
		if (!ms || ms == base)
			continue;
		bool takes = false;
		for (auto &m : *ms) {
			std::string problem;
			std::vector<TypeP> t = types;
			takes = takes || (args ? bindArgs(*m, *args, t, problem, nullptr) : !m->params.empty() && strictAssignable(types[0], m->params[0].type));
		}
		if (!takes) {
			std::string argl;
			for (size_t i = 0; i < types.size(); i++)
				argl += (i ? ", " : "") + types[i]->str();
			err("type-mismatch", "the object can be a " + kv.first + ", whose '" + name + "' does not take (" + argl + ")", line, col, name, "")
				.helps.push_back("the method of '" + kv.first + "' is " + describeFn(*(*ms)[0]) + "; the VM runs it for such an object: give it the parameters of the method it overrides, or another name");
			return;
		}
		bool same = ms->size() == base->size();
		for (size_t k = 0; k < ms->size() && same; k++) {
			auto &a = (*ms)[k]->params, &b = (*base)[k]->params;
			same = a.size() == b.size();
			for (size_t i = 0; i < a.size() && same; i++)
				same = a[i].type == b[i].type && a[i].variadic == b[i].variadic && a[i].kwargs == b[i].kwargs && a[i].isRef == b[i].isRef && (!named || a[i].name == b[i].name);
		}
		if (!same)
			res->atRunTime = true;
	}
}

TypeP StrictTc::builtinMethod(MethodCallExpr *m, TypeP recv, TypeP) {
	if (isStackArray(recv)) return stackMethod(m, recv);
	if (isBitset(recv)) return bitsetMethod(m, recv);
	if (isOrdered(recv)) return orderedMethod(m, recv);
	if (isSpan(recv)) return spanMethod(m, recv);
	std::string key = strictScopeKey(recv);
	if (key == "channel" && (m->method == "send" || m->method == "recv")) { // `timeout: seconds` (docs/concurrency.md)
		std::vector<Expr *> plain;
		bool timeoutOk = true;
		for (auto *a : m->args) {
			if (isNamedArg(a) && static_cast<BinExpr *>(a)->left->type == ExprType::STRING && static_cast<StringExpr *>(static_cast<BinExpr *>(a)->left)->val == "timeout") {
				TypeP tt = expr(static_cast<BinExpr *>(a)->right, tFloat());
				if (tt->k != TK::Invalid && !tt->isNum()) {
					mismatch("use as the timeout", tt, tFloat(), static_cast<BinExpr *>(a)->right);
					timeoutOk = false;
				}
			} else
				plain.push_back(a);
		}
		if (plain.size() != m->args.size() && timeoutOk) {
			bool found = false;
			TypeP r = sigCall(key, m->method, recv->str() + "." + m->method + "()", plain, recv, m, &found, Resolved::BuiltinMethod, key, false);
			if (m->method == "send" && !plain.empty())
				concTransfer(plain[0], "sent through a channel");
			return r;
		}
	}
	for (auto *a : m->args)
		if (isNamedArg(a) && !isPctArg(a)) {
			expr(static_cast<BinExpr *>(a)->right);
			err("bad-call", "the built-in method '" + m->method + "' got a pair `" + argNameOf(a) + " = ...`, not a named argument", a->line, a->col, "", "named argument")
				.helps.push_back("a named argument is written `%" + argNameOf(a) + " = value`");
			return tInvalid();
		}
	// a reference value (`@x`) put in a typed collection: the VM raises TypeError ("Cannot put @int() into list()[int()]", S15 F2)
	if (key == "list" || key == "set" || key == "dict")
		for (auto *a : m->args)
			if (a->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(a)->mode == CopyMode::REF) {
				expr(static_cast<OwnershipExpr *>(a)->expr);
				err("type-mismatch", "a reference (@x) cannot be put in a " + recv->str() + ": a typed collection holds values (the VM raises TypeError)", a->line, a->col, "", "reference value");
				return tInvalid();
			}
	if (key == "str") {
		std::string original = strTwinOriginal(m->method);
		if (!original.empty()) { // D172: `s.uppered()` is `($s).upper()`: the copy is changed, s is not (the VM and the native backends then see the form they already know)
			auto *copy = new OwnershipExpr(CopyMode::DEEP, m->object);
			copy->line = m->object->line;
			copy->col = m->object->col;
			copy->sty = recv;
			m->object = copy;
			m->method = original;
		} else if (strMutatingMethod(m->method)) {
			std::string cw0;
			bool copyFlag = false; // `s.upper(false)`: the flag asks for a copy
			for (auto *a0 : m->args) {
				Expr *a = isPctArg(a0) && argNameOf(a0) == "mutate" ? static_cast<BinExpr *>(a0)->right : a0; // `%mutate = false` asks for a copy as well
				if (a->type == ExprType::BOOL && !static_cast<BoolExpr *>(a)->value && (a != a0 || m->method != "sort" || a0 != m->args[0])) // (the first argument of sort is `reverse`)
					copyFlag = true;
			}
			if (!copyFlag && isConstTarget(m->object, &cw0, true)) {
				std::string twin = strTwinOf(m->method);
				Diagnostic &d = err("const-write", "'" + m->method + "' changes its receiver, which is const (ConstError at run time)", m->line, m->col, m->method, "const");
				if (!twin.empty())
					d.helps.push_back("'" + cw0 + "' is const: use `" + twin + "()`, which returns a new string and leaves '" + cw0 + "' alone");
			}
		}
	}
	if (key.empty()) { // a bool, an enum ...: no methods (the rows without a scope are the built-in functions)
		for (auto *x : m->args)
			expr(isNamedArg(x) ? static_cast<BinExpr *>(x)->right : x);
		err("no-such-member", "a " + recv->str() + " has no method '" + m->method + "'", m->line, m->col, m->method, recv->str());
		return tInvalid();
	}
	std::string cw;
	bool constRecv = isConstTarget(m->object, &cw, true);
	bool found = false;
	TypeP r = sigCall(key, m->method, recv->str() + "." + m->method + "()", m->args, recv, m, &found, Resolved::BuiltinMethod, key, constRecv);
	if (found) {
		if (key == "selecth")
			return concSelect(m, r);
		if (key == "channel" && (m->method == "send" || m->method == "try_send") && !m->args.empty())
			concTransfer(m->args[0], "sent through a channel");
		return r;
	}
	// does the VM have such a method at all?
	static const char *vmKind[][2] = {{"str", "string"}, {"list", "list"}, {"tuple", "tuple"}, {"set", "set"}, {"dict", "dict"}, {"num", "int"}, {"range", "range"}, {"vector", "vector"}};
	bool vmHas = false;
	for (auto &k : vmKind)
		if (key == k[0]) {
			const std::string kind = k[1];
			auto &names = builtinMethodNames(kind);
			vmHas = std::find(names.begin(), names.end(), m->method) != names.end();
		}
	if (vmHas) {
		Diagnostic &d = err("no-signature", "the method '" + m->method + "' of " + recv->str() + " has no strict signature yet", m->line, m->col, m->method, "no signature");
		if (key == "tuple")
			d.helps.push_back("the length of a tuple is part of its type; convert with `.to_list()` first");
		return tInvalid();
	}
	std::string guess = closestMatch(m->method, strictRowNames(key));
	Diagnostic &d = err("no-such-member", "a " + recv->str() + " has no method '" + m->method + "'", m->line, m->col, m->method, "no such method");
	if (!guess.empty())
		d.helps.push_back("did you mean '" + guess + "'?");
	if (recv->k == TK::Json)
		d.helps.push_back("narrow it first: `if v is dict as d:`, `is list as l`, `is int as n`, ... (docs/json-type.md)");
	return tInvalid();
}
