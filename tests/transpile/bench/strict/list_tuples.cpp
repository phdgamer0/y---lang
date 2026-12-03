#include <cstdio>
#include <tuple>
#include <vector>
int main() {
	std::vector<std::tuple<long long, long long>> ps;
	for (long long i = 0; i < 200000; i++) ps.push_back({i, i * 3 % 1000});
	long long total = 0;
	for (long long round = 0; round < 20; round++)
		for (auto &p : ps) total = (total + std::get<0>(p) * std::get<1>(p)) % 1000000007;
	printf("%lld %zu\n", total, ps.size());
	return 0;
}
