#include <cstdio>
#include <vector>
static long long foo(const std::vector<long long> &xs) { return xs[0] + xs[2] + (long long)xs.size(); }
int main() {
	long long t = 0;
	for (long long i = 0; i < 10000000; i++) t += foo({1, 2, 3});
	printf("%lld\n", t);
}
