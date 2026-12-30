#pragma once
#include "ylang/strict_rt_fixed.hpp"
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
V vm_index(const V &base, const V &idx, int line, int col);									 // base[i]: a uint8 (as a V)
V vm_slice(const V &base, const V &lo, const V &hi, const V &step, int line, int col); // base[lo:hi:step]; None for a missing part
bool vm_ord(int mode, const V &a, const V &b);													 // < <= > >= on two bytes (0 1 2 3)
bool vm_streq(const V &a, const V &b);																 // ===
// a typed `bytes` value: the VM's BytesObject in a ys::V whose C++ copy is a new object (a bind copies, `@` is a C++ reference), as ys::Vec does for vectors
V enforce_spec(const V &v, const char *spec, int line, int col); // a value stored into a place of a union type written as `spec`: the VM's enforceType
V wide_store(const V &v, std::initializer_list<int> alts); // a value stored into a `T | bigint` place (alts: the fixed kinds in order, -1 = bigint)
V bytes_dup(const V &v);
struct Bytes {
	V v;
	Bytes() {}
	Bytes(V x) : v(std::move(x)) {}
	Bytes(const Bytes &o) : v(bytes_dup(o.v)) {}
	Bytes(Bytes &&o) noexcept : v(std::move(o.v)) {}
	Bytes &operator=(const Bytes &o) { if (this != &o) v = bytes_dup(o.v); return *this; }
	Bytes &operator=(Bytes &&o) noexcept { if (this != &o) v = o.v; return *this; }
	operator const V &() const { return v; }
};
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
