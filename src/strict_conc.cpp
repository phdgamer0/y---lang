// Strict typing of the concurrency built-ins (docs/concurrency.md): Task[R], Channel[T], Mutex[T], Atomic[T], `spawn`, `select`,
// and the compile-time TransferErrors that can be proved from static types (S-codes transfer-reference / transfer-file / transfer-closure).
#include "strict_internal.hpp"
#include <algorithm>
#include <string>
#include <vector>

namespace {
bool isNamedArg(Expr *a) { return a && a->type == ExprType::BINARY && static_cast<BinExpr *>(a)->op == TokenType::COLON; }
bool isSync(TypeP t) { return t->k == TK::Class && (t->name == "channel" || t->name == "mutex" || t->name == "atomic" || t->name == "task"); }
bool holdsFile(TypeP t) {
	if (t->k == TK::Class)
		return t->name == "file";
	if (t->k == TK::List || t->k == TK::Set || t->k == TK::Vector || t->k == TK::Dict || t->k == TK::Tuple || t->k == TK::Union)
		return std::any_of(t->args.begin(), t->args.end(), [](TypeP a) { return holdsFile(a); });
	return false;
}
const char *kRefHelp = "give the task a copy (`x` or `$x`), share a `let const` value with `@const x`, or share a Mutex, Atomic, Channel or Task";
} // namespace

void StrictTc::concTransfer(Expr *a, const char *where, bool refMode) {
	Expr *e = a;
	bool ref = refMode;
	if (a->type == ExprType::OWNERSHIP && static_cast<OwnershipExpr *>(a)->mode == CopyMode::REF) {
		ref = true;
		e = static_cast<OwnershipExpr *>(a)->expr;
	}
	if (e->type == ExprType::LAMBDA) {
		auto *l = static_cast<LambdaExpr *>(e);
		for (auto &c : l->captures) {
			if (c.wildcard || c.mode != CopyMode::REF || c.isConst)
				continue;
			VarInfo *vi = lookup(c.name);
			TypeP t = vi ? varType(c.name, vi) : nullptr;
			if (t && t->k != TK::Invalid && !isSync(t))
				err("transfer-closure", "this lambda captures '" + c.name + "' by reference (@" + c.name + ") and is " + where + ": a closure that leaves its task cannot hold a reference", l->line, l->col, "", "@" + c.name)
					.helps.push_back("capture '" + c.name + "' by value (`" + c.name + "`), or `@const " + c.name + "` of a `let const` value");
		}
		return;
	}
	TypeP t = e->sty;
	if (!t || t->k == TK::Invalid)
		return;
	if (holdsFile(t)) {
		err("transfer-file", std::string("a ") + t->str() + " cannot be " + where + ": a FileStream belongs to the task that opened it", e->line, e->col, "", t->str())
			.helps.push_back("open the file inside the task and send the path or the data");
		return;
	}
	if (ref && !isSync(t)) {
		VarInfo *vi = e->type == ExprType::VAR ? lookup(static_cast<VarExpr *>(e)->name) : nullptr;
		if (vi && vi->isConst)
			return;
		err("transfer-reference", "a reference (@x) to a " + t->str() + " cannot be " + where + ": only a Mutex, Atomic, Channel, Task or a `let const` value can be shared", e->line, e->col, "", "@" + t->str())
			.helps.push_back(kRefHelp);
	}
}

void StrictTc::concCaptures(LambdaExpr *l) {
	for (auto &c : l->captures) {
		if (c.wildcard)
			continue;
		VarInfo *vi = lookup(c.name);
		TypeP t = vi ? varType(c.name, vi) : nullptr;
		if (!t || t->k == TK::Invalid)
			continue;
		int line = c.line ? c.line : l->line, col = c.col ? c.col : l->col;
		if (holdsFile(t)) {
			err("transfer-file", "'" + c.name + "' is a " + t->str() + ": a FileStream cannot be captured by a task, it belongs to the task that opened it", line, col, c.name, t->str())
				.helps.push_back("open the file inside the task body");
			continue;
		}
		if (c.mode != CopyMode::REF || isSync(t))
			continue;
		if (c.isConst && vi->isConst)
			continue;
		err("transfer-reference", std::string("cannot capture '") + c.name + "' by reference into a task: it is a " + t->str() + (c.isConst ? " that is not `let const`" : "") + "; only a Mutex, Atomic, Channel, Task or a `let const` value can be shared", line, col, c.name, "@" + c.name)
			.helps.push_back(kRefHelp);
	}
}

bool StrictTc::concCall(CallExpr *c, TypeP expected, TypeP *out) {
	const std::string &name = c->name;
	if (c->callee || name.empty())
		return false;
	if (name == "__spawn" && !c->args.empty()) {
		Expr *callee = c->args[0];
		std::vector<Expr *> rest(c->args.begin() + 1, c->args.end());
		std::vector<CopyMode> modes(c->modes.begin() + (c->modes.empty() ? 0 : 1), c->modes.end());
		TypeP r = tInvalid();
		if (callee->type == ExprType::VAR) {
			auto *sc = new CallExpr(static_cast<VarExpr *>(callee)->name, rest, modes); // checked like the plain call (generics, overloads, defaults); lives as long as the AST
			sc->line = c->line;
			sc->col = c->col;
			r = call(sc, nullptr);
			c->spawnInner = sc;
		} else {
			TypeP ft = expr(callee);
			if (ft->k == TK::Func)
				r = funcValueCall(c, ft, rest, "the spawned function");
			else
				for (auto *a : rest)
					expr(isNamedArg(a) ? static_cast<BinExpr *>(a)->right : a);
		}
		for (size_t i = 0; i < rest.size(); i++)
			concTransfer(rest[i], "given to a task", i < modes.size() && modes[i] == CopyMode::REF);
		*out = tClassArgs("task", {r});
		return true;
	}
	if (name == "__spawn_block" && c->args.size() == 1 && c->args[0]->type == ExprType::LAMBDA) {
		auto *l = static_cast<LambdaExpr *>(c->args[0]);
		concCaptures(l);
		TypeP ft = expr(l);
		*out = tClassArgs("task", {ft->k == TK::Func ? ft->ret : tInvalid()});
		return true;
	}
	if ((name == "Channel" || name == "Mutex" || name == "Atomic") && !lookup(name) && !findClass(name)) {
		std::vector<Expr *> args = c->args;
		if (!args.empty() && args[0]->type == ExprType::STRING && static_cast<StringExpr *>(args[0])->val.compare(0, 3, "\x01T:") == 0)
			args.erase(args.begin()); // the element type the parser put in front for the VM
		std::string lc = name;
		lc[0] = (char)(lc[0] + 32);
		TypeP T = nullptr;
		if (!c->typeArgs.empty())
			T = resolveSpec(c->typeArgs[0].get(), ValueType::NOTYPE, false, c->line, c->col, "the element type of " + name);
		else if (expected && expected->k == TK::Class && expected->name == lc && !expected->args.empty())
			T = expected->args[0];
		if (args.size() > 1 || (name != "Channel" && args.size() != 1)) {
			err("bad-call", name + " takes " + (name == "Channel" ? "at most one argument (the capacity)" : "one argument (the first value)"), c->line, c->col, name, "");
			for (auto *a : args)
				expr(a);
			*out = tInvalid();
			return true;
		}
		if (name == "Channel") {
			if (!args.empty()) {
				TypeP at = expr(args[0], tInt());
				if (at->k != TK::Invalid && at->k != TK::Int)
					mismatch("use as the capacity of a Channel", at, tInt(), args[0]);
			}
		} else {
			TypeP at = expr(args[0], T);
			if (!T)
				T = at;
			else if (at->k != TK::Invalid && T->k != TK::Invalid)
				checkAgainst(args[0], T, "use as the first value of " + name + "[" + T->str() + "]");
			if (name == "Atomic" && T->k != TK::Invalid && T->k != TK::Int && T->k != TK::Bool && !(T->k == TK::Fixed && T->name.find("float") == std::string::npos)) {
				err("type-mismatch", "an Atomic holds bool, int or a fixed-width integer (int8 ... uint64), not " + T->str(), c->line, c->col, name, "");
				T = tInvalid();
			}
		}
		if (!T) {
			err("cannot-infer-type", name + "() has no element type", c->line, c->col, name, "no element type")
				.helps.push_back("write it: `" + name + "[int](...)`, or where it is stored: `let c: " + name + "[int] = " + name + "(...)`");
			*out = tInvalid();
			return true;
		}
		*out = tClassArgs(lc, {T});
		return true;
	}
	return false;
}

TypeP StrictTc::concSelect(MethodCallExpr *m, TypeP r) {
	if (m->object->type != ExprType::VAR)
		return r;
	const std::string &sel = static_cast<VarExpr *>(m->object)->name;
	auto chanOf = [&](Expr *a) -> TypeP {
		TypeP t = a->sty;
		if (!t || t->k == TK::Invalid)
			return tInvalid();
		if (t->k != TK::Class || t->name != "channel") {
			err("type-mismatch", "a select case needs a Channel, found " + t->str(), a->line, a->col, "", t->str());
			return tInvalid();
		}
		return t->args.empty() ? tAny("") : t->args[0];
	};
	if (m->method == "recv" && m->args.size() == 1)
		selElems[sel].push_back(chanOf(m->args[0]));
	else if (m->method == "send" && m->args.size() == 2) {
		TypeP el = chanOf(m->args[0]);
		selElems[sel].push_back(tInvalid());
		if (el->k != TK::Invalid && el->k != TK::Any) {
			checkAgainst(m->args[1], el, "send through the channel of this case");
			concTransfer(m->args[1], "sent through a channel");
		}
	} else if (m->method == "value" && m->args.size() == 1 && m->args[0]->type == ExprType::NUMBER) {
		size_t i = (size_t)static_cast<NumberExpr *>(m->args[0])->val;
		auto it = selElems.find(sel);
		if (it != selElems.end() && i < it->second.size())
			return it->second[i];
	}
	return r;
}
