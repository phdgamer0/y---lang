// Emitter: functions that do not count their calls.
// The VM raises RecursionError at a fixed number of nested calls, so native code counts them (ys::Frame). A function whose calls cannot come back to itself has a greatest depth D that is
// known here. Its entry asks once whether D levels and the stack for them are free (ys::room) and then runs `f__in`, where neither f nor anything below it counts or asks again; only close
// to the limit it runs `f__deep`, the version that counts, so that the error still comes at exactly the VM's depth. `__in` bodies call `__in` versions and `__deep` bodies `__deep` versions:
// a function with one call in the program keeps one call (g++ always inlines it then). A function that can come back to itself counts, but asks once for everything else it calls.
// Part of the native backend emitter (see strict_emit_internal.hpp).
#include "strict_emit_internal.hpp"

namespace ysemit {

static const int MAX_LEVELS = 64;

// the hooks that run only where the program writes their operator; the runtime calls the others on its own as well (text, comparison, destruction)
bool isOperatorHook(const std::string &n) {
	static const std::set<std::string> names = {"plus", "minus", "times", "divide", "int_divide", "modulo", "power", "bit_and", "bit_or", "bit_xor", "bit_shl", "bit_shr", "negative", "invert"};
	return isHookName(n) && (n.compare(0, 4, "__r_") == 0 || names.count(n.substr(2, n.size() - 4)));
}

// the greatest number of nested calls f can make, itself included, and the stack they may need; levels 0: not known, or without an end
const Emitter::Depth &Emitter::depthOf(const FuncStmt *f) {
	auto known = depths.find(f);
	if (known != depths.end()) return known->second; // (in work: 0, so a cycle has no end)
	Depth &d = depths[f];
	auto it = fns.find(f);
	if (it == fns.end()) return d;
	const FnInfo &fi = it->second;
	if (f->isCached || !f->ffiKey.empty() || (fi.cls && fi.cls->fam)) return d;
	if (isHookName(f->name) && !isOperatorHook(f->name) && !fi.leaf) return d; // no call in the tree shows where the runtime runs it: every cycle through it must count
	std::vector<const FuncStmt *> calls;
	bool all = true;
	size_t exprs = 0, arrays = 0;
	hasCalls(fi.f, &calls, &all);
	bool open = false; // code that runs later, maybe on another stack
	visitStmts(f->body, [&](Stmt *s) {
		if (s->type == StmtType::FUNC || s->type == StmtType::CLASS) open = true;
		if (s->type == StmtType::LET && static_cast<LetStmt *>(s)->sty && isStackArray(static_cast<LetStmt *>(s)->sty)) arrays += nativeBytes(static_cast<LetStmt *>(s)->sty);
	}, [&](Expr *x) {
		exprs++;
		if (Expr *l = x->type == ExprType::BINARY ? static_cast<BinExpr *>(x)->left : nullptr; l && l->type == ExprType::LIST) arrays += 512; // `[0] * 64` may live in the frame (stackListLocals)
		if (x->sty && x->sty->k == TK::Class && gValCls.count(x->sty->name) && x->res && x->res->kind == Resolved::Constructor) // an object held in place
			for (LetStmt *l : allFields(classes[x->sty->name])) if (l->sty && isStackArray(l->sty)) arrays += nativeBytes(l->sty);
		if (x->type == ExprType::LAMBDA) open = true;
		if (x->type == ExprType::CALL) { const std::string &n = static_cast<CallExpr *>(x)->name; if (n.compare(0, 7, "__spawn") == 0 || n == "__thread_block") open = true; } // (a task has a stack of its own)
	});
	d.own = 1024 + 24 * exprs + arrays;
	if (open) return d;
	d.calls = calls;
	if (!all) return d;
	Depth r;
	r.own = d.own;
	for (const FuncStmt *g : calls) {
		auto gi = fns.find(g);
		if (gi == fns.end()) return depths[f];
		const std::vector<const FuncStmt *> one{g};
		for (const FuncStmt *h : gi->second.isVirtual ? byMark[gi->second.cpp] : one) { // a method of a class with descendants: any of the overrides
			const Depth c = depthOf(h);
			if (!c.levels) return depths[f];
			r.atLeast(c);
		}
	}
	r.levels++;
	r.bytes += r.own;
	r.small = fi.leaf && exprs <= 24;
	if (r.levels <= MAX_LEVELS) depths[f] = r;
	return depths[f];
}

void Emitter::findDepths() {
	if (getenv("YS_NO_LEVELS")) return;
	for (auto &kv : fns) if (kv.second.cls && !kv.second.isCtor) byMark[kv.second.cpp].push_back(kv.first);
	for (auto &kv : fns) depthOf(kv.first);
	for (auto &kv : fns) {
		const FnInfo &fi = kv.second;
		if (!hasTwin(fi) || fi.isCtor) continue;
		const std::vector<const FuncStmt *> one{kv.first};
		Depth most;
		most.small = true;
		bool every = true; // a method's mark is shared by its overrides, and by the methods of other classes that have its name and its parameter types
		for (const FuncStmt *g : fi.cls ? byMark[fi.cpp] : one) { every = every && hasTwin(fns[g]); most.atLeast(depths[g]); most.small = most.small && depths[g].small; }
		if (every) inNames[fi.cpp] = most;
	}
	for (CInfo *ci : classOrder) for (auto &fa : ci->factories) if (fa.first && hasTwin(fns[fa.first])) inNames[fa.second] = inNames[CN(ci->name) + "::" + fns[fa.first].cpp] = depths[fa.first];
	mainCalled = false;
	auto seesMain = [&](Expr *x) { if ((x->type == ExprType::CALL && static_cast<CallExpr *>(x)->name == "main") || (x->type == ExprType::VAR && static_cast<VarExpr *>(x)->name == "main")) mainCalled = true; };
	for (auto &kv : fns) visitStmts(kv.first->body, [](Stmt *) {}, seesMain);
	if (prog0) visitStmts(*prog0, [](Stmt *) {}, seesMain);
	for (auto &kv : depths) for (const FuncStmt *g : kv.second.calls) { auto gi = fns.find(g); if (gi != fns.end() && hasTwin(gi->second)) kv.second.sites++; }
}

// does f have the versions `f__in` and `f__deep`?
bool Emitter::hasTwin(const FnInfo &fi) {
	auto d = depths.find(fi.f);
	return d != depths.end() && d->second.levels && twinForm(fi);
}

// a twin of f that counts is written, and called in `__deep` bodies
bool Emitter::hasDeep(const FnInfo &fi) {
	auto in = inNames.find(fi.cpp); // (the methods of a mark have the same versions)
	return hasTwin(fi) && !(in != inNames.end() ? in->second.small : depths[fi.f].small);
}

// `main` of a program that never calls it runs once, at the first level, where its levels are always free: one version, without a question
bool Emitter::onceMain(const FnInfo &fi) {
	return hasTwin(fi) && !fi.cls && fi.f->name == "main" && !mainCalled && depths[fi.f].bytes < 256 * 1024;
}

// does f count, but ask for room for all its other calls at its entry?
bool Emitter::asksOnce(const FnInfo &fi) {
	auto d = depths.find(fi.f);
	return d != depths.end() && !d->second.levels && d->second.sites > 1 /* (one call asks by itself) */ && twinForm(fi) && !fi.f->isCached && fi.f->ffiKey.empty() && !(fi.cls && fi.cls->fam);
}

bool Emitter::twinForm(const FnInfo &fi) {
	return fi.retElem < 0 && !fi.cellTwin && !fi.refTwin && !fi.retRef && !fi.wide && !pendOn;
}

// the calls in `text` of functions that have twins call the version `suffix`; most: what the deepest of them needs
std::string Emitter::callTwin(const std::string &text, const char *suffix, Depth *most) {
	std::string out;
	size_t from = 0;
	auto word = [&](char c) { return std::isalnum((unsigned char)c) || c == '_' || c == '$'; };
	for (size_t i = 0; i < text.size(); i++) {
		if (text[i] == '"' || (text[i] == '\'' && (i == 0 || !std::isalnum((unsigned char)text[i - 1])))) { const char q = text[i]; for (i++; i < text.size() && text[i] != q; i++) if (text[i] == '\\') i++; continue; }
		if (text[i] != '(' || i == 0 || !word(text[i - 1])) continue;
		size_t a = i;
		while (a > 0 && word(text[a - 1])) a--;
		if (text.compare(a, 5, "ctor_") == 0 && a > 2 && text[a - 1] == ':') for (a -= 2; a > 0 && word(text[a - 1]);) a--;
		auto it = inNames.find(text.substr(a, i - a));
		if (it == inNames.end() || (it->second.small && !std::strcmp(suffix, "__deep"))) continue;
		if (most) most->atLeast(it->second);
		out.append(text, from, i - from).append(suffix);
		from = i;
	}
	return out.append(text, from, std::string::npos);
}

// the definitions of a function that has twins: sig and inner are those of the version that counts
std::string Emitter::depthTwins(const FnInfo &fi, const std::string &sig, const std::string &inner, const std::string &params) {
	static const std::string hot = "__attribute__((hot)) ";
	auto named = [&](const std::string &suffix, const std::string &attr) {
		std::string s = sig;
		s.insert(s.find(fi.cpp + "(") + fi.cpp.size(), suffix);
		s.replace(s.find(hot), hot.size(), attr);
		if (!fi.cls) protos += s + ";\n";
		return s;
	};
	std::string args, one;
	int depth = 0;
	for (size_t i = 0; i <= params.size(); i++) { // the parameters, handed on
		if (i < params.size() && (params[i] != ',' || depth)) {
			if (params[i] == '<' || params[i] == '(') depth++;
			if (params[i] == '>' || params[i] == ')') depth--;
			one += params[i];
			continue;
		}
		if (one.empty()) break;
		const size_t n = one.find_last_of(" &*");
		const std::string name = one.substr(n + 1);
		const bool whole = one.find('&') != std::string::npos || one.find("int64_t") == 0 || one.find("long long") != std::string::npos || one.find("double ") != std::string::npos || one.find("bool ") != std::string::npos;
		args += (args.empty() ? "" : ", ") + (whole ? name : "std::move(" + name + ")");
		one.clear();
	}
	const Depth &d = depths[fi.f];
	const std::string go = "return " + (fi.cls ? CN(fi.cls->name) + "::" : std::string()) + fi.cpp; // (of this class: a call from super() must not go to an override)
	if (!d.levels) {
		Depth most;
		const std::string body = callTwin(inner, "__in", &most);
		return named("__deep", "__attribute__((cold)) ") + " {\n" + inner + "}\n" + sig + " {\n    if (!ys::room(" + std::to_string(most.levels + 1) + ", " + std::to_string(d.own + most.bytes) + ")) " + go + "__deep(" + args + ");\n" + body + "}\n";
	}
	const std::string count = countCall(fi.leaf, fi.f->line, "    ");
	std::string bare = inner;
	for (size_t at = 0; (at = bare.find(count, at)) != std::string::npos;) bare.erase(at, count.size());
	if (onceMain(fi)) return sig + " {\n" + callTwin(bare, "__in") + "}\n";
	std::string r = named("__in", hot) + " {\n" + callTwin(bare, "__in") + "}\n";
	if (hasDeep(fi)) r += named("__deep", "__attribute__((cold)) ") + " {\n" + callTwin(inner, "__deep") + "}\n";
	std::string entry = sig;
	entry.replace(entry.find(hot), hot.size(), "__attribute__((always_inline)) inline ");
	return r + entry + " {\n" + (fi.leaf ? count : "    if (!ys::room(" + std::to_string(d.levels) + ", " + std::to_string(d.bytes) + ")) " + go + "__deep(" + args + ");\n") + "    " + go + "__in(" + args + ");\n}\n";
}

} // namespace ysemit
