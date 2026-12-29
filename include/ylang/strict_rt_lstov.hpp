#pragma once
#include "ylang/strict_rt_func.hpp"
#include "ylang/strict_rt_obj.hpp"
namespace ys {
// Lst is a std::vector for every helper that takes one; these generic helpers take any `const T &` and would win over the vector overloads by an exact match
template <class S> inline bool feq(const Lst<S> &a, const Lst<S> &b) { return feq(static_cast<const std::vector<S> &>(a), static_cast<const std::vector<S> &>(b)); }
template <class S> inline bool deq(const Lst<S> &a, const Lst<S> &b) { return deq(static_cast<const std::vector<S> &>(a), static_cast<const std::vector<S> &>(b)); }
template <class S> inline Lst<S> deep(const Lst<S> &v, DMemo &m) { return Lst<S>(deep(static_cast<const std::vector<S> &>(v), m)); }
template <class S> inline V vof(const Lst<S> &x) { return vof(static_cast<const std::vector<S> &>(x)); }
} // namespace ys
