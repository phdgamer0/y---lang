#include <cstdio>
struct Counter {
	long long n = 0;
	void add(long long k) { n += k; }
	long long get() { return n; }
};
int main() {
	Counter c;
	for (long long i = 0; i < 800000000; i++) c.add(i % 7);
	printf("%lld\n", c.get());
	return 0;
}
