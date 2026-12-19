#include <cstdio>
int main() {
	static const long long xs[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20};
	long long n = 0;
	for (long long i = 0; i < 20000000; i++) {
		long long x = i % 50;
		for (long long v : xs) if (v == x) { n++; break; }
	}
	printf("%lld\n", n);
}
