// The sort of a list with a comparison written in y--: the VM and the native runtime call the same function, so both make the same calls in the same order.
// std::sort and std::stable_sort read past the vector when the comparison is not a strict order (`a <= b`, a coin toss): here every index is bounded.
#ifndef YLANG_STABLE_SORT_HPP
#define YLANG_STABLE_SORT_HPP
#include <algorithm>
#include <cstddef>
#include <utility>
#include <vector>

template <class T, class Less> void stableSort(std::vector<T> &v, Less less) { // a throwing `less` leaves v with moved-from elements: sort a copy
	const std::size_t n = v.size(), RUN = 8;
	for (std::size_t lo = 0; lo < n; lo += RUN)
		for (std::size_t i = lo + 1; i < std::min(lo + RUN, n); i++) {
			T x = std::move(v[i]);
			std::size_t j = i;
			for (; j > lo && less(x, v[j - 1]); j--)
				v[j] = std::move(v[j - 1]);
			v[j] = std::move(x);
		}
	std::vector<T> out;
	for (std::size_t w = RUN; w < n; w *= 2) {
		out.clear();
		out.reserve(n);
		for (std::size_t lo = 0; lo < n; lo += 2 * w) {
			const std::size_t mid = std::min(lo + w, n), hi = std::min(lo + 2 * w, n);
			std::size_t a = lo, b = mid;
			const bool inOrder = b < hi && !less(v[b], v[b - 1]);
			while (!inOrder && a < mid && b < hi)
				out.push_back(std::move(less(v[b], v[a]) ? v[b++] : v[a++]));
			while (a < mid)
				out.push_back(std::move(v[a++]));
			while (b < hi)
				out.push_back(std::move(v[b++]));
		}
		v.swap(out);
	}
}
#endif
