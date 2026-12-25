// Strict native container types (D187, docs/native-types.md, docs/strict-native-types-design.md): stack_array[T, N], span[T], bitset[N], ordered_map[K, V].
// The checker side: constant sizes, the literal forms, constant-index errors, the method sets, the position rules and the resize-free rule of span.
// A native type is the list / dict type with a tag in SType::name (tStack, tSpan, tBitset, tOrdered in strict_sigs.cpp), so it is a type of its own.
#include "strict_internal.hpp"
#include "strict_walk.hpp"
#include "ylang/fixed_kinds.hpp"
#include <algorithm>

// ---- constants
bool StrictTc::foldInt(Expr *e, long long &out) {
	if (!e)
		return false;
	switch (e->type) {
	case ExprType::NUMBER: {
		auto *n = static_cast<NumberExpr *>(e);
		if (n->isFloat || n->val != (double)(long long)n->val || n->val > 9.0e15 || n->val < -9.0e15)
			return false;
		out = (long long)n->val;
		return true;
	}
	case ExprType::VAR: {
		const std::string &n = static_cast<VarExpr *>(e)->name;
		if (VarInfo *vi = lookup(n)) { // the nearest declaration of the name decides, a parameter or loop variable too
			out = vi->intVal;
			return vi->hasInt;
		}
		auto it = constInts.find(n);
		if (it == constInts.end())
			return false;
		out = it->second;
		return true;
	}
	case ExprType::BINARY: {
		auto *b = static_cast<BinExpr *>(e);
		long long l = 0, r = 0;
		if (!b->left || !b->right || !foldInt(b->left, l) || !foldInt(b->right, r))
			return false;
		switch (b->op) {
		case TokenType::PLUS: out = l + r; return true;
		case TokenType::MINUS: out = l - r; return true;
		case TokenType::STAR:
			if (l != 0 && (r > 4000000000000LL / (l < 0 ? -l : l) || r < -4000000000000LL / (l < 0 ? -l : l)))
				return false;
			out = l * r;
			return true;
		case TokenType::FLOOR_DIV:
			if (r == 0)
				return false;
			out = l / r - ((l % r != 0 && ((l < 0) != (r < 0))) ? 1 : 0);
			return true;
		case TokenType::MOD:
			if (r == 0)
				return false;
			out = ((l % r) + r) % r;
			return true;
		default: return false;
		}
	}
	default: return false;
	}
}

static long long elemBytes(TypeP t) {
	if (t->k == TK::Fixed)
		return std::max(1, fwBits(fwFromName(t->name)) / 8);
	if (t->k == TK::Bool)
		return 1;
	return 8;
}

long long nativeBytes(TypeP t) {
	if (isBitset(t))
		return (nativeSize(t) + 7) / 8;
	if (isStackArray(t))
		return nativeSize(t) * nativeBytes(t->args[0]);
	return elemBytes(t);
}

// a row (a stack_array) put into a matrix by a variable, a field, an element or a call is a copy: the VM would put the very list there
void StrictTc::matrixCopy(Expr *&x, TypeP want) {
	if (!x || !isStackArray(want) || x->type == ExprType::LIST || x->type == ExprType::OWNERSHIP || (x->type == ExprType::BINARY && static_cast<BinExpr *>(x)->op == TokenType::STAR && static_cast<BinExpr *>(x)->left && static_cast<BinExpr *>(x)->left->type == ExprType::LIST))
		return;
	auto *o = new OwnershipExpr(CopyMode::DEEP, x);
	o->line = x->line;
	o->col = x->col;
	o->sty = x->sty;
	x = o;
}

// ---- the types
TypeP StrictTc::nativeSpec(const TypeSpec *s, int line, int col, const std::string &what) {
	const std::string &kind = s->nativeKind;
	if (kind == "span" && !allowSpan) {
		err("span-position", "a span[T] is only a parameter type: it is a view that cannot outlive the call", line, col, kind, "in the type of " + what)
			.helps.push_back("write it as a parameter: `define function f(@const xs: span[int]) -> int`; a local copy is a list[T] or a stack_array[T, N]");
		return tInvalid();
	}
	auto elemOk = [&](TypeP e) {
		return e->k == TK::Int || e->k == TK::Float || e->k == TK::Bool || (e->k == TK::Fixed && e->name != "ptr") || (kind == "stack_array" && isStackArray(e)); // a matrix: a stack_array of stack_arrays (D191)
	};
	long long n = 0;
	if (kind == "stack_array" || kind == "bitset") {
		if (!foldInt(s->sizeExpr, n) || n < 1) {
			err("native-size", "the size of " + kind + " must be a constant integer >= 1 (a literal, or a `let const` name, with + - * // %)", line, col, kind, "in the type of " + what)
				.helps.push_back("C++ needs the size in the type (`std::array<T, N>`): `let const N: int = 4` then `stack_array[int, N]`; for a size known only at run time use `list[T]`");
			return tInvalid();
		}
		if (n > (kind == "bitset" ? 134217728LL : 2097152LL)) {
			err("native-too-big", kind + "[" + std::to_string(n) + "] is too big: the limit is 16 MiB (use list[T])", line, col, kind, "in the type of " + what);
			return tInvalid();
		}
	}
	if (kind == "bitset")
		return tBitset(n);
	if (kind == "stack_array" || kind == "span") {
		TypeP e = resolveSpec(s->args[0].get(), ValueType::NOTYPE, false, line, col, what);
		if (e->k == TK::Invalid)
			return e;
		if (!elemOk(e)) {
			err("native-element", kind + " holds numbers and bool (int, float, bool, int8 ... uint64, float32, float64)" + (kind == "stack_array" ? " or another stack_array (a matrix)" : "") + ", not " + e->str(), line, col, kind, "in the type of " + what)
				.helps.push_back("the elements are plain data stored inline; for strings, objects or collections use list[T]");
			return tInvalid();
		}
		if (kind == "span")
			return tSpan(e);
		if (n * nativeBytes(e) > 16LL * 1024 * 1024) {
			err("native-too-big", "stack_array[" + e->str() + ", " + std::to_string(n) + "] is " + std::to_string(n * nativeBytes(e)) + " bytes: the limit is 16 MiB (use list[T])", line, col, kind, "in the type of " + what);
			return tInvalid();
		}
		return tStack(e, n);
	}
	// ordered_map
	TypeP k = resolveSpec(s->typeArgs[0].get(), ValueType::NOTYPE, false, line, col, what);
	TypeP v = resolveSpec(s->typeArgs[1].get(), ValueType::NOTYPE, false, line, col, what);
	if (k->k == TK::Invalid || v->k == TK::Invalid)
		return tInvalid();
	if (!(k->k == TK::Int || k->k == TK::Str || k->k == TK::Float)) {
		err("native-key", "an ordered_map key needs a total order: int, float or str, not " + k->str(), line, col, kind, "in the type of " + what)
			.helps.push_back(k->k == TK::Tuple ? "tuples compare by their first element only, so two different tuples can be equal keys; use dict[tuple, V] (it hashes) or a str key" : "use dict[K, V] for other key types");
		return tInvalid();
	}
	if (!(v->k == TK::Int || v->k == TK::Float || v->k == TK::Bool || v->k == TK::Str)) {
		err("native-element", "ordered_map holds int, float, bool or str values (version 1), not " + v->str(), line, col, kind, "in the type of " + what)
			.helps.push_back("a value that is a list, dict or object needs the cell rules of dict: use dict[K, V] or Collections.OrderedMap[K, V]");
		return tInvalid();
	}
	return tOrdered(k, v);
}

// ---- literals
TypeP StrictTc::stackLiteral(ListExpr *e, TypeP expected) {
	TypeP want = expected->args[0];
	long long n = nativeSize(expected);
	if ((long long)e->elements.size() != n)
		err("native-size-mismatch", "this list has " + std::to_string(e->elements.size()) + " element" + (e->elements.size() == 1 ? "" : "s") + ", " + expected->str() + " holds exactly " + std::to_string(n), e->line, e->col, "", "wrong length")
			.helps.push_back("a stack_array has a fixed size: write " + std::to_string(n) + " elements, or `[v] * " + std::to_string(n) + "`");
	for (auto *&x : e->elements) {
		TypeP t = expr(x, want);
		if (t->k != TK::Invalid && !strictAssignable(t, want))
			mismatch("put this in a " + expected->str(), t, want, x);
		matrixCopy(x, want);
	}
	return expected;
}

// `[v] * N` with N the size of the wanted stack_array
TypeP StrictTc::stackRepeat(BinExpr *b, TypeP expected) {
	TypeP want = expected->args[0];
	auto *lit = static_cast<ListExpr *>(b->left);
	for (auto *x : lit->elements) {
		TypeP t = expr(x, want);
		if (t->k != TK::Invalid && !strictAssignable(t, want))
			mismatch("put this in a " + expected->str(), t, want, x);
	}
	b->rowRepeat = isStackArray(want); // a matrix: the VM copies the row N times (`[row] * N` would put the one list N times)
	b->left->sty = tList(want);
	TypeP rt = expr(b->right);
	long long n = 0;
	if (!foldInt(b->right, n)) {
		if (rt->k != TK::Invalid)
			err("native-size", "the repeat count of a stack_array literal must be a constant integer", b->right->line, b->right->col, "", "not constant")
				.helps.push_back("`[0] * " + std::to_string(nativeSize(expected)) + "`; for a count known at run time use list[T]");
	} else if (n != nativeSize(expected))
		err("native-size-mismatch", "`[v] * " + std::to_string(n) + "` has " + std::to_string(n) + " elements, " + expected->str() + " holds exactly " + std::to_string(nativeSize(expected)), b->line, b->col, "", "wrong length");
	return expected;
}

// ---- index and methods
void StrictTc::stackIndexCheck(IndexExpr *e, TypeP base) {
	long long n = isStackArray(base) || isBitset(base) ? nativeSize(base) : 0, v = 0;
	if (n < 1)
		return;
	Expr *ix = e->index;
	bool neg = false;
	if (ix->type == ExprType::BINARY && static_cast<BinExpr *>(ix)->unary && static_cast<BinExpr *>(ix)->op == TokenType::MINUS) {
		neg = true;
		ix = static_cast<BinExpr *>(ix)->right;
	}
	if (!foldInt(ix, v))
		return;
	if (neg)
		v = -v;
	if (v < -n || v >= n)
		err("native-index", "the index " + std::to_string(v) + " is outside " + base->str() + " (0 .. " + std::to_string(n - 1) + "): it would always raise IndexError", e->index->line, e->index->col, "", "out of range");
}

TypeP StrictTc::stackMethod(MethodCallExpr *m, TypeP recv) {
	const std::string &name = m->method;
	TypeP el = recv->args[0];
	auto resolve = [&] { m->res = newRes(Resolved::BuiltinMethod, name, "stack_array"); };
	auto noArgs = [&](size_t n) {
		if (m->args.size() != n) {
			for (auto *a : m->args) expr(a);
			err("bad-call", "'" + name + "' of a stack_array takes " + std::to_string(n) + " argument" + (n == 1 ? "" : "s") + ", not " + std::to_string(m->args.size()), m->line, m->col, name, "wrong number of arguments");
			return false;
		}
		return true;
	};
	auto mut = [&] {
		std::string cw;
		if (isConstTarget(m->object, &cw, true))
			err("const-write", "'" + name + "' changes its receiver, which is const (ConstError at run time)", m->line, m->col, name, "const");
	};
	if (name == "fill") {
		if (!noArgs(1)) return tInvalid();
		TypeP t = expr(m->args[0], el);
		if (t->k != TK::Invalid && !strictAssignable(t, el))
			mismatch("fill a " + recv->str() + " with this", t, el, m->args[0]);
		mut();
		resolve();
		return recv;
	}
	if (name == "reverse" || name == "sort") {
		if (!noArgs(0)) return tInvalid();
		mut();
		resolve();
		return recv;
	}
	if (name == "swap") {
		if (!noArgs(2)) return tInvalid();
		for (auto *a : m->args) {
			TypeP t = expr(a, tInt());
			if (t->k != TK::Invalid && strictEnumUnder(t)->k != TK::Int)
				mismatch("use as an index", t, tInt(), a);
		}
		mut();
		resolve();
		return recv;
	}
	if (name == "to_list" || name == "copy") {
		if (!noArgs(0)) return tInvalid();
		resolve();
		return name == "copy" ? recv : tList(el);
	}
	for (auto *a : m->args) expr(a);
	static const char *resizing[] = {"append", "pop", "insert", "extend", "clear", "remove", "resize", "reserve", "remove_all", "remove_if", "retain", "dedup", "unique", "compact", "insert_sorted", "repeat", "intersperse", "interleave"};
	for (auto *r : resizing)
		if (name == r) {
			err("native-operation", "a stack_array has a fixed size: it has no '" + name + "'", m->line, m->col, name, "fixed size")
				.helps.push_back("use list[T] for a container that grows, or `a.to_list()` for a copy as a list");
			return tInvalid();
		}
	err("native-operation", "a stack_array has the methods fill, reverse, sort, swap, to_list and copy; '" + name + "' is not one of them", m->line, m->col, name, "no such method")
		.helps.push_back("for the other list methods use `a.to_list()` (a copy) first");
	return tInvalid();
}

// ---- bitset: methods
TypeP StrictTc::bitsetMethod(MethodCallExpr *m, TypeP recv) {
	const std::string &name = m->method;
	long long n = nativeSize(recv);
	auto resolve = [&] { m->res = newRes(Resolved::BuiltinMethod, name, "bitset"); };
	auto args = [&](size_t want) {
		if (m->args.size() != want) {
			for (auto *a : m->args) expr(a);
			err("bad-call", "'" + name + "' of a bitset takes " + std::to_string(want) + " argument" + (want == 1 ? "" : "s") + ", not " + std::to_string(m->args.size()), m->line, m->col, name, "wrong number of arguments");
			return false;
		}
		return true;
	};
	auto idxArg = [&](Expr *a) {
		TypeP t = expr(a, tInt());
		if (t->k != TK::Invalid && strictEnumUnder(t)->k != TK::Int)
			mismatch("use as a bit index", t, tInt(), a);
		long long v;
		if (foldInt(a, v) && (v < -n || v >= n))
			err("native-index", "the bit index " + std::to_string(v) + " is outside " + recv->str() + " (0 .. " + std::to_string(n - 1) + "; negative counts from the end): it would always raise IndexError", a->line, a->col, "", "out of range");
	};
	auto mut = [&] {
		std::string cw;
		if (isConstTarget(m->object, &cw, true))
			err("const-write", "'" + name + "' changes its receiver, which is const (ConstError at run time)", m->line, m->col, name, "const");
	};
	if (name == "set" || name == "reset" || name == "flip") {
		if (!args(1)) return tInvalid();
		idxArg(m->args[0]);
		mut();
		resolve();
		return recv;
	}
	if (name == "flip_all") {
		if (!args(0)) return tInvalid();
		mut();
		resolve();
		return recv;
	}
	if (name == "count") {
		if (!args(0)) return tInvalid();
		resolve();
		return tInt();
	}
	if (name == "any" || name == "all" || name == "none") {
		if (!args(0)) return tInvalid();
		resolve();
		return tBool();
	}
	if (name == "copy") {
		if (!args(0)) return tInvalid();
		resolve();
		return recv;
	}
	if (name == "from_uint64") { // `bitset[N].from_uint64(x)`: the value of x as the bits
		if (!args(1)) return tInvalid();
		auto *ctor = m->object->type == ExprType::CALL ? static_cast<CallExpr *>(m->object) : nullptr;
		if (!ctor || !ctor->nativeSpec) { // on a variable the VM's library method would change it in place, the native one makes a new value: only the constructor form exists
			for (auto *a : m->args) expr(a);
			err("native-operation", "from_uint64 builds a new bitset: write `bitset[" + std::to_string(n) + "].from_uint64(x)`, it is not a method of a variable", m->line, m->col, name, "constructor only");
			return tInvalid();
		}
		TypeP u = tFixed("uint64");
		TypeP t = expr(m->args[0], u);
		if (t->k != TK::Invalid && !strictAssignable(t, u))
			mismatch("load into a " + recv->str(), t, u, m->args[0]);
		mut();
		resolve();
		return recv;
	}
	if (name == "to_uint64") {
		if (!args(0)) return tInvalid();
		if (n > 64)
			err("native-operation", "to_uint64 needs a bitset of at most 64 bits, this is " + recv->str(), m->line, m->col, name, "too wide");
		resolve();
		return tFixed("uint64");
	}
	for (auto *a : m->args) expr(a);
	err("native-operation", "a bitset has the methods set, reset, flip, flip_all, count, any, all, none, copy, to_uint64 and from_uint64; '" + name + "' is not one of them", m->line, m->col, name, "no such method");
	return tInvalid();
}

// ---- ordered_map: methods
TypeP StrictTc::orderedMethod(MethodCallExpr *m, TypeP recv) {
	const std::string &name = m->method;
	TypeP K = recv->args[0], V = recv->args[1];
	auto resolve = [&] { m->res = newRes(Resolved::BuiltinMethod, name, "ordered_map"); };
	auto args = [&](size_t want) {
		if (m->args.size() != want) {
			for (auto *a : m->args) expr(a);
			err("bad-call", "'" + name + "' of an ordered_map takes " + std::to_string(want) + " argument" + (want == 1 ? "" : "s") + ", not " + std::to_string(m->args.size()), m->line, m->col, name, "wrong number of arguments");
			return false;
		}
		return true;
	};
	auto typed = [&](Expr *a, TypeP want, const char *what) {
		TypeP t = expr(a, want);
		if (t->k != TK::Invalid && !strictAssignable(t, want))
			mismatch(what, t, want, a);
	};
	auto mut = [&] {
		std::string cw;
		if (isConstTarget(m->object, &cw, true))
			err("const-write", "'" + name + "' changes its receiver, which is const (ConstError at run time)", m->line, m->col, name, "const");
	};
	TypeP pairT = tTuple({K, V});
	if (name == "get") {
		if (!args(2)) return tInvalid();
		typed(m->args[0], K, "look up this key in the map");
		typed(m->args[1], V, "use as the default");
		resolve();
		return V;
	}
	if (name == "first_key" || name == "last_key") {
		if (!args(0)) return tInvalid();
		resolve();
		return K;
	}
	if (name == "keys") {
		if (!args(0)) return tInvalid();
		resolve();
		return tList(K);
	}
	if (name == "values") {
		if (!args(0)) return tInvalid();
		resolve();
		return tList(V);
	}
	if (name == "items") {
		if (!args(0)) return tInvalid();
		resolve();
		return tList(pairT);
	}
	if (name == "lower_bound" || name == "upper_bound" || name == "lower_or_none" || name == "upper_or_none") { // (the renamed forms: a second check of the same tree)
		if (!args(1)) return tInvalid();
		typed(m->args[0], K, "look up this key in the map");
		resolve();
		m->method = name[0] == 'l' ? "lower_or_none" : "upper_or_none"; // the VM's NativeOrderedMap answers None where the library's lower_bound raises KeyError
		return tOptional(K);
	}
	if (name == "range") {
		if (!args(2)) return tInvalid();
		typed(m->args[0], K, "use as the lower bound");
		typed(m->args[1], K, "use as the upper bound");
		resolve();
		return tList(pairT);
	}
	if (name == "pop_first" || name == "pop_last") {
		if (!args(0)) return tInvalid();
		mut();
		resolve();
		return pairT;
	}
	if (name == "remove") {
		if (!args(1)) return tInvalid();
		typed(m->args[0], K, "remove this key from the map");
		mut();
		resolve();
		return V;
	}
	if (name == "clear") {
		if (!args(0)) return tInvalid();
		mut();
		resolve();
		return tNone();
	}
	if (name == "copy") {
		if (!args(0)) return tInvalid();
		resolve();
		return recv;
	}
	for (auto *a : m->args) expr(a);
	err("native-operation", "an ordered_map has the methods get, keys, values, items, first_key, last_key, lower_bound, upper_bound, range, pop_first, pop_last, remove, clear and copy; '" + name + "' is not one of them", m->line, m->col, name, "no such method");
	return tInvalid();
}

// ---- span: the callee side of the resize-free rule (design 6.4)
// A function with a span parameter must not resize a list it did not create, transitively. The first resizing call found is reported.
static const char *const kResizing[] = {"append", "pop", "insert", "extend", "clear", "remove", "resize", "reserve", "shuffle", "rotate", "unique", "remove_all", "remove_if", "retain", "dedup", "compact", "insert_sorted", "repeat", "intersperse", "interleave", "MaxHeapify", "MinHeapify", "MaxHeapPop", "MinHeapPop", "MaxHeapPush", "MinHeapPush"};
bool strictIsResizingMethod(const std::string &n) {
	for (auto *r : kResizing)
		if (n == r)
			return true;
	return false;
}


// ---- `bitset[N]()` / `ordered_map[K, V]()`: the constructors (the parser made a CallExpr with the written type)
TypeP StrictTc::nativeCtor(CallExpr *c) {
	TypeP t = nativeSpec(c->nativeSpec.get(), c->line, c->col, "this constructor");
	if (c->nativeSpec->nativeKind != "stack_array")
		return t;
	// `stack_array[T, N](xs)` (D191): a copy of a list[T], the length checked at run time (ValueError)
	if (c->args.size() != 1) {
		for (auto *a : c->args) expr(a);
		err("bad-call", "a conversion to a stack_array takes one list", c->line, c->col, "stack_array", "wrong number of arguments");
		return tInvalid();
	}
	if (t->k == TK::Invalid) {
		expr(c->args[0]);
		return t;
	}
	TypeP want = tList(t->args[0]);
	TypeP at = expr(c->args[0], want);
	if (at->k != TK::Invalid && !(at->k == TK::List && !isStackArray(at) && !isSpan(at) && !isBitset(at) && at->args[0] == t->args[0]))
		mismatch("convert to a " + t->str() + " (it takes a " + want->str() + ")", at, want, c->args[0]);
	c->nativeTag = t->str();
	return t;
}

// ---- operators of bitset (`&& || ^^ << >> === !==`) and ordered_map (`k is in m`); nullptr: not ours
TypeP StrictTc::nativeBinary(TokenType op, TypeP L, TypeP R, BinExpr *node) {
	int line = node ? node->line : 0, col = node ? node->col : 0;
	auto refuse = [&](const std::string &why) {
		err("native-operation", why, line, col, "", "not available");
		return tInvalid();
	};
	if (isBitset(L) || isBitset(R)) {
		TypeP B = isBitset(L) ? L : R;
		switch (op) {
		case TokenType::BITWISE_AND: case TokenType::BITWISE_OR: case TokenType::BITWISE_XOR:
		case TokenType::STRICT_EQ: case TokenType::STRICT_NEQ:
			if (L != R) {
				err("native-size-mismatch", "this needs two bitsets of one size, found " + L->str() + " and " + R->str(), line, col, "", "different types");
				return tInvalid();
			}
			return op == TokenType::STRICT_EQ || op == TokenType::STRICT_NEQ ? tBool() : B;
		case TokenType::BITWISE_SHL: case TokenType::BITWISE_SHR:
			if (!isBitset(L) || (R->k != TK::Int && !(R->k == TK::Fixed && !fwIsFloat(fwFromName(R->name)))))
				return refuse("a bitset shifts by an int: `bits << 2`");
			return L;
		default:
			return refuse("a bitset has the operators && || ^^ !! << >> === !== (and the methods set, reset, flip, count, ...), not '" + std::string(opText(op)) + "'");
		}
	}
	if (isOrdered(L) || isOrdered(R)) {
		if (op == TokenType::STRICT_EQ || op == TokenType::STRICT_NEQ) { // D191: the same keys and values
			if (L != R) {
				err("native-operation", "`===` between ordered maps needs one type on both sides, found " + L->str() + " and " + R->str(), line, col, "", "different types");
				return tInvalid();
			}
			return tBool();
		}
		if ((op == TokenType::IS_IN || op == TokenType::IS_NOT_IN) && isOrdered(R)) {
			if (L->k != TK::Invalid && !strictAssignable(L, R->args[0]))
				mismatch("look this key up in a " + R->str(), L, R->args[0], node ? node->left : nullptr);
			return tBool();
		}
		return refuse("an ordered_map has the operations m[k], m[k] = v, `delete m[k]`, `m === n`, `k is in m`, length(m), `for k in m`, `for k, v in m` and its methods; '" + std::string(opText(op)) + "' is not one of them");
	}
	return nullptr;
}
