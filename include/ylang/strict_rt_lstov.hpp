#pragma once
#include "ylang/strict_rt_func.hpp"
#include "ylang/strict_rt_obj.hpp"
namespace ys {
// Lst is a std::vector for every helper that takes one; these generic helpers take any `const T &` and would win over the vector overloads by an exact match
template <class S> inline bool feq(const Lst<S> &a, const Lst<S> &b) { return feq(static_cast<const std::vector<S> &>(a), static_cast<const std::vector<S> &>(b)); }
template <class S> inline bool deq(const Lst<S> &a, const Lst<S> &b) { return deq(static_cast<const std::vector<S> &>(a), static_cast<const std::vector<S> &>(b)); }
// `===` of two objects goes through every container a field holds: the objects inside are compared by their fields too
template <class T> inline bool feq(const Cp<T> &a, const Cp<T> &b) { return a.id() == b.id() || feq(*a, *b); }
template <class K, class W, class H, class E> inline bool feq(const ::OrdMap<K, W, H, E> &a, const ::OrdMap<K, W, H, E> &b) {
	if (a.size() != b.size()) return false;
	for (auto &kv : a) { auto f = b.find(kv.first); if (f == b.end() || !feq(kv.second, f->second)) return false; }
	return true;
}
template <class... T, size_t... N> inline bool feq_each(const std::tuple<T...> &a, const std::tuple<T...> &b, std::index_sequence<N...>) { return (feq(std::get<N>(a), std::get<N>(b)) && ...); }
template <class... T> inline bool feq(const OT<T...> &a, const OT<T...> &b) { return feq_each<T...>(a, b, std::index_sequence_for<T...>()); }
template <class... T> inline bool feq(const std::variant<T...> &a, const std::variant<T...> &b) {
	return a.index() == b.index() && std::visit([&](const auto &x) { return feq(x, std::get<std::decay_t<decltype(x)>>(b)); }, a);
}
template <class S> inline Lst<S> deep(const Lst<S> &v, DMemo &m) { return Lst<S>(deep(static_cast<const std::vector<S> &>(v), m)); }
template <class S> inline V vof(const Lst<S> &x) { return vof(static_cast<const std::vector<S> &>(x)); }
} // namespace ys
