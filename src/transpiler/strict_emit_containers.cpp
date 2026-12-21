// Strict native backend: the native container types (D187, docs/native-types.md): stack_array[T, N] as ys::SA<T, N> (include/ylang/strict_native_rt.hpp).
// A stack_array has the kind of the plain list of its element type (LI / LF / LB / LX), so the index, store, for, length, print and compare code of lists works on it;
// only its C++ type (cppT), its literal forms and its few methods are written here.
#include "strict_emit_internal.hpp"

namespace ysemit {

// the C++ element type of a stack_array / span of element type `el`
std::string nativeElemCpp(TypeP el) {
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
	unsup("native container " + t->str(), 0, 0);
}

// `[a, b, c]` where a stack_array is wanted: the array is built in place from the elements
Em Emitter::stackLit(ListExpr *l) {
	TypeP t = l->sty;
	TypeP et = t->args[0];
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
	K lk = kindOf(tList(et));
	auto *lit = static_cast<ListExpr *>(b->left);
	Expr *x = lit->elements[0];
	Sink sk{"ys::S_ELEM", "", b->line, b->col};
	if (lk == K::LI && ex(x).big && !safeInt(x)) unsup("[v] * N of an int expression that can overflow", x->line, x->col);
	std::string v = lk == K::LX ? convE(x, K::FX, sk, et) : convE(x, elemOf(lk), sk);
	if (lk == K::LB) v = "(ys::B8)(" + v + ")";
	return Em{"ys::sa_rep<" + nativeElemCpp(et) + ", " + std::to_string(nativeSize(t)) + ">(" + v + ")", lk, false, t};
}

// the methods of a stack_array (fill, reverse, sort, swap, to_list, copy); the checker resolved them with owner "stack_array"
Em Emitter::containerMethod(MethodCallExpr *m) {
	TypeP rt = m->object->sty;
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
		return Em{"\001 " + o + ".fill(" + nativeElemCpp(et) + "(" + v + ")); (" + o + "); })", lk, false, rt};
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

} // namespace ysemit
