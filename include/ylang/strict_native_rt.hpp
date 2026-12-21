// Runtime of the strict native container types (D187, docs/native-types.md): stack_array[T, N] is ys::SA<T, N>, a std::array with the list conversions the emitted code relies on.
// Included at the end of strict_rt.hpp.
#pragma once
#ifndef YLANG_STRICT_NATIVE_RT_HPP
#define YLANG_STRICT_NATIVE_RT_HPP
#include "msvc_compat.hpp" // the GCC builtins used below
#include <array>
#include <vector>

namespace ys {

// stack_array[T, N]: inline storage, no heap. It converts to and from std::vector<T> so a library helper written for lists still takes it (a copy; the emitter
// writes the hot operations (index, store, for, length, fill, sort, reverse, swap, ===, copy) directly on the array).
template <class T, size_t N> struct SA : std::array<T, N> {
	using Base = std::array<T, N>;
	constexpr SA() : Base{} {}
	template <class... A, class = std::enable_if_t<(sizeof...(A) == N) && (std::is_convertible_v<A, T> && ...)>> constexpr SA(A... a) : Base{{(T)a...}} {}
	SA(const std::vector<T> &v) : Base{} { std::copy_n(v.begin(), std::min(v.size(), N), this->begin()); } // the checker made the lengths equal
	operator std::vector<T>() const { return std::vector<T>(this->begin(), this->end()); }
};
template <class T, size_t N> inline SA<T, N> sa_rep(const T &v) { SA<T, N> r; r.fill(v); return r; } // `[v] * N`

template <class T, size_t N> inline T &at(SA<T, N> &v, i64 i, int line, int col) { return v[at_idx(i, N, line, col)]; }
template <class T, size_t N> inline const T &at(const SA<T, N> &v, i64 i, int line, int col) { return v[at_idx(i, N, line, col)]; }
template <class T, size_t N> inline T &at(SA<T, N> &v, I i, int line, int col) { return v[at_idx_big(i, N, line, col)]; }
template <class T, size_t N> inline const T &at(const SA<T, N> &v, I i, int line, int col) { return v[at_idx_big(i, N, line, col)]; }
template <class T, size_t N> inline T at(SA<T, N> &&v, i64 i, int line, int col) { return v[at_idx(i, N, line, col)]; }
template <class T, size_t N> inline T at(SA<T, N> &&v, I i, int line, int col) { return v[at_idx_big(i, N, line, col)]; }
template <class T, size_t N> inline T &atu(SA<T, N> &v, i64 i) { return v[(size_t)i]; }
template <class T, size_t N> inline const T &atu(const SA<T, N> &v, i64 i) { return v[(size_t)i]; }
template <class T, size_t N> inline T &at_w(SA<T, N> &v, i64 i, int line, int col) {
	if (__builtin_expect((uint64_t)i >= (uint64_t)N, 0)) {
		if (i < 0) i += (i64)N;
		if ((uint64_t)i >= (uint64_t)N) raise_index_w(line, col);
	}
	return v[(size_t)i];
}
template <class T, size_t N> inline T &at_w(SA<T, N> &v, I i, int line, int col) { if (i.b) { big_free(i.b); raise_index_w(line, col); } return at_w(v, i.v, line, col); }
// span[T]: a view of a list or a stack_array, only ever a parameter; the checker keeps the viewed list from being resized while the call runs
template <class T> struct Span {
	T *p = nullptr;
	size_t n = 0;
	Span(std::vector<T> &v) : p(v.data()), n(v.size()) {}
	Span(const std::vector<T> &v) : p(const_cast<T *>(v.data())), n(v.size()) {} // an @const span: the checker allows no write
	template <size_t N> Span(SA<T, N> &a) : p(a.data()), n(N) {}
	template <size_t N> Span(const SA<T, N> &a) : p(const_cast<T *>(a.data())), n(N) {}
	size_t size() const { return n; }
	T *begin() const { return p; }
	T *end() const { return p + n; }
	T *data() const { return p; }
	T &operator[](size_t i) const { return p[i]; }
	operator std::vector<T>() const { return std::vector<T>(p, p + n); }
};
template <class T> inline T &at(const Span<T> &v, i64 i, int line, int col) { return v.p[at_idx(i, v.n, line, col)]; }
template <class T> inline T &at(const Span<T> &v, I i, int line, int col) { return v.p[at_idx_big(i, v.n, line, col)]; }
template <class T> inline T &atu(const Span<T> &v, i64 i) { return v.p[(size_t)i]; }
template <class T> inline T &at_w(const Span<T> &v, i64 i, int line, int col) {
	if (__builtin_expect((uint64_t)i >= (uint64_t)v.n, 0)) {
		if (i < 0) i += (i64)v.n;
		if ((uint64_t)i >= (uint64_t)v.n) raise_index_w(line, col);
	}
	return v.p[(size_t)i];
}
template <class T> inline T &at_w(const Span<T> &v, I i, int line, int col) { if (i.b) { big_free(i.b); raise_index_w(line, col); } return at_w(v, i.v, line, col); }
namespace fx {
template <class T> inline std::string fmt_list(const Span<T> &v) {
	using B = base_t<T>;
	std::string r = "[";
	for (size_t i = 0; i < v.n; i++) { if (i) r += ", "; r += fmt<B>((B)v[i]); }
	return r + "]";
}
template <class T, size_t N> inline std::string fmt_list(const SA<T, N> &v) {
	using B = base_t<T>;
	std::string r = "[";
	for (size_t i = 0; i < N; i++) { if (i) r += ", "; r += fmt<B>((B)v[i]); }
	return r + "]";
}
} // namespace fx
template <class T, size_t N> inline void sa_swap(SA<T, N> &v, i64 i, i64 j, int line, int col) { std::swap(v[at_idx(i, N, line, col)], v[at_idx(j, N, line, col)]); }

} // namespace ys
#endif
