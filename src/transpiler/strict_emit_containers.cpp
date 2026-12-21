// Strict native backend: the native container types (D187, docs/native-types.md): stack_array[T, N] as ys::SA<T, N> (include/ylang/strict_native_rt.hpp).
// A stack_array has the kind of the plain list of its element type (LI / LF / LB / LX), so the index, store, for, length, print and compare code of lists works on it;
// only its C++ type (cppT), its literal forms and its few methods are written here.
#include "strict_emit_internal.hpp"

namespace ysemit {

// the C++ element type of a stack_array / span of element type `el`
std::string nativeElemCpp(TypeP el) {
	if (isStackArray(el)) return nativeCpp(el); // a matrix: the row type
	switch (kindOf(tList(el))) {
	case K::LI: return "long long";
	case K::LF: return "double";
	case K::LB: return "ys::B8";
	case K::LX: return "ys::fx::Elem<" + fxCpp(fxK(el)) + ">";
	default: unsup("stack_array of " + el->str(), 0, 0);
	}
}

std::string nativeCpp(TypeP t) {
	if (isStackArray(t)) return "ys::SA<" + nativeElemCpp(t->args[0]) + ", " + std::to_string(nativeSize(t)) + ">";
	if (isSpan(t)) return "ys::Span<" + nativeElemCpp(t->args[0]) + ">";
	if (isBitset(t)) return "ys::BS<" + std::to_string(nativeSize(t)) + ">";
	if (isOrdered(t)) return "ys::OM<" + cppT(t->args[0]) + ", " + cppT(t->args[1]) + ">";
	unsup("native container " + t->str(), 0, 0);
}

// `[a, b, c]` where a stack_array is wanted: the array is built in place from the elements
Em Emitter::stackLit(ListExpr *l) {
	TypeP t = l->sty;
	TypeP et = t->args[0];
	if (isStackArray(et)) { // a matrix: the rows are stack_arrays (literals, or copies of variables: the checker wrapped those in `$`)
		std::string s = nativeCpp(t) + "(";
		for (size_t i = 0; i < l->elements.size(); i++) s += (i ? ", " : "") + ex(l->elements[i]).c;
		return Em{s + ")", K::M, false, t};
	}
	K lk = kindOf(tList(et));
	Sink sk{"ys::S_ELEM", "", l->line, l->col};
	if (lk == K::LI) { // an int expression that can outgrow 64 bits: the VM keeps the BigInt in the (untyped) list; the typed let / return / argument then fails with the VM's message
		bool anyBig = false;
		for (Expr *x : l->elements) if (ex(x).big && !safeInt(x)) anyBig = true;
		if (anyBig) {
			if (l != compSinkExpr || compSinkPrint) unsup("stack_array literal with an int expression that can overflow (outside a let or return)", l->line, l->col);
			std::string s = nativeCpp(t) + "(ys::comp_li(std::vector<ys::I>{";
			for (size_t i = 0; i < l->elements.size(); i++) {
				Em v = ex(l->elements[i]);
				s += (i ? ", " : "") + (v.big && !safeInt(l->elements[i]) ? v.c : "ys::mk(" + convE(l->elements[i], K::I, sk) + ")");
			}
			return Em{s + "}, " + quote(compSinkPre) + ", " + std::to_string(compSinkLine) + ", " + std::to_string(compSinkCol) + "))", lk, false, t};
		}
	}
	std::string s = nativeCpp(t) + "(";
	for (size_t i = 0; i < l->elements.size(); i++) {
		Expr *x = l->elements[i];
		std::string v = lk == K::LX ? convE(x, K::FX, sk, et) : convE(x, elemOf(lk), sk);
		s += (i ? ", " : "") + (lk == K::LB ? "(ys::B8)(" + v + ")" : v);
	}
	return Em{s + ")", lk, false, t};
}

// `[v] * N`: every element the same
Em Emitter::stackRep(BinExpr *b) {
	TypeP t = b->sty;
	TypeP et = t->args[0];
	if (isStackArray(et)) return Em{"ys::sa_rep<" + nativeCpp(et) + ", " + std::to_string(nativeSize(t)) + ">(" + ex(static_cast<ListExpr *>(b->left)->elements[0]).c + ")", K::M, false, t};
	K lk = kindOf(tList(et));
	auto *lit = static_cast<ListExpr *>(b->left);
	Expr *x = lit->elements[0];
	Sink sk{"ys::S_ELEM", "", b->line, b->col};
	if (lk == K::LI && ex(x).big && !safeInt(x)) unsup("[v] * N of an int expression that can overflow", x->line, x->col);
	std::string v = lk == K::LX ? convE(x, K::FX, sk, et) : convE(x, elemOf(lk), sk);
	if (lk == K::LB) v = "(ys::B8)(" + v + ")";
	return Em{"ys::sa_rep<" + nativeElemCpp(et) + ", " + std::to_string(nativeSize(t)) + ">(" + v + ")", lk, false, t};
}

// `bitset[N]()` / `ordered_map[K, V]()`
Em Emitter::nativeCtor(CallExpr *c) {
	TypeP t = c->sty;
	if (isStackArray(t)) { // `stack_array[T, N](xs)` (D191): a copy of the list, the length checked at run time
		Em v = ex(c->args[0]);
		return Em{"ys::sa_from<" + nativeElemCpp(t->args[0]) + ", " + std::to_string(nativeSize(t)) + ">(" + v.c + ", " + quote(t->str()) + ", " + std::to_string(c->line) + ", " + std::to_string(c->col) + ")", kindOf(tList(t->args[0])), false, t};
	}
	return Em{nativeCpp(t) + "()", kindOf(t), false, t};
}

// the operators of a bitset: `&& || ^^ << >> !! === !==` (nullptr result of the checker's nativeBinary: both operands have the same bitset type)
bool Emitter::nativeBinEmit(BinExpr *b, Em &out) {
	if (!b->left && b->op == TokenType::BITWISE_NOT && b->right && isBitset(b->right->sty)) { // `!!x`
		Em x = ex(b->right);
		out = Em{"ys::bs_not(" + x.c + ")", K::LB, false, b->right->sty};
		return true;
	}
	if (!b->left || b->unary || !b->left->sty || !b->right->sty || !isBitset(b->left->sty)) return false;
	switch (b->op) {
	case TokenType::BITWISE_AND: case TokenType::BITWISE_OR: case TokenType::BITWISE_XOR: case TokenType::STRICT_EQ: case TokenType::STRICT_NEQ: case TokenType::BITWISE_SHL: case TokenType::BITWISE_SHR: {
		Em l = ex(b->left), r = ex(b->right);
		out = bitsetBinary(b->op, l, r, b->left->sty, b->line, b->col);
		return true;
	}
	default: return false;
	}
}

// `a op b` where a is a bitset (also the compound `a &&= b`)
Em Emitter::bitsetBinary(TokenType op, const Em &l, const Em &r, TypeP bt, int line, int col) {
	std::string where = std::to_string(line) + ", " + std::to_string(col);
	switch (op) {
	case TokenType::BITWISE_AND: return Em{"ys::bs_and(" + l.c + ", " + r.c + ")", K::LB, false, bt};
	case TokenType::BITWISE_OR: return Em{"ys::bs_or(" + l.c + ", " + r.c + ")", K::LB, false, bt};
	case TokenType::BITWISE_XOR: return Em{"ys::bs_xor(" + l.c + ", " + r.c + ")", K::LB, false, bt};
	case TokenType::STRICT_EQ: return Em{"(" + l.c + " == " + r.c + ")", K::B, false, tBool()};
	case TokenType::STRICT_NEQ: return Em{"(" + l.c + " != " + r.c + ")", K::B, false, tBool()};
	case TokenType::BITWISE_SHL: case TokenType::BITWISE_SHR:
		if (r.k != K::I && r.k != K::FX) unsup("a bitset shift by this kind of count", line, col);
		if (r.big) unsup("a bitset shift by an int that can outgrow 64 bits", line, col);
		return Em{std::string(op == TokenType::BITWISE_SHL ? "ys::bs_shl(" : "ys::bs_shr(") + l.c + ", (long long)(" + r.c + "), " + where + ")", K::LB, false, bt};
	default: unsup("operator on a bitset", line, col);
	}
}

// the methods of a stack_array (fill, reverse, sort, swap, to_list, copy), of a bitset and of an ordered_map; the checker resolved them with the owner "stack_array" / "bitset" / "ordered_map"
Em Emitter::containerMethod(MethodCallExpr *m) {
	TypeP rt = m->object->sty;
	if (isBitset(rt)) return bitsetMethod(m);
	if (isOrdered(rt)) return orderedMethod(m);
	const std::string &n = m->method;
	TypeP et = rt->args[0];
	K lk = kindOf(tList(et));
	Em obj = ex(m->object);
	std::string where = loc(m);
	if (n == "copy") return Em{"(" + obj.c + ")", lk, false, rt};
	if (n == "to_list") return Em{"std::vector<" + nativeElemCpp(et) + ">(" + obj.c + ".begin(), " + obj.c + ".end())", lk, false, m->sty};
	if (!isPlace(m->object)) unsup("a method that changes a stack_array that is not a variable, field or element", m->line, m->col);
	std::string o = obj.c;
	if (n == "fill") {
		Sink sk{"ys::S_ELEM", "", m->line, m->col};
		Expr *x = m->args[0];
		if (lk == K::LI && ex(x).big && !safeInt(x)) unsup("fill with an int expression that can overflow", x->line, x->col);
		std::string v = lk == K::LX ? convE(x, K::FX, sk, et) : convE(x, elemOf(lk), sk);
		if (lk == K::LB) v = "(ys::B8)(" + v + ")";
		return Em{"\001 " + o + ".fill(" + "static_cast<" + nativeElemCpp(et) + ">(" + v + ")); (" + o + "); })", lk, false, rt};
	}
	if (n == "reverse") return Em{"\001 std::reverse(" + o + ".begin(), " + o + ".end()); (" + o + "); })", lk, false, rt};
	if (n == "sort") return Em{"\001 std::stable_sort(" + o + ".begin(), " + o + ".end()); (" + o + "); })", lk, false, rt};
	if (n == "swap") {
		Em i = ex(m->args[0]), j = ex(m->args[1]);
		if (i.k != K::I || j.k != K::I || i.big || j.big) unsup("swap with an index of this kind", m->line, m->col);
		return Em{"\001 ys::sa_swap(" + o + ", " + i.c + ", " + j.c + ", " + where + "); (" + o + "); })", lk, false, rt};
	}
	unsup("stack_array method " + n, m->line, m->col);
}


// the methods of a bitset
Em Emitter::bitsetMethod(MethodCallExpr *m) {
	TypeP rt = m->object->sty;
	const std::string &n = m->method;
	Em obj = ex(m->object);
	std::string where = loc(m);
	if (n == "copy") return Em{"(" + obj.c + ")", K::LB, false, rt};
	if (n == "count") return Em{"(long long)(" + obj.c + ").b.count()", K::I, false, tInt()};
	if (n == "any") return Em{"(" + obj.c + ").b.any()", K::B, false, tBool()};
	if (n == "none") return Em{"(" + obj.c + ").b.none()", K::B, false, tBool()};
	if (n == "all") return Em{"(" + obj.c + ").b.all()", K::B, false, tBool()};
	if (n == "to_uint64") return Em{"(unsigned long long)(" + obj.c + ").b.to_ullong()", K::FX, false, m->sty};
	if (n == "from_uint64") {
		Sink sk{"ys::S_ELEM", "", m->line, m->col};
		std::string v = convE(m->args[0], K::FX, sk, tFixed("uint64"));
		return Em{"ys::bs_from<" + std::to_string(nativeSize(rt)) + ">(" + v + ", " + where + ")", K::LB, false, rt};
	}
	if (!isPlace(m->object)) unsup("a method that changes a bitset that is not a variable, field or element", m->line, m->col);
	std::string o = obj.c;
	if (n == "flip_all") return Em{"\001 (" + o + ").b.flip(); (" + o + "); })", K::LB, false, rt};
	if (n == "set" || n == "reset" || n == "flip") {
		Em i = ex(m->args[0]);
		if (i.k != K::I) unsup("a bit index of this kind", m->line, m->col);
		std::string call = n == "flip" ? "ys::bs_flip(" + o + ", " + i.c + ", " + where + ")" : "ys::bs_set(" + o + ", " + i.c + ", " + (n == "set" ? "true" : "false") + ", " + where + ")";
		return Em{"\001 " + call + "; (" + o + "); })", K::LB, false, rt};
	}
	unsup("bitset method " + n, m->line, m->col);
}


// the methods of an ordered_map (the checker renamed lower_bound / upper_bound to lower_or_none / upper_or_none: the names of the VM's NativeOrderedMap)
Em Emitter::orderedMethod(MethodCallExpr *m) {
	TypeP rt = m->object->sty;
	const std::string &n = m->method;
	TypeP KT = rt->args[0], VT = rt->args[1];
	Em obj = ex(m->object);
	std::string where = loc(m);
	std::string o = obj.c;
	auto arg = [&](Expr *x, TypeP t) {
		K k = kindOf(t);
		Sink sk{"ys::S_ELEM", "", x->line, x->col};
		Em e = ex(x);
		if (k == K::I && e.big && !safeInt(x)) unsup("an ordered_map key or value that is an int expression that can overflow", x->line, x->col);
		return convE(x, k, sk);
	};
	auto res = [&](const std::string &c, TypeP t) { return Em{c, kindOf(t), false, t}; };
	if (n == "copy") return Em{"(" + o + ")", kindOf(rt), false, rt};
	if (n == "get") return res("ys::om_get(" + o + ", " + arg(m->args[0], KT) + ", " + arg(m->args[1], VT) + ", " + where + ")", VT);
	if (n == "first_key") return res("ys::om_first(" + o + ", " + where + ")", KT);
	if (n == "last_key") return res("ys::om_last(" + o + ", " + where + ")", KT);
	if (n == "keys" || n == "values" || n == "items") {
		std::string L = cppT(m->sty);
		return res("ys::om_" + n + "<" + L + ">(" + o + ")", m->sty);
	}
	if (n == "range") return res("ys::om_range<" + cppT(m->sty) + ">(" + o + ", " + arg(m->args[0], KT) + ", " + arg(m->args[1], KT) + ", " + where + ")", m->sty);
	if (n == "lower_or_none") return res("ys::om_lower(" + o + ", " + arg(m->args[0], KT) + ", " + where + ")", m->sty);
	if (n == "upper_or_none") return res("ys::om_upper(" + o + ", " + arg(m->args[0], KT) + ", " + where + ")", m->sty);
	if (!isPlace(m->object)) unsup("a method that changes an ordered_map that is not a variable, field or element", m->line, m->col);
	if (n == "pop_first") return res("ys::om_pop_first(" + o + ", " + where + ")", m->sty);
	if (n == "pop_last") return res("ys::om_pop_last(" + o + ", " + where + ")", m->sty);
	if (n == "remove") return res("ys::om_remove(" + o + ", " + arg(m->args[0], KT) + ", " + where + ")", VT);
	if (n == "clear") return Em{"(" + o + ".clear(), 0)", K::N};
	unsup("ordered_map method " + n, m->line, m->col);
}

} // namespace ysemit
