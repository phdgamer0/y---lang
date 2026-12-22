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
	bool seq = false;
	std::string tmpRecv; // an in-place method on a temporary: the receiver is a local copy of this expression (a reference to a temporary would dangle)
	std::string build(bool recvRef = false) const {
		std::string pre, body;
		std::vector<std::string> names;
		if (seq) {
			pre = "\001 " + (!tmpRecv.empty() ? "std::string r_ = std::string(" + tmpRecv + "); " : std::string(recvRef ? "std::string &r_ = " : "auto &&r_ = ") + recv + "; ");
			for (size_t i = 0; i < args.size(); i++) pre += (isInt[i] ? "ys::i64 a" : "auto &&a") + std::to_string(i) + "_ = " + args[i] + "; ";
		}
		for (size_t i = 0; i < tmpl.size(); i++) {
			if (tmpl[i] != '$') { body += tmpl[i]; continue; }
			if (tmpl[i + 1] == 'R') { body += seq ? "r_" : recv; i++; continue; }
			size_t k = tmpl[i + 1] - '0';
			body += seq ? "a" + std::to_string(k) + "_" : args[k];
			i++;
		}
		return seq ? pre + body + "; })" : body;
	}
};
} // namespace

bool Emitter::strMethodNative(MethodCallExpr *m, const Em &recv, bool lvalue, bool disc, Em &out) {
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
	}
	bool ok = true;
	auto S = [&](size_t i) { Em e = ex(m->args[i]); if (e.k != K::S) ok = false; c.args.push_back(e.c); c.isInt.push_back(false); return (int)i; };
	auto I = [&](size_t i) { Em e = ex(m->args[i]); if (e.k != K::I || e.big) ok = false; c.args.push_back("(ys::i64)(" + e.c + ")"); c.isInt.push_back(true); return (int)i; };
	const std::string rlv = lvalue ? recv.c : "ys::sm::lv(std::string(" + recv.c + "))";
	bool inplace = false; // the result is the receiver (a std::string &)
	K rk = K::S;
	TypeP rty = nullptr;
	auto flagTest = [&](const char *fn) { c.tmpl = std::string("ys::sm::") + fn + "($R)"; c.recv = recv.c; rk = K::B; };

	static const std::map<std::string, const char *> tests = {{"isalpha", "s_isalpha"}, {"is_alpha", "s_isalpha"}, {"isalnum", "s_isalnum"}, {"is_alnum", "s_isalnum"}, {"isdigit", "s_isdigit"}, {"is_digit", "s_isdigit"},
		{"isspace", "s_isspace"}, {"is_space", "s_isspace"}, {"isupper", "s_isupper"}, {"is_upper", "s_isupper"}, {"islower", "s_islower"}, {"is_lower", "s_islower"}, {"isdecimal", "s_isdecimal"},
		{"isnumeric", "s_isnumeric"}, {"is_numeric", "s_isnumeric"}};
	auto listStr = [&] { return m->sty && m->sty->k == TK::List && m->sty->args.size() == 1 && m->sty->args[0]->k == TK::Str && kindOf(m->sty) == K::G; };
	auto it = tests.find(mn);
	if (it != tests.end() && n == 0) flagTest(it->second);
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
		c.tmpl = std::string("ys::sm::s_") + mn + (copy ? "_c" : "") + "($R)";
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
	} else if ((mn == "remove_prefix" || mn == "remove_suffix") && n == 1 && isS(0)) {
		S(0);
		c.recv = rlv;
		c.tmpl = std::string("ys::sm::s_") + mn + "($R, $0)";
		inplace = true;
	} else return false;
	if (!ok) return false;
	if (inplace && !lvalue) c.tmpRecv = recv.c;
	gUsesMeth = true;
	std::string call = c.build(inplace && c.seq);
	if (inplace) {
		if (disc) out = Em{"((void)" + call + ")", K::N};
		else out = Em{"std::string(" + call + ")", K::S};
	} else {
		out = Em{call, rk, false, rty};
		if (rk == K::T || rk == K::G) out.ty = rty;
	}
	return true;
}

// `xs.join(sep)` of a list of strings or ints
bool Emitter::listMethodNative(MethodCallExpr *m, const Em &recv, bool lvalue, bool disc, Em &out) {
	const std::string &mn = m->method;
	const size_t n = m->args.size();
	(void)lvalue;
	(void)disc;
	if (!recv.ty || recv.ty->k != TK::List || recv.ty->args.size() != 1) return false;
	TypeP et = recv.ty->args[0];
	if (mn == "join" && n <= 1 && (recv.k == K::G || recv.k == K::LI) && (n == 0 || (m->args[0]->sty && m->args[0]->sty->k == TK::Str))) {
		if (recv.k == K::G && et->k != TK::Str) return false;
		if (recv.k == K::LI && et->k != TK::Int) return false;
		if (bigT(et)) return false;
		std::string sep = "std::string()";
		bool calmArgs = n == 0 || simpleObj(m->args[0]) || litExpr(m->args[0]);
		Em a;
		if (n) { a = ex(m->args[0]); if (a.k != K::S) return false; sep = a.c; }
		gUsesMeth = true;
		std::string fn = recv.k == K::G ? "ys::sm::s_join" : "ys::sm::s_join_ints";
		if (calmArgs || simpleObj(m->object)) out = Em{fn + "(" + recv.c + ", " + sep + ")", K::S};
		else { std::string r = tmp(), s = tmp(); out = Em{"\001 auto &&" + r + " = " + recv.c + "; auto &&" + s + " = " + sep + "; " + fn + "(" + r + ", " + s + "); })", K::S}; }
		return true;
	}
	return false;
}

} // namespace ysemit
