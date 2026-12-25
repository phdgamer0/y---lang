#pragma once
// The sort behind list.sort(), the same in the VM and in native code. std::sort reads outside the list when the comparator is not a strict order
// (`a <= b`, a list with nan), and it is not stable. This merge sort is stable and only compares elements of the list, whatever `less` answers.
#include <algorithm>
#include <cstddef>
#include <utility>
#include <vector>

template <class T, class Less>
void safeStableSort(std::vector<T> &v, Less less) {
	const size_t n = v.size(), run = 8;
	for (size_t lo = 0; lo < n; lo += run)
		for (size_t i = lo + 1, hi = std::min(lo + run, n); i < hi; i++) {
			if (!less(v[i], v[i - 1]))
				continue;
			T x = std::move(v[i]);
			size_t j = i;
			do {
				v[j] = std::move(v[j - 1]);
				j--;
			} while (j > lo && less(x, v[j - 1]));
			v[j] = std::move(x);
		}
	std::vector<T> left;
	for (size_t w = run; w < n; w *= 2)
		for (size_t lo = 0; lo + w < n; lo += 2 * w) {
			const size_t mid = lo + w, hi = std::min(mid + w, n);
			if (!less(v[mid], v[mid - 1])) // already in order
				continue;
			left.assign(std::make_move_iterator(v.begin() + lo), std::make_move_iterator(v.begin() + mid));
			size_t l = 0, r = mid, o = lo;
			while (l < left.size() && r < hi) {
				if (less(v[r], left[l]))
					v[o++] = std::move(v[r++]);
				else
					v[o++] = std::move(left[l++]);
			}
			std::move(left.begin() + l, left.end(), v.begin() + o);
		}
}
