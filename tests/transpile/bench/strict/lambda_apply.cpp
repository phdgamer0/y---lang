#include <cstdio>
#include <functional>
static long long apply_fn(const std::function<long long(long long)> &f, long long x) { return f(x); }
int main() {
	std::function<long long(long long)> inc = [](long long a) { return a + 3; };
	std::function<long long(long long)> dbl = [](long long a) { return a * 2 % 1000003; };
	long long acc = 0;
	for (long long i = 0; i < 3000000; i++) acc = (acc + apply_fn(inc, i) + apply_fn(dbl, i)) % 1000000007;
	printf("%lld\n", acc);
	return 0;
}
