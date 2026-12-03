#include <cstdio>
#include <unordered_map>
static long long slow_sq(long long n) {
	static std::unordered_map<long long, long long> memo;
	auto it = memo.find(n);
	if (it != memo.end()) return it->second;
	long long r = n * n % 1000003;
	memo[n] = r;
	return r;
}
int main() {
	long long acc = 0;
	for (long long i = 0; i < 3000000; i++) acc = (acc + slow_sq(i % 5000)) % 1000000007;
	printf("%lld\n", acc);
	return 0;
}
