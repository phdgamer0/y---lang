// Strict native backend, N8 (report D204): built-in methods of str / list / dict / set as plain C++ (include/ylang/strict_rt_methods.hpp),
// no ys::mcall. A method is taken here only for argument shapes the runtime mirrors; every other shape goes on to the VM bridge as before.
#include "strict_emit_internal.hpp"

namespace ysemit {

bool gUsesMeth = false; // the program calls ys::sm:: functions: it includes ylang/strict_rt_methods.hpp

namespace {
bool litExpr(Expr *x) { return x->type == ExprType::STRING || x->type == ExprType::NUMBER || x->type == ExprType::BOOL; }

// a call template: $R the receiver, $0.. the arguments. In order (a plain call) when evaluating them cannot be told apart, otherwise a statement
// expression that evaluates the receiver and then each argument, left to right, as the VM does.
struct Call {
	std::string tmpl, recv;
	std::vector<std::string> args;
	std::vector<bool> isInt;
	std::vector<std::string> owners; // what keeps the arguments alive (ownedArg)
	bool seq = false;
	std::string tmpRecv; // an in-place method on a temporary: the receiver is a local copy of this expression (a reference to a temporary would dangle)
	bool pin = false; // an argument may give the receiver's variable another string: the method works on the one it had (ys::Pin)
	std::string cell; // pin of a boxed variable: a store gives the variable a new cell, so the cell is held
	std::string build(bool recvRef = false) const {
		std::string pre, body;
		std::vector<std::string> names;
		bool seq = this->seq;
		for (auto &o : owners) if (!o.empty()) seq = true;
		if (seq) {
			pre = "\001 " + (!tmpRecv.empty() ? "std::string r_ = std::string(" + tmpRecv + "); " : !cell.empty() ? "auto c_ = " + cell + "; auto &r_ = *c_; " : pin ? "ys::Pin r_(" + recv + "); " : std::string(recvRef ? "std::string &r_ = " : "auto &&r_ = ") + recv + "; ");
			for (size_t i = 0; i < args.size(); i++) pre += (i < owners.size() ? owners[i] : std::string()) + (isInt[i] ? "ys::i64 a" : "auto &&a") + std::to_string(i) + "_ = " + args[i] + "; ";
		}
		for (size_t i = 0; i < tmpl.size(); i++) {
			if (tmpl[i] != '$') { body += tmpl[i]; continue; }
			if (tmpl[i + 1] == 'R') { body += seq ? pin && cell.empty() ? "r_.r()" : "r_" : recv; i++; continue; }
			size_t k = tmpl[i + 1] - '0';
			body += seq ? "a" + std::to_string(k) + "_" : args[k];
			i++;
		}
		return seq ? pre + body + "; })" : body;
	}
};
// argument x of the call, its owner held (Emitter::TempObj): build() binds the argument to a name
Em ownedArg(Emitter &e, Call &c, Expr *x) {
	Emitter::TempObj owner(e, x);
	c.owners.resize(c.args.size() + 1);
	c.owners.back() = owner.pre;
	return e.ex(x);
}
} // namespace

bool Emitter::strMethodNative(MethodCallExpr *m, const Em &recv, bool lvalue, bool disc, Em &out) {
	if (getenv("YMM_NO_METHODS")) return false; // A/B switch for the benchmarks: the old bridge code
	const std::string &mn = m->method;
	const size_t n = m->args.size();
	auto isS = [&](size_t i) { return m->args[i]->sty && m->args[i]->sty->k == TK::Str; };
	auto isI = [&](size_t i) { return m->args[i]->sty && m->args[i]->sty->k == TK::Int; };
	auto isBool = [&](size_t i) { return m->args[i]->type == ExprType::BOOL; };
	auto boolVal = [&](size_t i) { return static_cast<BoolExpr *>(m->args[i])->value; };
	const std::string wh = loc(m);
	Call c;
	c.seq = false;
	{
		int nonCalm = 0, nonLit = 0;
		if (!(simpleObj(m->object) || litExpr(m->object))) nonCalm++;
		if (!litExpr(m->object)) nonLit++;
		for (auto *a : m->args) { if (!(simpleObj(a) || litExpr(a))) nonCalm++; if (!litExpr(a)) nonLit++; }
		(void)nonLit;
		c.seq = nonCalm > 0 && (nonCalm > 1 || n > 0) && !(nonCalm == 1 && n == 0);
		// receiver only non-calm and no arguments: nothing to order. Otherwise any non-calm operand with another operand: sequence them
		if (nonCalm == 1 && n > 0) c.seq = true;
		if (n > 0 && !c.seq) c.seq = actsInTurn(m);
	}
	if (mn == "append" && n == 1 && isS(0) && disc && lvalue && simpleObj(m->object) && laterWrites(m->object, m->args[0]) != 1 && !(strChange(m->object, m->args) & 1)) { // `out.append(x)`: written like `out += x`, piece by piece
		VarInfo *vi = m->object->type == ExprType::VAR ? find(static_cast<VarExpr *>(m->object)->name) : nullptr;
		if (!(vi && vi->global && effectful(m->args[0]))) {
			Em e = ex(m->args[0]);
			if (e.k != K::S) return false;
			out = Em{"(" + strAppend(recv.c, e.c) + ", 0)", K::N};
			return true;
		}
	}
	bool ok = true;
	auto S = [&](size_t i) { Em e = ownedArg(*this, c, m->args[i]); if (e.k != K::S) ok = false; c.args.push_back(e.c); c.isInt.push_back(false); return (int)i; };
	auto I = [&](size_t i) { Em e = ex(m->args[i]); if (e.k != K::I || e.big) ok = false; c.args.push_back("(ys::i64)(" + e.c + ")"); c.isInt.push_back(true); return (int)i; };
	const std::string rlv = lvalue ? recv.c : "ys::sm::lv(std::string(" + recv.c + "))";
	bool inplace = false; // the result is the receiver (a std::string &)
	K rk = K::S;
	bool rbig = false;
	TypeP rty = nullptr;
	auto flagTest = [&](const char *fn) { c.tmpl = std::string("ys::sm::") + fn + "($R)"; c.recv = recv.c; rk = K::B; };

	static const std::map<std::string, const char *> tests = {{"isalpha", "s_isalpha_i"}, {"is_alpha", "s_isalpha_i"}, {"isalnum", "s_isalnum_i"}, {"is_alnum", "s_isalnum_i"}, {"isdigit", "s_isdigit_i"}, {"is_digit", "s_isdigit_i"},
		{"isspace", "s_isspace_i"}, {"is_space", "s_isspace_i"}, {"isupper", "s_isupper"}, {"is_upper", "s_isupper"}, {"islower", "s_islower"}, {"is_lower", "s_islower"}, {"isdecimal", "s_isdecimal"},
		{"isnumeric", "s_isnumeric"}, {"is_numeric", "s_isnumeric"}};
	auto listStr = [&] { return m->sty && m->sty->k == TK::List && m->sty->args.size() == 1 && m->sty->args[0]->k == TK::Str && kindOf(m->sty) == K::G; };
	auto it = tests.find(mn);
	if (it != tests.end() && n == 0) flagTest(it->second);
	else if ((mn == "to_int" || mn == "to_float") && n == 0) {
		c.recv = recv.c;
		c.tmpl = std::string("ys::sm::s_") + mn + "($R, " + wh + ")";
		rk = mn == "to_int" ? K::I : K::F;
		rbig = mn == "to_int";
	}
	else if ((mn == "startswith" || mn == "starts_with" || mn == "endswith" || mn == "ends_with" || mn == "contains") && n == 1 && isS(0)) {
		S(0);
		c.tmpl = std::string("ys::sm::s_") + (mn[0] == 's' ? "startswith" : mn[0] == 'e' ? "endswith" : "contains") + "($R, $0)";
		c.recv = recv.c;
		rk = K::B;
	} else if ((mn == "find" && (n == 1 || (n == 2 && isI(1)))) && isS(0)) {
		S(0);
		if (n == 2) I(1);
		c.tmpl = n == 2 ? "ys::sm::s_find($R, $0, $1)" : "ys::sm::s_find($R, $0, 0)";
		c.recv = recv.c;
		rk = K::I;
	} else if ((mn == "rfind" || mn == "index") && n == 1 && isS(0)) {
		S(0);
		c.tmpl = mn == "rfind" ? "ys::sm::s_rfind($R, $0)" : "ys::sm::s_index($R, $0, " + wh + ")";
		c.recv = recv.c;
		rk = K::I;
	} else if (mn == "count" && n >= 1 && n <= 3 && isS(0) && (n < 2 || isI(1)) && (n < 3 || isI(2))) {
		S(0);
		for (size_t i = 1; i < n; i++) I(i);
		c.tmpl = "ys::sm::s_count($R, $0, " + std::string(n >= 2 ? "$1" : "0") + ", " + (n >= 3 ? "$2" : "0") + ", " + std::to_string(n) + ", " + wh + ")";
		c.recv = recv.c;
		rk = K::I;
	} else if (mn == "split" && n <= 1 && (n == 0 || isS(0)) && listStr()) {
		if (n) S(0);
		c.tmpl = n ? "ys::sm::s_split($R, $0)" : "ys::sm::s_split_ws($R)";
		c.recv = recv.c;
		rk = K::G;
		rty = m->sty;
	} else if ((mn == "lines" || mn == "words") && n == 0 && listStr()) {
		c.tmpl = mn == "lines" ? "ys::sm::s_lines($R)" : "ys::sm::s_split_ws($R)";
		c.recv = recv.c;
		rk = K::G;
		rty = m->sty;
	} else if (mn == "chars" && n <= 2 && listStr()) {
		bool allI = true;
		for (size_t i = 0; i < n; i++) allI = allI && isI(i);
		if (!allI) return false;
		for (size_t i = 0; i < n; i++) I(i);
		c.tmpl = "ys::sm::s_chars($R, " + std::to_string(n) + ", " + (n >= 1 ? "$0" : "0") + ", " + (n >= 2 ? "$1" : "0") + ")";
		c.recv = recv.c;
		rk = K::G;
		rty = m->sty;
	} else if ((mn == "partition" || mn == "rpartition") && n == 1 && isS(0) && m->sty && kindOf(m->sty) == K::T) {
		S(0);
		c.tmpl = cppT(m->sty) + "(ys::sm::s_partition($R, $0, " + (mn[0] == 'r' ? "true" : "false") + ", " + wh + "))";
		c.recv = recv.c;
		rk = K::T;
		rty = m->sty;
	} else if (mn == "upper" || mn == "lower" || mn == "capitalize" || mn == "casefold" || mn == "title" || mn == "swapcase") {
		bool copy = false;
		if (n == 1 && isBool(0) && mn != "title" && mn != "swapcase") copy = !boolVal(0);
		else if (n != 0) return false;
		c.recv = copy ? recv.c : rlv;
		c.tmpl = std::string("ys::sm::s_") + mn + (copy ? "_c" : (mn == "upper" || mn == "lower") ? "_i" : "") + "($R)";
		inplace = !copy;
	} else if (mn == "strip" || mn == "lstrip" || mn == "rstrip") {
		bool copy = false, hasChars = false;
		size_t ci = 0;
		if (n == 1 && isBool(0)) copy = !boolVal(0);
		else if (n == 1 && isS(0)) { hasChars = true; ci = 0; }
		else if (n == 2 && isS(0) && isBool(1)) { hasChars = true; copy = !boolVal(1); }
		else if (n != 0) return false;
		if (hasChars) S(ci);
		c.recv = copy ? recv.c : rlv;
		c.tmpl = std::string("ys::sm::s_strip") + (copy ? "_c" : "") + "($R, " + (mn[0] == 'l' ? "1" : mn[0] == 'r' ? "2" : "0") + ", " + (hasChars ? "$0" : "ys::sm::k_ws") + ")";
		inplace = !copy;
	} else if ((mn == "trim" || mn == "trim_left" || mn == "trim_right") && n <= 1 && (n == 0 || isS(0))) {
		if (n) S(0);
		c.recv = rlv;
		c.tmpl = std::string("ys::sm::s_trim($R, ") + (mn == "trim" ? "0" : mn == "trim_left" ? "1" : "2") + ", " + (n ? "$0" : "ys::sm::k_ws") + ")";
		inplace = true;
	} else if (mn == "ljust" || mn == "rjust" || mn == "center" || mn == "pad_left" || mn == "pad_right") {
		bool basic = mn[0] == 'l' || mn[0] == 'r' || mn[0] == 'c';
		if (n < 1 || !isI(0)) return false;
		bool hasFill = false, copy = false;
		if (n == 2 && isS(1)) hasFill = true;
		else if (n == 2 && basic && isBool(1)) copy = !boolVal(1);
		else if (n == 3 && basic && isS(1) && isBool(2)) { hasFill = true; copy = !boolVal(2); }
		else if (n != 1) return false;
		I(0);
		if (hasFill) S(1);
		int kind = mn == "ljust" ? 0 : mn == "rjust" ? 1 : mn == "center" ? 2 : mn == "pad_left" ? 3 : 4;
		c.recv = copy ? recv.c : rlv;
		c.tmpl = std::string("ys::sm::s_just") + (copy ? "_c" : "") + "($R, " + std::to_string(kind) + ", $0, " + (hasFill ? "$1" : "std::string()") + ", " + (hasFill ? "true" : "false") + ", " + quote(mn) + ", " + wh + ")";
		inplace = !copy;
	} else if (mn == "zfill" && n == 1 && isI(0)) {
		I(0);
		c.recv = rlv;
		c.tmpl = "ys::sm::s_zfill($R, $0, " + quote(mn) + ", " + wh + ")";
		inplace = true;
	} else if (mn == "repeat" && n == 1 && isI(0)) {
		I(0);
		c.recv = rlv;
		c.tmpl = "ys::sm::s_repeat($R, $0, " + wh + ")";
		inplace = true;
	} else if ((mn == "replace" || mn == "replace_first" || mn == "replace_last") && n == 2 && isS(0) && isS(1)) {
		S(0);
		S(1);
		c.recv = rlv;
		c.tmpl = "ys::sm::s_replace($R, $0, $1, " + std::string(mn == "replace" ? "0" : mn == "replace_first" ? "1" : "2") + ", " + quote(mn) + ", " + wh + ")";
		inplace = true;
	} else if (mn == "append" && n == 1 && isS(0)) {
		S(0);
		c.recv = rlv;
		c.tmpl = "ys::sm::s_append($R, $0)";
		inplace = true;
	} else if ((mn == "remove_prefix" || mn == "remove_suffix") && n == 1 && isS(0)) {
		S(0);
		c.recv = rlv;
		c.tmpl = std::string("ys::sm::s_") + mn + "($R, $0)";
		inplace = true;
	} else return false;
	if (!ok) return false;
	if (inplace && !lvalue) c.tmpRecv = recv.c;
	if (inplace && lvalue && c.seq && m->object->type == ExprType::VAR) { pinsOn(); c.pin = strPins && rebinds(effOf(m->args), m->object, false, true); VarInfo *vi = c.pin ? find(static_cast<VarExpr *>(m->object)->name) : nullptr; if (vi && vi->boxed) c.cell = vi->cpp; }
	else if (c.tmpRecv.empty() && c.seq) // an argument that stores a new string into the receiver's variable: the VM has the old object, a copy of the receiver is what the method works on
		for (auto *x : m->args) if (laterWrites(m->object, x) == 1) { c.tmpRecv = recv.c; break; }
	gUsesMeth = true;
	std::string call = c.build(inplace && c.seq);
	if (inplace) {
		if (disc) out = Em{"((void)" + call + ")", K::N};
		else out = Em{"std::string(" + call + ")", K::S};
	} else {
		out = Em{call, rk, rbig, rty};
		if (rk == K::T || rk == K::G) out.ty = rty;
	}
	return true;
}

// list methods on list[int], list[float], list[str]: the VM's algorithms (strict_rt_methods.hpp), no bridge call
bool Emitter::listMethodNative(MethodCallExpr *m, const Em &recv, bool lvalue, bool disc, Em &out) {
	if (getenv("YMM_NO_METHODS")) return false; // A/B switch for the benchmarks: the old bridge code
	const std::string &mn = m->method;
	const size_t n = m->args.size();
	if (!recv.ty || recv.ty->k != TK::List || recv.ty->args.size() != 1) return false;
	TypeP et = recv.ty->args[0];
	const std::string wh = loc(m);
	if (mn == "join" && n <= 1 && (recv.k == K::G || recv.k == K::LI) && (n == 0 || (m->args[0]->sty && m->args[0]->sty->k == TK::Str))) {
		if (recv.k == K::G && et->k != TK::Str) return false;
		if (recv.k == K::LI && et->k != TK::Int) return false;
		if (bigT(et)) return false;
		std::string sep = "std::string()";
		bool calmArgs = n == 0 || simpleObj(m->args[0]) || litExpr(m->args[0]);
		Em a;
		TempObj owner(*this, n ? m->args[0] : nullptr);
		if (n) { a = ex(m->args[0]); if (a.k != K::S) return false; sep = a.c; }
		gUsesMeth = true;
		std::string fn = recv.k == K::G ? "ys::sm::s_join" : "ys::sm::s_join_ints";
		if (!owner.obj && (calmArgs || simpleObj(m->object)) && !actsInTurn(m)) out = Em{fn + "(" + recv.c + ", " + sep + ")", K::S};
		else { std::string r = tmp(), s = tmp(); out = Em{"\001 auto &&" + r + " = " + recv.c + "; " + owner.pre + "auto &&" + s + " = " + sep + "; " + fn + "(" + r + ", " + s + "); })", K::S}; }
		return true;
	}
	const bool isLI = recv.k == K::LI && et->k == TK::Int && !bigT(et), isLF = recv.k == K::LF && et->k == TK::Float, isGS = recv.k == K::G && et->k == TK::Str;
	if (!(isLI || isLF || isGS)) return false;
	const K ek = isLI ? K::I : isLF ? K::F : K::S;
	const std::string elemCpp = isLI ? "ys::i64" : isLF ? "double" : "std::string";
	Call c;
	{
		int nonCalm = 0;
		if (!(simpleObj(m->object) || litExpr(m->object))) nonCalm++;
		for (auto *a : m->args) if (!(simpleObj(a) || litExpr(a) || a->type == ExprType::LAMBDA)) nonCalm++;
		c.seq = n > 0 && (nonCalm > 0 || actsInTurn(m));
	}
	bool ok = true;
	auto isTy = [&](size_t i, TK k) { return m->args[i]->sty && m->args[i]->sty->k == k; };
	auto X = [&](size_t i) { Em e = ownedArg(*this, c, m->args[i]); if (e.k != ek || e.big) ok = false; c.args.push_back(e.c); c.isInt.push_back(false); }; // an element
	auto I = [&](size_t i) { Em e = ex(m->args[i]); if (e.k != K::I || e.big) ok = false; c.args.push_back("(ys::i64)(" + e.c + ")"); c.isInt.push_back(true); };
	auto B = [&](size_t i) { Em e = ownedArg(*this, c, m->args[i]); if (e.k != K::B) ok = false; c.args.push_back(e.c); c.isInt.push_back(false); };
	auto FN = [&](size_t i) { Em e = ownedArg(*this, c, m->args[i]); if (e.k != K::FN) ok = false; c.args.push_back(e.c); c.isInt.push_back(false); };
	auto kindIs = [&](TypeP t, TK k) { return t && t->k == k && !bigT(t); };
	auto elemKind = [&](TypeP t) { return ek == K::I ? kindIs(t, TK::Int) : ek == K::F ? kindIs(t, TK::Float) : kindIs(t, TK::Str); };
	auto listOf = [&](TypeP t) { return t && t->k == TK::List && t->args.size() == 1 && elemKind(t->args[0]) && kindOf(t) == recv.k; };
	c.recv = recv.c;
	const bool mutator = lvalue && disc;
	K rk = ek;
	TypeP rty = nullptr;
	bool rbig = false;
	if ((mn == "first" || mn == "last") && n == 0) {
		c.tmpl = std::string("ys::sm::l_") + mn + "($R, " + wh + ")";
		if (ek == K::S) c.tmpl = "std::string(" + c.tmpl + ")";
	} else if (mn == "sorted" && n <= 1 && (n == 0 || isTy(0, TK::Bool)) && !(isGS && n == 0)) {
		if (n) B(0);
		c.tmpl = std::string("ys::sm::l_sorted($R, ") + (n ? "$0" : "false") + ")";
		rk = recv.k;
		rty = recv.ty;
	} else if (mn == "reversed" && n == 0 && !isGS) {
		c.tmpl = "ys::sm::l_reversed($R)";
		rk = recv.k;
		rty = recv.ty;
	} else if ((mn == "index" || mn == "count") && n == 1 && elemKind(m->args[0]->sty)) {
		X(0);
		c.tmpl = std::string("ys::sm::l_") + mn + "($R, $0)";
		rk = K::I;
	} else if (mn == "sum" && n == 0 && (isLI || isLF)) {
		c.tmpl = isLI ? "ys::sm::l_sum_i($R, " + wh + ")" : "ys::sm::l_sum_f($R)";
		if (isLI) rbig = true;
		rk = isLI ? K::I : K::F;
	} else if (mn == "average" && n == 0 && (isLI || isLF)) {
		c.tmpl = isLI ? "ys::sm::l_average_i($R, " + wh + ")" : "ys::sm::l_average_f($R)";
		rk = K::F;
	} else if ((mn == "min" || mn == "max") && n == 0 && recv.ty->args[0]->k != TK::Set && recv.ty->args[0]->k != TK::Dict) {
		c.tmpl = std::string("ys::sm::l_") + mn + "($R, " + wh + ")";
	} else if (mn == "insert" && n == 2 && mutator && !isGS && isTy(0, TK::Int)) {
		I(0);
		X(1);
		c.tmpl = "(ys::list_insert($R, $0, (" + elemCpp + ")($1), " + wh + "), 0)";
		rk = K::N;
	} else if (mn == "remove" && n == 1 && mutator && elemKind(m->args[0]->sty)) {
		X(0);
		c.tmpl = "(ys::sm::l_remove($R, $0, " + wh + "), 0)";
		rk = K::N;
	} else if (mn == "pop" && n == 1 && lvalue && !isGS && isTy(0, TK::Int)) {
		I(0);
		c.tmpl = "ys::list_pop_at($R, $0, " + wh + ")";
	} else if (mn == "extend" && n == 1 && mutator && listOf(m->args[0]->sty)) {
		Em e = ownedArg(*this, c, m->args[0]);
		if (e.k != recv.k) return false;
		c.args.push_back(e.c);
		c.isInt.push_back(false);
		c.tmpl = "(ys::sm::l_extend($R, $0), 0)";
		rk = K::N;
	} else if (mn == "reverse" && n == 0 && mutator && !isGS) {
		c.tmpl = "(ys::list_reverse($R), 0)";
		rk = K::N;
	} else if (mn == "unique" && n == 0 && mutator) {
		c.tmpl = isLI ? "(ys::sm::l_unique_i($R), 0)" : "(ys::sm::l_unique($R), 0)";
		rk = K::N;
	} else if (mn == "sort" && n <= 1 && mutator && !isGS && (n == 0 || isTy(0, TK::Bool))) {
		if (n) B(0);
		c.tmpl = std::string("(ys::sm::l_sort($R, ") + (n ? "$0" : "false") + "), 0)";
		rk = K::N;
	} else if ((mn == "map" || mn == "select" || mn == "filter" || mn == "reject" || mn == "find") && n == 1 && isTy(0, TK::Func) && m->args[0]->sty->args.size() == 1 && elemKind(m->args[0]->sty->args[0])) {
		TypeP ft = m->args[0]->sty;
		if (mn == "map") {
			TypeP ot = m->sty && m->sty->k == TK::List && m->sty->args.size() == 1 ? m->sty->args[0] : nullptr;
			if (!ot || !(kindIs(ot, TK::Int) || kindIs(ot, TK::Float) || kindIs(ot, TK::Str)) || !ft->ret || ft->ret->k != ot->k || bigT(ft->ret)) return false;
			K ok2 = kindOf(m->sty);
			if (!(ok2 == K::LI || ok2 == K::LF || ok2 == K::G)) return false;
			FN(0);
			c.tmpl = "ys::sm::l_map<" + cppT(m->sty) + ">($R, $0)";
			rk = ok2;
			rty = m->sty;
		} else if (mn == "find") {
			if (!kindIs(ft->ret, TK::Bool) || !m->sty || kindOf(m->sty) != K::P) return false;
			FN(0);
			c.tmpl = "ys::sm::l_find($R, $0)";
			rk = K::P;
			rty = m->sty;
		} else {
			if (!kindIs(ft->ret, TK::Bool)) return false;
			FN(0);
			c.tmpl = std::string("ys::sm::l_select($R, $0, ") + (mn == "reject" ? "false" : "true") + ")";
			rk = recv.k;
			rty = recv.ty;
		}
	} else if (mn == "fold" && n == 2 && isTy(1, TK::Func) && (isTy(0, TK::Int) || isTy(0, TK::Float)) && !bigT(m->args[0]->sty) && m->args[1]->sty->args.size() == 2
		&& m->args[1]->sty->args[0]->k == m->args[0]->sty->k && elemKind(m->args[1]->sty->args[1]) && m->args[1]->sty->ret && m->args[1]->sty->ret->k == m->args[0]->sty->k && !bigT(m->args[1]->sty->ret)) {
		Em a = ex(m->args[0]);
		if (a.big || a.k != (m->args[0]->sty->k == TK::Int ? K::I : K::F)) return false;
		c.args.push_back(a.c);
		c.isInt.push_back(false);
		FN(1);
		const std::string U = m->args[0]->sty->k == TK::Int ? "ys::i64" : "double";
		c.tmpl = "ys::sm::l_fold<" + U + ">($R, (" + U + ")($0), $1)";
		rk = m->args[0]->sty->k == TK::Int ? K::I : K::F;
	} else if (mn == "sort_by" && n >= 1 && n <= 2 && mutator && isTy(0, TK::Func) && m->args[0]->sty->args.size() == 1 && elemKind(m->args[0]->sty->args[0]) && m->args[0]->sty->ret
		&& (kindIs(m->args[0]->sty->ret, TK::Int) || kindIs(m->args[0]->sty->ret, TK::Float) || kindIs(m->args[0]->sty->ret, TK::Str)) && (n == 1 || isTy(1, TK::Bool))) {
		FN(0);
		if (n == 2) B(1);
		c.tmpl = std::string("(ys::sm::l_sort_by($R, $0, ") + (n == 2 ? "$1" : "false") + "), 0)";
		rk = K::N;
	} else if (mn == "contains" && n == 1 && elemKind(m->args[0]->sty)) {
		X(0);
		c.tmpl = "ys::sm::l_contains($R, $0)";
		rk = K::B;
	} else if (mn == "swap" && n == 2 && mutator && !isGS && isTy(0, TK::Int) && isTy(1, TK::Int) && !bigT(m->args[0]->sty) && !bigT(m->args[1]->sty)) {
		I(0);
		I(1);
		c.tmpl = "(ys::sm::l_swap($R, $0, $1, " + wh + "), 0)";
		rk = K::N;
	} else if (mn == "copy" && n == 0 && !isGS) {
		c.tmpl = "ys::sm::l_copy($R)";
		rk = recv.k;
		rty = recv.ty;
	} else if ((mn == "take" || mn == "drop") && n == 1 && !isGS && isTy(0, TK::Int) && !bigT(m->args[0]->sty)) {
		I(0);
		c.tmpl = std::string("ys::sm::l_") + mn + "($R, $0, " + wh + ")";
		rk = recv.k;
		rty = recv.ty;
	} else if ((mn == "any" || mn == "all") && n == 1 && isTy(0, TK::Func) && m->args[0]->sty->args.size() == 1 && elemKind(m->args[0]->sty->args[0]) && kindIs(m->args[0]->sty->ret, TK::Bool)) {
		FN(0);
		c.tmpl = std::string("ys::sm::l_") + mn + "($R, $0)";
		rk = K::B;
	} else if (mn == "sorted_by" && n >= 1 && n <= 2 && !isGS && isTy(0, TK::Func) && m->args[0]->sty->args.size() == 1 && elemKind(m->args[0]->sty->args[0]) && m->args[0]->sty->ret
		&& (kindIs(m->args[0]->sty->ret, TK::Int) || kindIs(m->args[0]->sty->ret, TK::Float) || kindIs(m->args[0]->sty->ret, TK::Str)) && (n == 1 || isTy(1, TK::Bool))) {
		FN(0);
		if (n == 2) B(1);
		c.tmpl = std::string("ys::sm::l_sorted_by_k($R, $0, ") + (n == 2 ? "$1" : "false") + ")";
		rk = recv.k;
		rty = recv.ty;
	} else return false;
	if (!ok) return false;
	gUsesMeth = true;
	out = Em{c.build(), rk, rbig, rty};
	if (rk == K::P || rk == K::G || rk == K::LI || rk == K::LF) out.ty = rty;
	return true;
}

// dict methods on dict[int | str, int | float | str] (the table is the VM's own: ys::Dict)
bool Emitter::dictMethodNative(MethodCallExpr *m, const Em &recv, bool lvalue, bool disc, Em &out) {
	if (getenv("YMM_NO_METHODS")) return false; // A/B switch for the benchmarks: the old bridge code
	const std::string &mn = m->method;
	const size_t n = m->args.size();
	(void)disc;
	if (!recv.ty || recv.ty->k != TK::Dict || recv.ty->args.size() != 2) return false;
	TypeP kt = recv.ty->args[0], vt = recv.ty->args[1];
	auto plain = [&](TypeP t) { return t && (t->k == TK::Int || t->k == TK::Float || t->k == TK::Str) && !bigT(t); };
	const K kk = kindOf(kt), vk = kindOf(vt);
	const bool objs = vk == K::O && vt->k == TK::Class; // dict[str, Record]: has_key, is_empty and pop(key)
	const bool cellRead = dictCell(vt) && (mn == "has_key" || mn == "is_empty"); // dict[str, list[int]]: the lists are not touched
	const bool tupV = vk == K::T && vt->k == TK::Tuple && (mn == "has_key" || mn == "is_empty" || mn == "copy" || (mn == "pop" && n == 1)); // dict[str, tuple]: an immutable value, copied as it is
	if (!plain(kt) || kt->k == TK::Float || !(plain(vt) || tupV || cellRead || (objs && (mn == "has_key" || mn == "is_empty" || (mn == "pop" && n == 1) || (mn == "get_or_insert" && n == 2))))) return false;
	const std::string wh = loc(m);
	Call c;
	{
		int nonCalm = 0;
		if (!(simpleObj(m->object) || litExpr(m->object))) nonCalm++;
		for (auto *a : m->args) if (!(simpleObj(a) || litExpr(a))) nonCalm++;
		c.seq = n > 0 && (nonCalm > 0 || actsInTurn(m));
	}
	bool ok = true;
	auto A = [&](size_t i, K want) { Em e = ownedArg(*this, c, m->args[i]); if (e.k != want || e.big) ok = false; c.args.push_back(e.c); c.isInt.push_back(false); };
	auto sameDict = [&](size_t i) { TypeP a = m->args[i]->sty; return a && a->k == TK::Dict && a->args.size() == 2 && kindOf(a) == K::D && cppT(a) == cppT(recv.ty); };
	c.recv = recv.c;
	K rk = K::N;
	TypeP rty = nullptr;
	const bool mutator = lvalue;
	if (mn == "has_key" && n == 1 && m->args[0]->sty && m->args[0]->sty->k == kt->k) { A(0, kk); c.tmpl = "ys::sm::d_has_key($R, $0)"; rk = K::B; }
	else if (mn == "has_value" && n == 1 && m->args[0]->sty && m->args[0]->sty->k == vt->k) { A(0, vk); c.tmpl = "ys::sm::d_has_value($R, $0)"; rk = K::B; }
	else if (mn == "is_empty" && n == 0) { c.tmpl = "($R).empty()"; rk = K::B; }
	else if ((mn == "update" || mn == "merge") && n == 1 && mutator && disc && sameDict(0)) { A(0, K::D); c.tmpl = "(ys::sm::d_update($R, $0), 0)"; }
	else if (mn == "pop" && n == 1 && mutator && m->args[0]->sty && m->args[0]->sty->k == kt->k) { A(0, kk); c.tmpl = std::string(objs ? "ys::sm::d_pop_obj" : "ys::sm::d_pop") + "($R, $0, " + wh + ")"; rk = vk; }
	else if (mn == "pop" && n == 0 && mutator) { c.tmpl = "ys::sm::d_pop0($R, " + wh + ")"; rk = vk; }
	else if (mn == "get_or_insert" && n == 2 && mutator && m->args[0]->sty && m->args[0]->sty->k == kt->k && m->args[1]->sty && m->args[1]->sty->k == vt->k) { A(0, kk); A(1, vk); c.tmpl = "ys::sm::d_get_or_insert($R, $0, $1)"; rk = vk; }
	else if (mn == "find_key" && n == 1 && m->args[0]->sty && m->args[0]->sty->k == vt->k && m->sty && kindOf(m->sty) == K::P) { A(0, vk); c.tmpl = "ys::sm::d_find_key($R, $0)"; rk = K::P; rty = m->sty; }
	else if (mn == "copy" && n == 0) { c.tmpl = cppT(recv.ty) + "($R)"; rk = K::D; rty = recv.ty; }
	else return false;
	if (!ok) return false;
	gUsesMeth = true;
	std::string call = c.build();
	if (rk == K::N) { out = Em{call, K::N}; return true; }
	out = Em{call, rk, false, rty};
	if (rk == vk && rk != K::B && !rty) out.ty = vt;
	return true;
}

// set methods on set[int] / set[str] (the table is the VM's own)
bool Emitter::setMethodNative(MethodCallExpr *m, const Em &recv, Em &out) {
	if (getenv("YMM_NO_METHODS")) return false; // A/B switch for the benchmarks: the old bridge code
	const std::string &mn = m->method;
	const size_t n = m->args.size();
	if (!recv.ty || recv.ty->k != TK::Set || recv.ty->args.size() != 1) return false;
	TypeP et = recv.ty->args[0];
	if (!(et->k == TK::Int || et->k == TK::Str) || bigT(et)) return false;
	const std::string wh = loc(m);
	const bool isI = et->k == TK::Int;
	Call c;
	c.recv = recv.c;
	{
		int nonCalm = 0;
		if (!(simpleObj(m->object) || litExpr(m->object))) nonCalm++;
		for (auto *a : m->args) if (!(simpleObj(a) || litExpr(a) || a->type == ExprType::LAMBDA)) nonCalm++;
		c.seq = n > 0 && (nonCalm > 0 || actsInTurn(m));
	}
	bool ok = true;
	auto FN = [&](size_t i) { Em e = ownedArg(*this, c, m->args[i]); if (e.k != K::FN) ok = false; c.args.push_back(e.c); c.isInt.push_back(false); };
	auto lam = [&](size_t i, TK ret) { TypeP f = m->args[i]->sty; return f && f->k == TK::Func && f->args.size() == 1 && f->args[0]->k == et->k && f->ret && f->ret->k == ret; };
	K rk = K::N;
	TypeP rty = nullptr;
	if ((mn == "min" || mn == "max") && n == 0) { c.tmpl = std::string("ys::sm::set_") + mn + "($R, " + wh + ")"; rk = isI ? K::I : K::S; }
	else if (mn == "sum" && n == 0 && isI) { c.tmpl = "ys::sm::set_sum_i($R, " + wh + ")"; rk = K::I; }
	else if ((mn == "select" || mn == "reject") && n == 1 && lam(0, TK::Bool) && m->sty && kindOf(m->sty) == K::SE && cppT(m->sty) == cppT(recv.ty)) { FN(0); c.tmpl = std::string("ys::sm::set_select($R, $0, ") + (mn == "select" ? "true" : "false") + ")"; rk = K::SE; rty = m->sty; }
	else if (mn == "find" && n == 1 && lam(0, TK::Bool) && m->sty && kindOf(m->sty) == K::P) { FN(0); c.tmpl = "ys::sm::set_find($R, $0)"; rk = K::P; rty = m->sty; }
	else if ((mn == "any" || mn == "all") && n == 0) { c.tmpl = std::string("ys::sm::set_quant0($R, ") + (mn == "all" ? "true" : "false") + ")"; rk = K::B; }
	else if ((mn == "All_Of" || mn == "Any_Of" || mn == "None_Of" || mn == "One_Of") && n == 1 && lam(0, TK::Bool)) {
		FN(0);
		c.tmpl = std::string("ys::sm::set_of($R, $0, ") + (mn == "All_Of" ? "0" : mn == "Any_Of" ? "1" : mn == "None_Of" ? "2" : "3") + ")";
		rk = K::B;
	} else return false;
	if (!ok) return false;
	gUsesMeth = true;
	out = Em{c.build(), rk, rk == K::I, rty};
	if (rk == K::S) out.big = false;
	if (rk == K::I && c.tmpl.find("set_sum_i") == std::string::npos) out.big = false;
	if (rk == K::SE || rk == K::P) out.ty = rty;
	return true;
}

} // namespace ysemit
