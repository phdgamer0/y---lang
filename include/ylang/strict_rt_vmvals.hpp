#pragma once
#include "msvc_compat.hpp" // the GCC builtins used below
#include "ylang/strict_rt_fixed.hpp"
#include "ylang/bytes_kit.hpp"
namespace ys {
template <class T, class = std::enable_if_t<fx::is_lx<T>>> inline V vof(const std::vector<T> &x) { V r = V::newlist(); for (auto &e : x) V::push(r, fx::to_v<fx::base_t<T>>((fx::base_t<T>)e)); return r; }
template <class T, class = std::enable_if_t<fx::is_lx<T>>> inline void read_back(const V &v, std::vector<T> &dst) {
	size_t n = V::len(v);
	std::vector<T> r;
	r.reserve(n);
	for (size_t i = 0; i < n; i++) r.push_back((T)fx::from_v<fx::base_t<T>>(V::at(v, i)));
	dst = std::move(r);
}
template <class T, class = std::enable_if_t<fx::is_lx<T>>, class = void> inline void read_back(const V &v, T &dst) { dst = (T)fx::from_v<fx::base_t<T>>(v); }
inline void read_back(const V &v, uint8_t &dst) { dst = fx::from_v<uint8_t>(v); } // (the list element of a uint8 is a type of its own)
V binop(int tok, const V &a, const V &b, int line, int col);
// `bytes` (docs/bytes-type.md): the VM's own BytesObject held as a ys::V; only operations that never change it are emitted (a program that changes one is refused)
void vm_store(const V &base, const V &idx, const V &val, int line, int col); // base[i] = val on a list or dict that a library object holds
V vm_index(const V &base, const V &idx, int line, int col);									 // base[i]: a uint8 (as a V)
V vm_slice(const V &base, const V &lo, const V &hi, const V &step, int line, int col); // base[lo:hi:step]; None for a missing part
bool vm_ord(int mode, const V &a, const V &b);													 // < <= > >= on two bytes (0 1 2 3)
bool vm_streq(const V &a, const V &b);																 // ===
// a typed `bytes` value: the VM's BytesObject in a ys::V whose C++ copy is a new object (a bind copies, `@` is a C++ reference), as ys::Vec does for vectors
V enforce_spec(const V &v, const char *spec, int line, int col); // a value stored into a place of a union type written as `spec`: the VM's enforceType
V wide_store(const V &v, std::initializer_list<int> alts); // a value stored into a `T | bigint` place (alts: the fixed kinds in order, -1 = bigint)
V bytes_dup(const V &v);
std::vector<uint8_t> *bytes_vp(const V &v);						 // the std::vector inside the VM's BytesObject of v (nullptr when v is no bytes)
V bytes_make(std::vector<uint8_t> &&d, std::vector<uint8_t> *&dp); // a new BytesObject that owns d (dp: its vector)
V bytes_dup2(const V &v, std::vector<uint8_t> *&dp);					 // a copy of the object of v
[[noreturn]] void bytes_fail_at(const V &b, int64_t i, int line, int col);	// b[i] is outside: the VM's own IndexError (or the error of a bytes that is not one)
[[noreturn]] void bytes_fail_put(V &b, int64_t i, int64_t x, int line, int col); // b[i] = x is refused: the VM's own IndexError / OverflowError
[[noreturn]] void bytes_fail_push(V &b, int64_t x, int line, int col);			 // b.append(x) is refused
[[noreturn]] void bytes_fail_null(const V &b);											 // a bytes that was never made
// A typed `bytes` is the VM's BytesObject (held as a ys::V: sharing, the copy on a bind and the VM's own operations stay as they are) with a pointer to the std::vector inside it, so that the
// hot operations (an element, the length, a loop, an append) are plain C++. The pointer is the object's own vector: it does not move while the V holds the object, and every assignment of
// a Bytes refreshes it (the VM's operations change the vector in place and never replace the object of a V).
struct Bytes {
	std::vector<uint8_t> *d = nullptr; // (declared first: the constructors below set it while v is made)
	V v;
	Bytes() {}
	Bytes(V x) : v(std::move(x)) { d = bytes_vp(v); }
	Bytes(std::vector<uint8_t> &&x) : v(bytes_make(std::move(x), d)) {}
	Bytes(const Bytes &o) : v(bytes_dup2(o.v, d)) {}
	Bytes(Bytes &&o) noexcept : d(o.d), v(std::move(o.v)) { o.d = nullptr; }
	Bytes &operator=(const Bytes &o) { if (this != &o) v = bytes_dup2(o.v, d); return *this; }
	Bytes &operator=(Bytes &&o) noexcept { std::swap(v.p, o.v.p); std::swap(d, o.d); return *this; }
	operator const V &() const { return v; }
	std::vector<uint8_t> &vec() const { if (__builtin_expect(!d, 0)) bytes_fail_null(v); return *d; }
	size_t size() const { return vec().size(); }
};
inline int64_t blen(const Bytes &b) { return (int64_t)b.vec().size(); }
inline Bytes bdup(const Bytes &b) { return b; } // `$b`
// b[i]: a negative index counts from the end; an index outside raises the VM's IndexError
inline uint8_t at(const Bytes &b, int64_t i, int line, int col) {
	const std::vector<uint8_t> &d = b.vec();
	if (__builtin_expect((uint64_t)i >= (uint64_t)d.size(), 0)) {
		const int64_t k = i < 0 ? i + (int64_t)d.size() : i;
		if ((uint64_t)k >= (uint64_t)d.size()) bytes_fail_at(b.v, i, line, col);
		return d[(size_t)k];
	}
	return d[(size_t)i];
}
inline uint8_t atu(const Bytes &b, int64_t i) { return (*b.d)[(size_t)i]; }
inline bool rg_fit(int64_t, const Bytes &b, Rg a) { return a.st == 1 || (b.d && rg_in(a, b.d->size())); } // every index of the interval is inside
template <class F> inline uint8_t at(const Bytes &b, const Later<F> &i, int line, int col) { return at(b, i.f(), line, col); }
template <class F> inline uint8_t atu(const Bytes &b, const Later<F> &i) { return atu(b, i.f()); }
// b[i] = x (x is any int: outside 0..255 the VM's OverflowError)
inline void bput(Bytes &b, int64_t i, int64_t x, int line, int col) {
	std::vector<uint8_t> &d = b.vec();
	const int64_t j = i < 0 ? i + (int64_t)d.size() : i;
	if (__builtin_expect((uint64_t)j >= (uint64_t)d.size() || (uint64_t)x > 255, 0)) bytes_fail_put(b.v, i, x, line, col);
	d[(size_t)j] = (uint8_t)x;
}
inline void bpush(Bytes &b, int64_t x, int line, int col) {
	if (__builtin_expect((uint64_t)x > 255, 0)) bytes_fail_push(b.v, x, line, col);
	b.vec().push_back((uint8_t)x);
}
inline uint8_t bpop(Bytes &b, int line, int col) { // b.pop(): an empty bytes is the VM's EmptyContainerError
	std::vector<uint8_t> &d = b.vec();
	if (__builtin_expect(d.empty(), 0)) { (void)call_method(b.v, "pop", {}, line, col); __builtin_unreachable(); }
	const uint8_t x = d.back();
	d.pop_back();
	return x;
}
inline void bclear(Bytes &b) { b.vec().clear(); }
inline void bextend(Bytes &b, const Bytes &o) { // b.extend(o) (o may be b)
	std::vector<uint8_t> &d = b.vec();
	const std::vector<uint8_t> &s = o.vec();
	if (&d == &s) { const std::vector<uint8_t> c(s); d.insert(d.end(), c.begin(), c.end()); }
	else d.insert(d.end(), s.begin(), s.end());
}
inline void bextend_str(Bytes &b, const std::string &s) { // b.extend(bytes(s))
	std::vector<uint8_t> &d = b.vec();
	const uint8_t *p = reinterpret_cast<const uint8_t *>(s.data());
	d.insert(d.end(), p, p + s.size());
}
inline Bytes bytes_pslice(const Bytes &b, bool ha, I a, bool hb, I e, bool hc, I c, int line, int col);
inline void bextend_slice(Bytes &b, const Bytes &o, bool ha, I a, bool hb, I e, bool hc, I c, int line, int col) { // b.extend(o[a:e:c]) (o may be b)
	std::vector<uint8_t> &d = b.vec();
	const std::vector<uint8_t> &s = o.vec();
	if (&d == &s || (hc && !(c.b == nullptr && c.v == 1))) return bextend(b, bytes_pslice(o, ha, a, hb, e, hc, c, line, col));
	const SliceRun p = slice_idx(s.size(), ha, a, hb, e, hc, c, line, col);
	if (p.count) d.insert(d.end(), s.begin() + p.at, s.begin() + p.at + (int64_t)p.count);
}
inline void bextend_ints(Bytes &b, const std::vector<i64> &x, int line, int col) { // the whole source is checked before anything changes: else the VM's error
	for (i64 e : x) if (__builtin_expect((uint64_t)e > 255, 0)) { (void)call_method(b.v, "extend", {V::of(x)}, line, col); __builtin_unreachable(); }
	std::vector<uint8_t> &d = b.vec();
	d.reserve(d.size() + x.size());
	for (i64 e : x) d.push_back((uint8_t)e);
}
template <class T> inline void bextend_u8(Bytes &b, const std::vector<T> &x) { std::vector<uint8_t> &d = b.vec(); d.insert(d.end(), x.begin(), x.end()); }
inline Bytes bytes_n(int64_t n, int line, int col) { // bytes(n)
	if (__builtin_expect(n < 0 || n > 500000000, 0)) return Bytes(call_func("bytes", {V::of(n)}, line, col));
	return Bytes(std::vector<uint8_t>((size_t)n, 0));
}
inline Bytes bytes_str(const std::string &s) { return Bytes(std::vector<uint8_t>(s.begin(), s.end())); }
inline Bytes bytes_ints(const std::vector<i64> &x, int line, int col) { // bytes(list[int]): the first element outside 0..255 is the VM's OverflowError
	std::vector<uint8_t> r(x.size());
	for (size_t i = 0; i < x.size(); i++) {
		if (__builtin_expect((uint64_t)x[i] > 255, 0)) return Bytes(call_func("bytes", {V::of(x)}, line, col));
		r[i] = (uint8_t)x[i];
	}
	return Bytes(std::move(r));
}
template <class T> inline Bytes bytes_u8(const std::vector<T> &x) { return Bytes(std::vector<uint8_t>(x.begin(), x.end())); } // bytes(list[uint8])
inline std::vector<i64> bytes_to_ints(const Bytes &b) { const std::vector<uint8_t> &d = b.vec(); return std::vector<i64>(d.begin(), d.end()); }
inline std::vector<fx::U8> bytes_to_u8(const Bytes &b) { const std::vector<uint8_t> &d = b.vec(); return std::vector<fx::U8>(d.begin(), d.end()); }
inline Bytes bytes_pslice(const Bytes &b, bool ha, I a, bool hb, I e, bool hc, I c, int line, int col) { // b[a:e:c]: the VM's slice indices (a BigInt bound is clamped, a zero step is its ValueError)
	const std::vector<uint8_t> &d = b.vec();
	const SliceRun p = slice_idx(d.size(), ha, a, hb, e, hc, c, line, col);
	if (p.step == 1) return p.count ? Bytes(std::vector<uint8_t>(d.begin() + p.at, d.begin() + p.at + (int64_t)p.count)) : Bytes(std::vector<uint8_t>());
	std::vector<uint8_t> r(p.count);
	for (size_t k = 0; k < p.count; k++) r[k] = d[(size_t)(p.at + (int64_t)k * p.step)];
	return Bytes(std::move(r));
}
inline bool beq(const Bytes &a, const Bytes &b) { return a.vec() == b.vec(); }
inline int bcmp(const Bytes &a, const Bytes &b) { const auto &x = a.vec(), &y = b.vec(); return x < y ? -1 : y < x ? 1 : 0; }
inline Bytes bcat(const Bytes &a, const Bytes &b) {
	const auto &x = a.vec(), &y = b.vec();
	std::vector<uint8_t> r;
	r.reserve(x.size() + y.size());
	r.insert(r.end(), x.begin(), x.end());
	r.insert(r.end(), y.begin(), y.end());
	return Bytes(std::move(r));
}
inline bool bhas(const Bytes &b, int64_t x) { const auto &d = b.vec(); return (uint64_t)x <= 255 && std::find(d.begin(), d.end(), (uint8_t)x) != d.end(); } // x is in b (a byte)
inline bool bhas_b(const Bytes &b, const Bytes &x) { const auto &d = b.vec(), &n = x.vec(); return std::search(d.begin(), d.end(), n.begin(), n.end()) != d.end(); }
inline int64_t bfind(const Bytes &b, const Bytes &x) { const auto &h = b.vec(), &n = x.vec(); auto it = std::search(h.begin(), h.end(), n.begin(), n.end()); return it == h.end() && !n.empty() ? -1 : (int64_t)(it - h.begin()); }
inline int64_t bfind_i(const Bytes &b, int64_t x, int line, int col) { // a byte outside 0..255 is the VM's OverflowError
	if (__builtin_expect((uint64_t)x > 255, 0)) { V t = b.v; (void)call_method(t, "find", {V::of(x)}, line, col); __builtin_unreachable(); }
	const auto &d = b.vec();
	auto it = std::find(d.begin(), d.end(), (uint8_t)x);
	return it == d.end() ? -1 : (int64_t)(it - d.begin());
}
inline int64_t bcount(const Bytes &b, const Bytes &x) {
	const auto &d = b.vec(), &n = x.vec();
	if (n.empty()) return (int64_t)d.size() + 1;
	int64_t cnt = 0;
	auto it = d.begin();
	while ((it = std::search(it, d.end(), n.begin(), n.end())) != d.end()) { cnt++; it += (std::ptrdiff_t)n.size(); }
	return cnt;
}
inline std::string bytes_hex(const Bytes &b) { return bytesHex(b.vec()); }
inline std::string bytes_to_str(const Bytes &b, int line, int col) { // the VM's text for a byte that is not UTF-8
	const auto &d = b.vec();
	const long long bad = bytesBadUtf8(d);
	if (bad >= 0) raise("ValueError", "bytes.to_str(): invalid UTF-8 at byte " + std::to_string(bad), line, col);
	return std::string(d.begin(), d.end());
}
void bytes_store(V &b, const V &idx, const V &val, int line, int col);					  // `b[i] = v` (the VM's checks and errors)
void bytes_slice_store(V &b, const V &lo, const V &hi, const V &step, const V &val, int line, int col); // `b[a:b] = x`
bool bytes_has(const V &x, const V &b);																			  // `x is in b`
int64_t bytes_len(const V &b);
V bytes_at(const V &b, int64_t i); // element i (in range) as a uint8 V
bool bytes_truthy(const V &b);
// LT3: a vector value (the VM's own VectorObject, held as a ys::V). A bind copies the object, as the VM's `let` / parameter / assignment do: the C++ copy of a Vec is a new VectorObject
V vec_dup(const V &v);
struct Vec {
	V v;
	Vec() {}
	explicit Vec(V x) : v(std::move(x)) {}
	Vec(const Vec &o) : v(vec_dup(o.v)) {}
	Vec(Vec &&o) noexcept : v(std::move(o.v)) {}
	Vec &operator=(const Vec &o) { if (this != &o) v = vec_dup(o.v); return *this; }
	Vec &operator=(Vec &&o) noexcept { if (this != &o) v = o.v; return *this; }
};
Vec vec_new(const std::vector<V> &elems);
V xfer_v(const V &x); // N10: a VM value leaves its task: the VM's transferOut (a copy; TransferError for what cannot cross, e.g. a FileStream), src/strict_rt.cpp
inline V deep(const V &x, DMemo &m) { return m.xf ? xfer_v(x) : x; }
inline Bytes deep(const Bytes &x, DMemo &m) { return m.xf ? Bytes(xfer_v(x.v)) : x; }
inline Vec deep(const Vec &x, DMemo &m) { return m.xf ? Vec(xfer_v(x.v)) : x; }

int64_t vec_len(const Vec &v);
V vec_at(const Vec &v, int64_t i, int line, int col);	// `v[i]`: the VM's checks and errors
void vec_set(Vec &v, int64_t i, const V &x, int line, int col); // `v[i] = x`
bool vec_has(const V &x, const Vec &v); // `x is in v`
// LT3: a tuple that holds lists (the VM's TupleObject in a ys::V; the elements are the VM's lists, const unless the tuple came from `$`)
V tl_new(const std::vector<V> &elems, bool isConst);
V tl_deep(const V &t); // `$t`
void tl_sync(const V &t, int64_t i, const V &list); // 8H: the list at index i of t takes the contents of `list` (the variable that the VM shares with the tuple)
V tl_copy(const V &t); // `let u := t`
V tl_at(const V &t, int64_t i, int line, int col); // `t[i]`: an element of a const tuple is const
V tl_call(const V &t, int64_t i, const char *name, std::initializer_list<V> args, int line, int col); // an in-place method of a list element
bool tl_has(const V &x, const V &t); // `x is in t`
bool vec_ord(int mode /*0 < 1 <= 2 > 3 >=*/, const V &a, const V &b, int line, int col); // OP_LT / OP_LTE / OP_GT / OP_GTE on two vectors (the VM orders them by length of the vector)
int64_t vec_geti(const Vec &v, int64_t i, int line, int col); // `v[i]` of an int vector (an element that is not a small int: internal error)
double vec_getf(const Vec &v, int64_t i, int line, int col);
int64_t vec_small(I x, int line, int col); // an int that is stored into a vector must fit 64 bits (vector elements are held as the VM holds them, but read as int64_t)
V vec_vcall(int tok, const V &a, const V &b, int line, int col); // an operator on a vector and a vector / number
void read_back(const V &v, std::string &dst);
void read_back(const V &v, std::vector<i64> &dst);
void read_back(const V &v, std::vector<double> &dst);
void read_back(const V &v, std::vector<B8> &dst);
inline void read_back(const V &v, V &dst) { dst = v; } // D210: a parameter or result of a library class (an Http.Request handed to a handler) stays the VM's own object
// lists of cells (strings and lists as elements) cross the boundary element by element
} // namespace ys
