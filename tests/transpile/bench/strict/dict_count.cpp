#include <cstdio>
#include <unordered_map>
int main() {
	std::unordered_map<long long, long long> d;
	for (long long i = 0; i < 300000; i++) {
		long long k = i % 1000;
		d[k] = d[k] + i;
	}
	printf("%zu %lld %lld\n", d.size(), d[7], d[999]);
	return 0;
}
