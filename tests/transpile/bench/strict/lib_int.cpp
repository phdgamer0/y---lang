#include <cstdio>
int main() {
	long long n = 0, s = 0;
	for (long long i = 0; i < 2000000; i++) {
		long long v = i % 100; s += v < 10 ? 10 : v > 90 ? 90 : v;
		long long d = i - 1000; n += d > 0 ? 1 : d < 0 ? -1 : 0;
	}
	printf("%lld %lld\n", s, n);
}
