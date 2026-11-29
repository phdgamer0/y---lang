// Micro-measurements for docs/strict-native-types-design.md (Appendix B).
// Build: c++ -O2 -std=c++17 bench.cpp -o bench      (also tried -O3, see the document)
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <numeric>
#include <random>
#include <unordered_map>
#include <vector>

using clk = std::chrono::steady_clock;
static double secs(clk::time_point a) { return std::chrono::duration<double>(clk::now() - a).count(); }
template <class F> static double best(F f, int n = 5) {
    double b = 1e9;
    for (int i = 0; i < n; i++) { auto t = clk::now(); f(); b = std::min(b, secs(t)); }
    return b;
}
static volatile long long sink;

[[noreturn]] __attribute__((noinline, cold)) static void overflow() { std::abort(); }

// ---- 1. memory and cache: sum of N elements, element width 1, 4, 8 bytes
template <class T> static double sum_vec(size_t n) {
    std::vector<T> v(n);
    for (size_t i = 0; i < n; i++) v[i] = (T)(i * 7);
    return best([&] {
        long long s = 0;
        for (size_t i = 0; i < n; i++) s += v[i];
        sink = s;
    });
}

// ---- 2. float32 vs float64 axpy (auto-vectorisation)
template <class T> static double axpy(size_t n, int reps) {
    std::vector<T> x(n, (T)1.5), y(n, (T)2.5);
    T a = (T)0.5;
    return best([&] {
        for (int r = 0; r < reps; r++)
            for (size_t i = 0; i < n; i++) y[i] = a * x[i] + y[i];
        sink = (long long)y[n / 2];
    });
}

// ---- 3. checked add on int32 / int64 / uint8 (wrapping for uint8 baseline)
static double sum_plain32(const std::vector<int32_t>& v) {
    return best([&] {
        int32_t s = 0;
        for (auto x : v) s = (int32_t)((uint32_t)s + (uint32_t)x);
        sink = s;
    });
}
static double sum_checked32(const std::vector<int32_t>& v) {
    return best([&] {
        int32_t s = 0;
        for (auto x : v) if (__builtin_add_overflow(s, x, &s)) overflow();
        sink = s;
    });
}
static double sum_checked64(const std::vector<int64_t>& v) {
    return best([&] {
        int64_t s = 0;
        for (auto x : v) if (__builtin_add_overflow(s, x, &s)) overflow();
        sink = s;
    });
}
static double sum_plain64(const std::vector<int64_t>& v) {
    return best([&] {
        uint64_t s = 0;
        for (auto x : v) s += (uint64_t)x;
        sink = (long long)s;
    });
}
// uint8 checked add via the portable fallback (widen to int, range test)
static double sum_u8_checked_portable(const std::vector<uint8_t>& v) {
    return best([&] {
        long long total = 0;
        for (size_t i = 0; i + 1 < v.size(); i += 2) {
            int r = (int)v[i] + (int)v[i + 1];   // cannot overflow int
            if (r > 255) overflow();
            total += r;
        }
        sink = total;
    });
}
static double sum_u8_wrap(const std::vector<uint8_t>& v) {
    return best([&] {
        long long total = 0;
        for (size_t i = 0; i + 1 < v.size(); i += 2) total += (uint8_t)(v[i] + v[i + 1]);
        sink = total;
    });
}
// dependent chain of checked ops (latency bound, not vectorisable)
static double chain(bool checked, size_t n) {
    return best([&] {
        int64_t s = 1;
        for (size_t i = 0; i < n; i++) {
            int64_t t;
            if (checked) { if (__builtin_mul_overflow(s, (int64_t)3, &t)) t = 1; if (__builtin_add_overflow(t, (int64_t)i, &s)) s = 1; }
            else { s = (int64_t)((uint64_t)s * 3u + i); if (s == 0) s = 1; }
        }
        sink = s;
    });
}

// ---- 4. std::array vs vector, bounds checks
template <size_t N> static double arr_sum(int reps) {
    std::array<int64_t, N> a;
    for (size_t i = 0; i < N; i++) a[i] = (int64_t)i;
    return best([&] {
        long long s = 0;
        for (int r = 0; r < reps; r++) {
            for (size_t i = 0; i < N; i++) s += a[i];
            a[r % N] += 1;
        }
        sink = s;
    });
}
static double vec_sum_checked(size_t n, int reps) {
    std::vector<int64_t> a(n);
    for (size_t i = 0; i < n; i++) a[i] = (int64_t)i;
    return best([&] {
        long long s = 0;
        for (int r = 0; r < reps; r++) {
            for (size_t i = 0; i < n; i++) { if (i >= a.size()) overflow(); s += a[i]; }
            a[r % n] += 1;
        }
        sink = s;
    });
}
static double idx_random(bool checked, size_t n, size_t m) {
    std::vector<int64_t> a(n, 1);
    std::vector<uint32_t> ix(m);
    std::mt19937 g(1);
    for (auto& i : ix) i = g() % n;
    return best([&] {
        long long s = 0;
        for (size_t k = 0; k < m; k++) { size_t i = ix[k]; if (checked && i >= a.size()) overflow(); s += a[i]; }
        sink = s;
    });
}

// ---- 5. ordered map flavours: 1M ints
static void maps(size_t n) {
    std::mt19937_64 g(7);
    std::vector<int64_t> keys(n);
    for (auto& k : keys) k = (int64_t)(g() >> 1);
    double t_map_ins = best([&] { std::map<int64_t, int64_t> m; for (auto k : keys) m[k] = k; sink = m.size(); }, 3);
    double t_um_ins = best([&] { std::unordered_map<int64_t, int64_t> m; for (auto k : keys) m[k] = k; sink = m.size(); }, 3);
    std::map<int64_t, int64_t> m; for (auto k : keys) m[k] = k;
    std::unordered_map<int64_t, int64_t> um; for (auto k : keys) um[k] = k;
    std::vector<std::pair<int64_t, int64_t>> sv; for (auto k : keys) sv.push_back({k, k});
    std::sort(sv.begin(), sv.end());
    double t_map_find = best([&] { long long s = 0; for (auto k : keys) s += m.find(k)->second & 1; sink = s; }, 3);
    double t_um_find = best([&] { long long s = 0; for (auto k : keys) s += um.find(k)->second & 1; sink = s; }, 3);
    double t_sv_find = best([&] { long long s = 0; for (auto k : keys) s += std::lower_bound(sv.begin(), sv.end(), std::make_pair(k, (int64_t)0))->second & 1; sink = s; }, 3);
    double t_map_iter = best([&] { long long s = 0; for (auto& kv : m) s += kv.second & 1; sink = s; }, 3);
    double t_um_iter = best([&] { long long s = 0; for (auto& kv : um) s += kv.second & 1; sink = s; }, 3);
    // insertion-ordered map: vector of entries + hash index (the Python dict layout, simplified)
    double t_ins_ord = best([&] {
        std::vector<std::pair<int64_t, int64_t>> ent; std::unordered_map<int64_t, uint32_t> ix;
        ent.reserve(n); ix.reserve(n);
        for (auto k : keys) { auto it = ix.find(k); if (it == ix.end()) { ix.emplace(k, (uint32_t)ent.size()); ent.push_back({k, k}); } else ent[it->second].second = k; }
        sink = ent.size();
    }, 3);
    std::printf("maps n=%zu (s)         insert   find   iterate\n", n);
    std::printf("  std::map            %6.3f %6.3f %6.3f   (red-black tree, sorted)\n", t_map_ins, t_map_find, t_map_iter);
    std::printf("  std::unordered_map  %6.3f %6.3f %6.3f   (hash, unordered)\n", t_um_ins, t_um_find, t_um_iter);
    std::printf("  sorted vector       build-by-sort only  %6.3f find (binary search)\n", t_sv_find);
    std::printf("  insertion-ordered   %6.3f insert (vector + hash index)\n", t_ins_ord);
    std::printf("  memory per entry: map ~48 B (node 3 ptr + color + 16 payload, malloc rounded), vector pair 16 B\n");
}

int main() {
    const size_t N = 64u << 20; // 64M elements: 64 MB / 256 MB / 512 MB
    std::printf("== 1. sum of %zuM elements (s, best of 5)\n", N >> 20);
    std::printf("uint8 %.4f  int32 %.4f  int64 %.4f\n", sum_vec<uint8_t>(N), sum_vec<int32_t>(N), sum_vec<int64_t>(N));
    const size_t M = 1u << 14; // 16K elements: fits L1/L2
    std::printf("== 1b. cache resident (16K elements x 20000 reps, s)\n");
    {
        auto t = [&](auto tag) { using T = decltype(tag); std::vector<T> v(M); for (size_t i = 0; i < M; i++) v[i] = (T)i;
            return best([&] { long long s = 0; for (int r = 0; r < 20000; r++) { for (size_t i = 0; i < M; i++) s += v[i]; v[r % M]++; } sink = s; }); };
        std::printf("uint8 %.4f  int32 %.4f  int64 %.4f\n", t(uint8_t{}), t(int32_t{}), t(int64_t{}));
    }
    std::printf("== 2. y = a*x + y, 4M elements x 50 reps (s)\n");
    std::printf("float32 %.4f  float64 %.4f\n", axpy<float>(4u << 20, 50), axpy<double>(4u << 20, 50));
    std::printf("   in cache (8K elements x 20000 reps): float32 %.4f  float64 %.4f\n", axpy<float>(8192, 20000), axpy<double>(8192, 20000));
    std::printf("== 3. checked arithmetic, 16M-element sum (s)\n");
    {
        std::vector<int32_t> v32(16u << 20, 1); std::vector<int64_t> v64(16u << 20, 1); std::vector<uint8_t> v8(16u << 20, 1);
        std::printf("int32 wrap %.4f  int32 checked %.4f | int64 wrap %.4f  int64 checked %.4f\n", sum_plain32(v32), sum_checked32(v32), sum_plain64(v64), sum_checked64(v64));
        std::printf("uint8 pair-add: wrap %.4f  checked-portable %.4f\n", sum_u8_wrap(v8), sum_u8_checked_portable(v8));
        std::printf("dependent chain 200M mul+add: unchecked %.4f  checked %.4f\n", chain(false, 200000000), chain(true, 200000000));
    }
    std::printf("== 4. array vs vector, 256 x 4M reps (s)\n");
    std::printf("std::array<int64,256> %.4f   vector with manual bounds test %.4f\n", arr_sum<256>(4000000), vec_sum_checked(256, 4000000));
    std::printf("random index 32M reads of a 8M-element vector: unchecked %.4f  checked %.4f\n", idx_random(false, 8u << 20, 32u << 20), idx_random(true, 8u << 20, 32u << 20));
    std::printf("== 5.\n");
    maps(1u << 20);
    std::printf("sizeof: bool[64]=%zu bitset-like uint64 words=%zu\n", sizeof(bool[64]), sizeof(uint64_t) * 1);
}
