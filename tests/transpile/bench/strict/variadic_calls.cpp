#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>
static long long total(long long base, const std::vector<long long> &xs) {
	long long t = base;
	for (long long x : xs) t += x;
	return t;
}
static long long weighted(long long n, const std::unordered_map<std::string, long long> &w) {
	long long t = n;
	for (auto &kv : w) t += kv.second;
	return t;
}
int main() {
	long long acc = 0;
	for (long long i = 0; i < 2000000; i++) {
		acc = (acc + total(i, {1, 2, 3})) % 1000000007;
		std::unordered_map<std::string, long long> w;
		w["a"] = 1;
		w["b"] = 2;
		acc = (acc + weighted(i, w)) % 1000000007;
	}
	printf("%lld\n", acc);
	return 0;
}
